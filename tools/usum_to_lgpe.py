#!/usr/bin/env python3
"""
tools/usum_to_lgpe.py
Converts Pokemon Ultra Sun / Ultra Moon 3DS assets (GFModel, GFTexture, GFMotion, 2D Icons)
directly into native Pokemon Let's Go (Switch) GFPAK / GFBMDL / BNTX / GFBANM / icon format.
"""
import math
import os
import struct
import sys

# Ensure sibling import works
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from build_pilot_lucario import (
    FlatBufWriter,
    fnv1a_64,
    lz4_compress_literal,
    read_gfpak_raw,
    write_gfpak,
    fb_root,
    fb_vtable,
    fb_str,
    fb_vec,
    fb_tbl,
)


class FBBuilder(FlatBufWriter):
    """Extended FlatBufWriter supporting f32, i32, u64, inline structs, struct vectors, and byte vectors."""
    def push_f32(self, v: float):
        self.align(4); self._ensure(4); self.pos -= 4; struct.pack_into("<f", self.buf, self.pos, v)

    def push_u64(self, v: int):
        self.align(8); self._ensure(8); self.pos -= 8; struct.pack_into("<Q", self.buf, self.pos, v & 0xFFFFFFFFFFFFFFFF)

    def create_byte_vector(self, raw: bytes) -> int:
        self.align(4, len(raw) + 4)
        self.push_bytes(raw)
        self.push_u32(len(raw))
        return self.offset()

    def create_struct_vector(self, raw: bytes, count: int, elem_align: int) -> int:
        self.align(max(4, elem_align), len(raw) + 4)
        self.push_bytes(raw)
        self.push_u32(count)
        return self.offset()

    def create_table(self, specs):
        """specs: list of (field_idx, kind, val[, align]) where kind in ('u8','u16','u32','i32','f32','u64','off','struct')."""
        num_fields = (max((s[0] for s in specs), default=-1) + 1)
        # Compute max alignment
        max_align = 4
        for s in specs:
            k = s[1]
            a = s[3] if k == "struct" else (8 if k == "u64" else 4 if k in ("off", "u32", "i32", "f32") else 2 if k == "u16" else 1)
            if a > max_align:
                max_align = a
        self.align(max_align)
        tbl_end = self.offset()
        f_offsets = [0] * num_fields
        # Push smallest-align first, largest-align last
        def sort_key(s):
            k = s[1]
            if k == "struct":
                return s[3]
            return {"u8": 1, "u16": 2, "u32": 4, "i32": 4, "f32": 4, "off": 4, "u64": 8}[k]
        for s in sorted(specs, key=sort_key):
            fidx, k, val = s[0], s[1], s[2]
            if k == "u8":
                self.push_u8(val)
            elif k == "u16":
                self.push_u16(val)
            elif k == "u32":
                self.push_u32(val)
            elif k == "i32":
                self.push_i32(val)
            elif k == "f32":
                self.push_f32(val)
            elif k == "u64":
                self.push_u64(val)
            elif k == "off":
                self.push_uoffset(val)
            elif k == "struct":
                self.align(s[3])
                self.push_bytes(val)
            f_offsets[fidx] = self.offset()
        self.align(4)
        self.push_i32(0)
        tbl_pos = self.offset()
        tbl_size = tbl_pos - tbl_end

        vt_entries = [tbl_pos - f_offsets[i] if f_offsets[i] else 0 for i in range(num_fields)]
        vsize = 4 + num_fields * 2
        vt_bytes = struct.pack(f"<HH{num_fields}H", vsize, tbl_size, *vt_entries)
        if vt_bytes in self.vtables:
            vt_pos = self.vtables[vt_bytes]
        else:
            self.align(2)
            self.push_bytes(vt_bytes)
            vt_pos = self.offset()
            self.vtables[vt_bytes] = vt_pos
        # Patch soffset at tbl_pos: tbl_pos - vt_pos (stored at cap - tbl_pos)
        soff = vt_pos - tbl_pos  # Wait: FlatBufWriter uses tbl_pos - vt_pos or vt_pos - tbl_pos? Check!
        # In file coordinates: table is at (cap - tbl_pos), vtable is at (cap - vt_pos).
        # table_addr - vtable_addr = (cap - tbl_pos) - (cap - vt_pos) = vt_pos - tbl_pos!
        # Verify: fb_vtable does `vt = t - LD32(t)` -> `t - (t - vt) = vt`! So LD32(t) MUST be `t - vt = vt_pos - tbl_pos`!
        struct.pack_into("<i", self.buf, self.cap - tbl_pos, soff)
        return tbl_pos

USUM_ROM_DEFAULT = os.environ.get("USUM_ROM_PATH") or os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "CopiasJuegos", "Pokemon UltraSol", "Pokemon UltraSol.3ds",
)
USUM_MODELS_GARC_OFF = 0x34FA29C0   # /a/0/9/4 (10,549 entries: index + 1172*9)
USUM_ICONS_GARC_OFF  = 0xA58E4850   # /a/2/4/4 (2,341 128x128 ETC1A4 icons)


# ---------------------------------------------------------------------------
# Nintendo LZ11 Decompressor & 3DS GARC Reader
# ---------------------------------------------------------------------------
def lz11_decompress(data: bytes) -> bytes:
    if not data or data[0] != 0x11:
        return data
    out_len = data[1] | (data[2] << 8) | (data[3] << 16)
    pos = 4
    if out_len == 0:
        out_len = struct.unpack_from("<I", data, 4)[0]
        pos = 8
    out = bytearray()
    n = len(data)
    while len(out) < out_len and pos < n:
        flags = data[pos]; pos += 1
        for bit in range(7, -1, -1):
            if len(out) >= out_len or pos >= n:
                break
            if not (flags & (1 << bit)):
                out.append(data[pos]); pos += 1
            else:
                b1 = data[pos]; pos += 1
                ind = b1 >> 4
                if ind == 0:
                    b2, b3 = data[pos], data[pos + 1]; pos += 2
                    length = (((b1 & 0xF) << 4) | (b2 >> 4)) + 0x11
                    disp = (((b2 & 0xF) << 8) | b3) + 1
                elif ind == 1:
                    b2, b3, b4 = data[pos], data[pos + 1], data[pos + 2]; pos += 3
                    length = (((b1 & 0xF) << 12) | (b2 << 4) | (b3 >> 4)) + 0x111
                    disp = (((b3 & 0xF) << 8) | b4) + 1
                else:
                    b2 = data[pos]; pos += 1
                    length = ind + 1
                    disp = (((b1 & 0xF) << 8) | b2) + 1
                for _ in range(length):
                    out.append(out[-disp])
    return bytes(out)


def parse_pc(buf: bytes):
    if len(buf) < 8:
        return []
    cnt = struct.unpack_from("<H", buf, 2)[0]
    offs = struct.unpack_from(f"<{cnt + 1}I", buf, 4)
    return [buf[offs[i]:offs[i + 1]] for i in range(cnt)]


class GARCReader:
    def __init__(self, rom_path: str, garc_off: int):
        self.rom = open(rom_path, "rb")
        self.garc_off = garc_off
        self.rom.seek(garc_off)
        magic, hdr_len, bom, ver, chunks, data_off, file_sz = struct.unpack_from(
            "<4sIHHIII", self.rom.read(0x40), 0
        )
        assert magic == b"CRAG", f"Bad GARC magic: {magic}"
        self.data_off = data_off
        self.rom.seek(garc_off + hdr_len)
        _, fato_sz, _ = struct.unpack("<4sIH", self.rom.read(10))
        self.rom.seek(garc_off + hdr_len + fato_sz)
        _, fatb_sz, fatb_cnt = struct.unpack("<4sII", self.rom.read(12))
        fatb_raw = self.rom.read(fatb_sz - 12)
        self.entries = []
        p = 0
        for _ in range(fatb_cnt):
            bm = struct.unpack_from("<I", fatb_raw, p)[0]; p += 4
            sub = {}
            for bit in range(32):
                if bm & (1 << bit):
                    sub[bit] = struct.unpack_from("<III", fatb_raw, p); p += 12
            self.entries.append(sub)

    def read_raw(self, idx: int, sub: int = 0) -> bytes:
        st, en, ln = self.entries[idx][sub]
        self.rom.seek(self.garc_off + self.data_off + st)
        return self.rom.read(ln)

    def read_decomp(self, idx: int, sub: int = 0) -> bytes:
        raw = self.read_raw(idx, sub)
        return lz11_decompress(raw) if raw and raw[0] == 0x11 else raw

    def close(self):
        self.rom.close()


class USUMModelsGARC(GARCReader):
    def __init__(self, rom_path: str = USUM_ROM_DEFAULT):
        super().__init__(rom_path, USUM_MODELS_GARC_OFF)
        self.index_raw = self.read_raw(0)

    def get_species_info(self, species: int):
        """Returns (base_model_slot, form_slot_count, flags) for 1-based species (1..807)."""
        off = (species - 1) * 4
        if off + 4 > len(self.index_raw):
            return None
        return struct.unpack_from("<HBB", self.index_raw, off)

    def read_model_slot(self, model_slot: int):
        """Returns dict with decompressed PC lists for model(+0), tex(+1), shiny(+2), battle_anm(+4), move_anm(+6)."""
        base = 1 + model_slot * 9
        return {
            "model_pc": parse_pc(self.read_decomp(base + 0)),
            "tex_pc":   parse_pc(self.read_decomp(base + 1)),
            "shiny_pc": parse_pc(self.read_decomp(base + 2)),
            "anm_btl":  parse_pc(self.read_decomp(base + 4)),
            "anm_mov":  parse_pc(self.read_decomp(base + 6)),
        }


# ---------------------------------------------------------------------------
# PICA200 3DS Texture Decoder (ALL formats incl. RGB8, RGBA8, ETC1, ETC1A4)
# ---------------------------------------------------------------------------
_SWIZZLE_LUT = [
     0,  1,  8,  9,  2,  3, 10, 11, 16, 17, 24, 25, 18, 19, 26, 27,
     4,  5, 12, 13,  6,  7, 14, 15, 20, 21, 28, 29, 22, 23, 30, 31,
    32, 33, 40, 41, 34, 35, 42, 43, 48, 49, 56, 57, 50, 51, 58, 59,
    36, 37, 44, 45, 38, 39, 46, 47, 52, 53, 60, 61, 54, 55, 62, 63,
]

_ETC1_MODS = [
    (  2,   8), (  5,  17), (  9,  29), ( 13,  42),
    ( 18,  60), ( 24,  80), ( 33, 106), ( 47, 183),
]


def _clamp8(v: int) -> int:
    return 0 if v < 0 else (255 if v > 255 else v)


def _etc1_decode_block(blk: int, alpha_val: int, has_alpha: bool):
    """Returns 16 (r,g,b,a) tuples in column-major (x*4+y) order."""
    diff = (blk >> 33) & 1
    flip = (blk >> 32) & 1
    t1 = _ETC1_MODS[(blk >> 37) & 7]
    t2 = _ETC1_MODS[(blk >> 34) & 7]
    if diff:
        r1 = (blk >> 59) & 0x1F; dr = (blk >> 56) & 7
        g1 = (blk >> 51) & 0x1F; dg = (blk >> 48) & 7
        b1 = (blk >> 43) & 0x1F; db = (blk >> 40) & 7
        if dr >= 4: dr -= 8
        if dg >= 4: dg -= 8
        if db >= 4: db -= 8
        r2 = r1 + dr; g2 = g1 + dg; b2 = b1 + db
        r1 = (r1 << 3) | (r1 >> 2); g1 = (g1 << 3) | (g1 >> 2); b1 = (b1 << 3) | (b1 >> 2)
        r2 = (r2 << 3) | (r2 >> 2); g2 = (g2 << 3) | (g2 >> 2); b2 = (b2 << 3) | (b2 >> 2)
    else:
        r1 = ((blk >> 60) & 0xF) * 17; r2 = ((blk >> 56) & 0xF) * 17
        g1 = ((blk >> 52) & 0xF) * 17; g2 = ((blk >> 48) & 0xF) * 17
        b1 = ((blk >> 44) & 0xF) * 17; b2 = ((blk >> 40) & 0xF) * 17
    px = [None] * 16
    for i in range(16):
        x = i >> 2
        y = i & 3
        sub = (y >= 2) if flip else (x >= 2)
        br, bg, bb = (r2, g2, b2) if sub else (r1, g1, b1)
        tbl = t2 if sub else t1
        lsb = (blk >> i) & 1
        msb = (blk >> (i + 16)) & 1
        d = tbl[lsb]
        if msb:
            d = -d
        a = (((alpha_val >> (i * 4)) & 0xF) * 17) if has_alpha else 255
        px[i] = (_clamp8(br + d), _clamp8(bg + d), _clamp8(bb + d), a)
    return px


def decode_gf_texture(buf: bytes, flip_y: bool = True):
    """
    Decodes a 3DS GFTexture (magic 0x15041213) to (name, w, h, rgba_bytes).
    By default flips Y from 3DS OpenGL bottom-up to Switch/Vulkan top-down.
    """
    magic = struct.unpack_from("<I", buf, 0)[0]
    assert magic == 0x15041213, f"Bad GFTexture magic: {magic:#x}"
    dlen = struct.unpack_from("<I", buf, 0x18)[0]
    name = buf[0x28:0x68].split(b"\x00")[0].decode("ascii", "replace")
    w, h, fmt, mips = struct.unpack_from("<HHHH", buf, 0x68)
    raw = buf[0x80:0x80 + dlen]
    out = bytearray(w * h * 4)

    if fmt in (0x2A, 0x2B):  # ETC1 / ETC1A4
        has_a = (fmt == 0x2B)
        bsz = 16 if has_a else 8
        pos = 0
        for ty in range(0, h, 8):
            for tx in range(0, w, 8):
                for sy in (0, 4):
                    for sx in (0, 4):
                        if has_a:
                            aval = struct.unpack_from("<Q", raw, pos)[0]
                            blk = struct.unpack_from("<Q", raw, pos + 8)[0]
                        else:
                            aval = 0
                            blk = struct.unpack_from("<Q", raw, pos)[0]
                        pos += bsz
                        px = _etc1_decode_block(blk, aval, has_a)
                        for i in range(16):
                            x = tx + sx + (i >> 2)
                            y = ty + sy + (i & 3)
                            oy = (h - 1 - y) if flip_y else y
                            o = (oy * w + x) * 4
                            r, g, b, a = px[i]
                            out[o] = r; out[o + 1] = g; out[o + 2] = b; out[o + 3] = a
        return name, w, h, bytes(out)

    # Standard 8x8 Morton tiled formats
    pos = 0
    for ty in range(0, h, 8):
        for tx in range(0, w, 8):
            for p in range(64):
                lx = _SWIZZLE_LUT[p] & 7
                ly = _SWIZZLE_LUT[p] >> 3
                x = tx + lx
                y = ty + ly
                oy = (h - 1 - y) if flip_y else y
                o = (oy * w + x) * 4
                if fmt == 0x03:  # RGB8 (stored BGR on PICA200!)
                    b = raw[pos]; g = raw[pos + 1]; r = raw[pos + 2]; pos += 3
                    out[o] = r; out[o + 1] = g; out[o + 2] = b; out[o + 3] = 255
                elif fmt == 0x04:  # RGBA8 (stored ABGR on PICA200!)
                    a = raw[pos]; b = raw[pos + 1]; g = raw[pos + 2]; r = raw[pos + 3]; pos += 4
                    out[o] = r; out[o + 1] = g; out[o + 2] = b; out[o + 3] = a
                elif fmt == 0x02:  # RGB565
                    v = raw[pos] | (raw[pos + 1] << 8); pos += 2
                    r = ((v >> 11) & 0x1F) * 255 // 31
                    g = ((v >> 5) & 0x3F) * 255 // 63
                    b = (v & 0x1F) * 255 // 31
                    out[o] = r; out[o + 1] = g; out[o + 2] = b; out[o + 3] = 255
                elif fmt == 0x16:  # RGBA4444 (ABGR4)
                    v = raw[pos] | (raw[pos + 1] << 8); pos += 2
                    a = (v & 0xF) * 17; b = ((v >> 4) & 0xF) * 17
                    g = ((v >> 8) & 0xF) * 17; r = ((v >> 12) & 0xF) * 17
                    out[o] = r; out[o + 1] = g; out[o + 2] = b; out[o + 3] = a
                elif fmt == 0x17:  # RGBA5551 (ABGR1555)
                    v = raw[pos] | (raw[pos + 1] << 8); pos += 2
                    a = 255 if (v & 1) else 0
                    b = ((v >> 1) & 0x1F) * 255 // 31
                    g = ((v >> 6) & 0x1F) * 255 // 31
                    r = ((v >> 11) & 0x1F) * 255 // 31
                    out[o] = r; out[o + 1] = g; out[o + 2] = b; out[o + 3] = a
                elif fmt == 0x23:  # LA8
                    a = raw[pos]; l = raw[pos + 1]; pos += 2
                    out[o] = l; out[o + 1] = l; out[o + 2] = l; out[o + 3] = a
                elif fmt == 0x24:  # HILO8
                    g = raw[pos]; r = raw[pos + 1]; pos += 2
                    out[o] = r; out[o + 1] = g; out[o + 2] = 255; out[o + 3] = 255
                elif fmt == 0x25:  # L8
                    l = raw[pos]; pos += 1
                    out[o] = l; out[o + 1] = l; out[o + 2] = l; out[o + 3] = 255
                elif fmt == 0x26:  # A8
                    a = raw[pos]; pos += 1
                    out[o] = 255; out[o + 1] = 255; out[o + 2] = 255; out[o + 3] = a
                elif fmt == 0x27:  # LA4
                    v = raw[pos]; pos += 1
                    a = (v & 0xF) * 17; l = (v >> 4) * 17
                    out[o] = l; out[o + 1] = l; out[o + 2] = l; out[o + 3] = a
                elif fmt == 0x28:  # L4
                    v = (raw[pos >> 1] >> ((pos & 1) * 4)) & 0xF; pos += 1
                    l = v * 17
                    out[o] = l; out[o + 1] = l; out[o + 2] = l; out[o + 3] = 255
                elif fmt == 0x29:  # A4
                    v = (raw[pos >> 1] >> ((pos & 1) * 4)) & 0xF; pos += 1
                    out[o] = 255; out[o + 1] = 255; out[o + 2] = 255; out[o + 3] = v * 17
                else:
                    raise ValueError(f"Unsupported GFTexture format {fmt:#x} on {name}")
    return name, w, h, bytes(out)


def convert_usum_normal_to_lgpe(rgba: bytes) -> bytes:
    """
    UltraSun BodyANor has tangent-space normal in R/G (or R/G/B) with B possibly baked AO or Z.
    Reconstruct clean unit Z in B if needed and ensure A=255 for LGPE NormalMapTex.
    """
    out = bytearray(rgba)
    for i in range(0, len(out), 4):
        nx = (out[i] / 255.0) * 2.0 - 1.0
        ny = (out[i + 1] / 255.0) * 2.0 - 1.0
        nz2 = max(0.0, 1.0 - nx * nx - ny * ny)
        nz = math.sqrt(nz2)
        out[i + 2] = int(round((nz * 0.5 + 0.5) * 255.0))
        out[i + 3] = 255
    return bytes(out)


# ---------------------------------------------------------------------------
# Switch Tegra Block-Linear BNTX Writer (RGBA8 UNORM / SRGB)
# ---------------------------------------------------------------------------
def _div_round_up(n, d):
    return (n + d - 1) // d


def tegra_swizzle_rgba8(w: int, h: int, rgba: bytes):
    """Swizzles linear RGBA8 (bpp=4) to Tegra X1 Block-Linear, returns (swizzled_bytes, blk_h_log2)."""
    bpp = 4
    bh_gobs = 1
    while bh_gobs < 16 and bh_gobs * 8 < h:
        bh_gobs <<= 1
    blkh = {1: 0, 2: 1, 4: 2, 8: 3, 16: 4}[bh_gobs]
    width_gobs = _div_round_up(w * bpp, 64)
    gob_h = bh_gobs * 8
    height_blks = _div_round_up(h, gob_h)
    total = width_gobs * height_blks * bh_gobs * 512
    out = bytearray(total)
    for y in range(h):
        by = y // gob_h
        ly = y % gob_h
        gob_y = ly // 8
        iy = ly & 7
        row_base = y * w * 4
        for x in range(w):
            xb = x * 4
            gx = xb // 64
            ix = xb & 63
            gob_off = ((by * width_gobs + gx) * bh_gobs + gob_y) * 512
            in_gob = ((ix & 0x30) << 4) | ((iy & 0x6) << 6) | ((ix & 0xF) << 0) | ((iy & 1) << 4)
            # Exact Tegra GOB addressing:
            # addr = ((ix & 0x20) << 3) | ((iy & 0x06) << 6) | ((ix & 0x10) << 1) | ((iy & 0x01) << 4) | (ix & 0x0F)
            in_gob = (((ix & 0x20) >> 5) << 8) | (((iy & 0x6) >> 1) << 6) | (((ix & 0x10) >> 4) << 5) | ((iy & 1) << 4) | (ix & 0xF)
            dst = gob_off + in_gob
            src = row_base + xb
            out[dst:dst + 4] = rgba[src:src + 4]
    return bytes(out), blkh


def build_bntx_single_rgba8(tex_name: str, w: int, h: int, rgba: bytes, srgb: bool = True) -> bytes:
    """
    Builds a single-texture Switch BNTX v4.0.0.0 matching exact stock LGPE BNTX layout
    (verified byte-for-byte against stock pm0006_51.gfpak BNTX files).
    """
    swiz, blkh = tegra_swizzle_rgba8(w, h, rgba)
    fmt = 0x0B06 if srgb else 0x0B01  # R8G8B8A8_SRGB or R8G8B8A8_UNORM

    # Exact stock LGPE single-texture layout:
    # 0x000: BNTX header (32B)
    # 0x020: NX container header (56B -> ends 0x058)
    # 0x058: Reserved nvn::MemoryPool (0x140 bytes -> ends 0x198)
    # 0x198: info_ptrs[1] (8B -> points to BRTI)
    # 0x1A0: _STR (header 0x14B + empty_str 4B + tex_str aligned to 8B)
    # dic_off: _DIC (header 8B + root node 16B + entry node 16B = 40B)
    # brti_off: BRTI header (0xA0B) + reserved nvn::Texture (0x100B) + reserved nvn::TextureView (0x100B) + mip_offs[1] (8B)
    # 0xFF0: BRTD header (16B) + swizzled pixel data starting at 0x1000
    # rlt_off (aligned to 4096 or 8B after BRTD): _RLT
    name_b = tex_name.encode("utf-8")
    str_off = 0x1A0
    empty_str_off = str_off + 0x14  # 0x1B4
    tex_str_off = empty_str_off + 4  # 0x1B8
    tex_str_raw = struct.pack("<H", len(name_b)) + name_b + b"\x00"
    if len(tex_str_raw) & 1:
        tex_str_raw += b"\x00"
    dic_off = (tex_str_off + len(tex_str_raw) + 7) & ~7
    str_blk_size = (dic_off - str_off) + 40  # _STR next_off = brti_off - str_off (Wait: in stock 0x1F0 - 0x1A0 = 0x50!)

    brti_off = dic_off + 40  # _DIC is 8B hdr + 2*16B nodes = 40B (always 8B aligned)
    str_next_off = brti_off - str_off
    tex_slot_off = brti_off + 0xA0
    tex_view_off = brti_off + 0x1A0
    mip_off = brti_off + 0x2A0
    sec0_end = mip_off + 8

    brtd_off = 0xFF0
    assert sec0_end <= brtd_off, f"BNTX header overflowed 0xFF0 ({hex(sec0_end)})"
    brti_next_off = brtd_off - brti_off

    data_start = 0x1000
    # Align RLT to 0x1000 (or 8B; stock aligns data_end to 0x1000!)
    data_end = (data_start + len(swiz) + 0xFFF) & ~0xFFF
    brtd_size = data_end - brtd_off

    # Compute exact ResDic ref_bit from last byte (verified against all 24 pm0006_51 BNTXs)
    ref_bit = 0
    for rev_i in range(len(name_b)):
        bval = name_b[len(name_b) - 1 - rev_i]
        if bval != 0:
            for bit in range(8):
                if (bval >> bit) & 1:
                    ref_bit = (rev_i << 3) | bit
                    break
            break

    # Build _RLT entries matching stock LGPE BNTX exactly:
    # Sec 0 (target in [0..sec0_end)):
    #   0) 0x28 (NX.info_ptrs) and 0x198 (info_ptrs[0])
    #   1) 0x38 (NX.dic, NX.mp)
    #   2) dic_off+0x10 (_DIC[0].name, _DIC[1].name)
    #   3) brti_off+0x60 (name_ptr, parent_ptr, mip_offs_ptr)
    #   4) brti_off+0x80 (tex_slot_ptr, tex_view_ptr)
    # Sec 1 (target in [brtd_off..data_end)):
    #   5) 0x30 (NX.brtd)
    #   6) mip_off (mip_offs[0])
    rlt_off = data_end
    rlt_entries = [
        (0x28,            1, 1, 0),
        (0x198,           1, 1, 0),
        (0x38,            1, 2, 0),
        (dic_off + 0x10,  2, 1, 1),
        (brti_off + 0x60, 1, 3, 0),
        (brti_off + 0x80, 1, 2, 0),
        # Sec 1:
        (0x30,            1, 1, 0),
        (mip_off,         1, 1, 0),
    ]
    rlt_size = 16 + 2 * 24 + len(rlt_entries) * 8
    total_size = rlt_off + rlt_size

    buf = bytearray(total_size)
    # 1. BNTX Header (0x00..0x20)
    struct.pack_into("<8sIHBBIHHII", buf, 0,
        b"BNTX\x00\x00\x00\x00",
        0x00040000,         # version 4.0.0.0
        0xFEFF,             # BOM
        0x0C,               # align shift (4096)
        0x40,               # addr size (64)
        tex_str_off + 2,    # file_name_off (points to string chars)
        0,                  # flags
        str_off,            # first_block_off (0x1A0)
        rlt_off,            # reloc_table_off
        total_size,         # file_size
    )

    # 2. NX Container Header (0x20..0x58)
    struct.pack_into("<4sIQQQQQ", buf, 0x20,
        b"NX  ",
        1,          # tex_count
        0x198,      # info_ptrs_off
        brtd_off,   # data_blk_off
        dic_off,    # dic_off
        0x58,       # mem_pool_ptr (0x140 bytes reserved at 0x58..0x198)
        0           # cur_mem_pool
    )
    struct.pack_into("<Q", buf, 0x198, brti_off)

    # 3. _STR (0x1A0)
    struct.pack_into("<4sIQI", buf, str_off, b"_STR", str_next_off, str_next_off, 1)
    struct.pack_into("<I", buf, empty_str_off, 0)
    buf[tex_str_off:tex_str_off + len(tex_str_raw)] = tex_str_raw

    # 4. _DIC (dic_off)
    struct.pack_into("<4sI", buf, dic_off, b"_DIC", 1)
    struct.pack_into("<iHHQ", buf, dic_off + 8,  -1,      1, 0, empty_str_off)
    struct.pack_into("<iHHQ", buf, dic_off + 24, ref_bit, 0, 1, tex_str_off)

    # 5. BRTI (brti_off)
    struct.pack_into("<4sIQ", buf, brti_off, b"BRTI", brti_next_off, brti_next_off)
    struct.pack_into("<BBHHHIIIIII", buf, brti_off + 0x10,
        1, 2, 0, 0, 1, 1, fmt, 0x20, w, h, 1
    )
    struct.pack_into("<III", buf, brti_off + 0x30, 1, blkh, 0x00010007)
    struct.pack_into("<IIII", buf, brti_off + 0x50, len(swiz), 512, 0x05040302, 1)
    struct.pack_into("<QQQ", buf, brti_off + 0x60, tex_str_off, 0x20, mip_off)
    struct.pack_into("<QQ", buf, brti_off + 0x80, tex_slot_off, tex_view_off)
    struct.pack_into("<Q", buf, mip_off, data_start)

    # 6. BRTD (brtd_off)
    struct.pack_into("<4sIQ", buf, brtd_off, b"BRTD", 0, brtd_size)
    buf[data_start:data_start + len(swiz)] = swiz

    # 7. _RLT (rlt_off)
    struct.pack_into("<4sIII", buf, rlt_off, b"_RLT", rlt_off, 2, 0)
    struct.pack_into("<QIIII", buf, rlt_off + 16, 0, 0, sec0_end, 0, 6)
    struct.pack_into("<QIIII", buf, rlt_off + 40, 0, brtd_off, brtd_size, 6, 2)
    ep = rlt_off + 64
    for off_v, scnt, ocnt, pcnt in rlt_entries:
        struct.pack_into("<IHBB", buf, ep, off_v, scnt, ocnt, pcnt)
        ep += 8

    return bytes(buf)


# ---------------------------------------------------------------------------
# UltraSun GFModel Parser (SPICA-accurate PICA200 decoder)
# ---------------------------------------------------------------------------
def _read_var_hname(buf: bytes, p: int):
    h = struct.unpack_from("<I", buf, p)[0]; p += 4
    ln = buf[p]; p += 1
    s = buf[p:p + ln].decode("ascii", "replace"); p += ln
    return h, s, p


def _read_hash_name_table(buf: bytes, off: int):
    cnt = struct.unpack_from("<I", buf, off)[0]; off += 4
    out = []
    for _ in range(cnt):
        h = struct.unpack_from("<I", buf, off)[0]
        s = buf[off + 4:off + 0x44].split(b"\x00")[0].decode("ascii", "replace")
        out.append((h, s)); off += 0x44
    return out, off


def _decode_pica_cmds(cmd_bytes: bytes):
    regs = {}
    i = 0
    n = len(cmd_bytes)
    while i + 8 <= n:
        param, header = struct.unpack_from("<II", cmd_bytes, i); i += 8
        reg = header & 0xFFFF
        extra = (header >> 20) & 0xFF
        consec = (header >> 31) & 1
        vals = [param]
        for _ in range(extra):
            if i + 4 <= n:
                vals.append(struct.unpack_from("<I", cmd_bytes, i)[0]); i += 4
        if extra & 1:
            i += 4
        for k, v in enumerate(vals):
            r = reg + k if consec else reg
            regs.setdefault(r, []).append(v)
    return regs


def _pica_float24(v: int) -> float:
    sign = (v >> 23) & 1
    exp  = (v >> 16) & 0x7F
    mant = v & 0xFFFF
    if exp == 0:
        return 0.0
    f = (1.0 + mant / 65536.0) * (2.0 ** (exp - 63))
    return -f if sign else f


def _decode_pica_fixed_vec4(w0: int, w1: int, w2: int):
    # PICA200 packs 4 float24 values across 3 u32 words (w0, w1, w2) in order W, Z, Y, X!
    # Wait: SPICA PICAVectorFloat24:
    #   x = _pica_float24(((w1 & 0xFFFF) << 8) | (w2 >> 24)) -> wait:
    #   Word0 (0x233): bits[31..8] = W, bits[7..0] = Z[23..16]
    #   Word1 (0x234): bits[31..16] = Z[15..0], bits[15..0] = Y[23..8]
    #   Word2 (0x235): bits[31..24] = Y[7..0], bits[23..0] = X
    fw = _pica_float24((w0 >> 8) & 0xFFFFFF)
    fz = _pica_float24(((w0 & 0xFF) << 16) | ((w1 >> 16) & 0xFFFF))
    fy = _pica_float24(((w1 & 0xFFFF) << 8) | ((w2 >> 24) & 0xFF))
    fx = _pica_float24(w2 & 0xFFFFFF)
    return (fx, fy, fz, fw)


def parse_gf_model(buf: bytes):
    """
    Parses a 3DS GFModel (0x15122117) into a clean dict:
      bbox_min, bbox_max, bones, materials, submeshes
    """
    magic, sec_cnt = struct.unpack_from("<II", buf, 0)
    assert magic == 0x15122117, f"Bad GFModel magic: {magic:#x}"
    pos = 0x10
    secs = []
    for _ in range(sec_cnt):
        sname = buf[pos:pos + 8].rstrip(b"\x00").decode("ascii", "replace")
        ssz = struct.unpack_from("<I", buf, pos + 8)[0]
        secs.append((sname, buf[pos + 0x10:pos + 0x10 + ssz]))
        pos += 0x10 + ssz

    # 1. gfmodel header
    gm = secs[0][1]
    o = 0
    shaders, o   = _read_hash_name_table(gm, o)
    textures, o  = _read_hash_name_table(gm, o)
    mat_names, o = _read_hash_name_table(gm, o)
    mesh_names, o = _read_hash_name_table(gm, o)
    bbox_min = struct.unpack_from("<4f", gm, o)[:3]; o += 16
    bbox_max = struct.unpack_from("<4f", gm, o)[:3]; o += 16
    o += 64  # transform 4x4
    unk_len, unk_off = struct.unpack_from("<II", gm, o)
    o += 8 + 8 + unk_len  # unk_len, unk_off, 8B pad, unk_data
    # SPICA: actually 4B unk_len + 4B unk_off + 8B pad + unk_data + 12B? Check alignment:
    # Earlier verified: mat4 ended at 0x75c, bone_cnt was at 0x778 (diff 0x1c = 28B -> 16B header + 12B? Wait: 0x75c + 4(0) + 4(0x10) + 0x10(unk) + 4? Let's check!)
    # Look at earlier raw bytes at 0x75c:
    #   0x75c: 00000000 (unk_data_len=0? No, wait: 0x758 was unk_sz=0, 0x75c was 0x10, 0x760..0x777 = 24 zero bytes, 0x778 = 0x47!)
    # In SPICA GFModel.cs:
    #   UnknownDataLen (u32), UnknownDataOff (u32), 8B pad, then seek(o + UnknownDataOff + UnknownDataLen), wait:
    #   At 0x758: u32=0, u32=0x10 (offs=16), then 16 bytes pad -> 0x770? Plus 8 bytes -> 0x778!
    # Robust way: after mat4 (at o_mat_end = o - (16 + unk_len)), read (u32 data_len, u32 data_off, u64 pad), then skip to o_mat_end + 4 + data_off + data_len + 12?
    # Let's check SPICA:
    #   u32 unk_len; u32 unk_off; u32 pad0; u32 pad1; (16B)
    #   unk_data[unk_len];
    #   if (unk_off != 0) skip unk_off; -> wait: 0x758 + 16 + 16 = 0x778!! YES!
    o_after_mat = o - (16 + unk_len)
    u_len, u_off = struct.unpack_from("<II", gm, o_after_mat)
    o = o_after_mat + 16 + u_len + u_off
    bone_cnt = struct.unpack_from("<I", gm, o)[0]; o += 16
    bones = []
    name_to_idx = {}
    for bi in range(bone_cnt):
        nlen = gm[o]; o += 1
        bname = gm[o:o + nlen].decode("ascii", "replace"); o += nlen
        plen = gm[o]; o += 1
        pname = gm[o:o + plen].decode("ascii", "replace"); o += plen
        flags = gm[o]; o += 1
        sx, sy, sz, rx, ry, rz, tx, ty, tz = struct.unpack_from("<9f", gm, o); o += 36
        name_to_idx[bname] = bi
        bones.append({
            "name": bname, "parent_name": pname, "parent": -1, "flags": flags,
            "scale": (sx, sy, sz), "rot": (rx, ry, rz), "trans": (tx, ty, tz),
        })
    for b in bones:
        if b["parent_name"] and b["parent_name"] in name_to_idx:
            b["parent"] = name_to_idx[b["parent_name"]]

    # 2. Materials
    materials = []
    mat_name_to_idx = {}
    for sname, sbuf in secs:
        if sname != "material":
            continue
        p = 0
        _, mname, p = _read_var_hname(sbuf, p)
        _, shd, p   = _read_var_hname(sbuf, p)
        _, vsh, p   = _read_var_hname(sbuf, p)
        _, fsh, p   = _read_var_hname(sbuf, p)
        # Fixed 0xA8 bytes of material params between fsh and UnitsCount
        p += 0xA8
        ucnt = struct.unpack_from("<I", sbuf, p)[0]; p += 4
        units = []
        for _ in range(ucnt):
            _, tname, p = _read_var_hname(sbuf, p)
            unit_i, map_t = struct.unpack_from("<BB", sbuf, p); p += 2
            scu, scv, rot, tru, trv = struct.unpack_from("<5f", sbuf, p); p += 20
            ws, wt, mag, minf, mlod = struct.unpack_from("<5I", sbuf, p); p += 20
            units.append({
                "unit": unit_i, "map": map_t, "tex": tname,
                "scale": (scu, scv), "rot": rot, "trans": (tru, trv),
                "wrap": (ws, wt),
            })
        mat_name_to_idx[mname] = len(materials)
        materials.append({"name": mname, "shader": shd, "units": units})

    # 3. Meshes -> decoded submeshes
    submeshes = []
    for sname, sbuf in secs:
        if sname != "mesh":
            continue
        mname = sbuf[4:0x44].split(b"\x00")[0].decode("ascii", "replace")
        sub_cnt, bone_w = struct.unpack_from("<II", sbuf, 0x68)
        p = 0x80
        cmd_blocks = []
        for _ in range(sub_cnt * 3):
            clen, cidx, ccnt, _ = struct.unpack_from("<IIII", sbuf, p); p += 16
            cmd_blocks.append(sbuf[p:p + clen])
            p += clen
        sub_hdrs = []
        for _ in range(sub_cnt):
            sh, slen = struct.unpack_from("<II", sbuf, p); p += 8
            sm_mat = sbuf[p:p + slen].rstrip(b"\x00").decode("ascii", "replace"); p += slen
            nbones = sbuf[p]; p += 1
            bidx = list(sbuf[p:p + 0x1F]); p += 0x1F
            vcnt, icnt, vlen, ilen = struct.unpack_from("<IIII", sbuf, p); p += 16
            sub_hdrs.append((sm_mat, nbones, bidx[:nbones], vcnt, icnt, vlen, ilen))

        for si, (sm_mat, nbones, bidx, vcnt, icnt, vlen, ilen) in enumerate(sub_hdrs):
            vdata = sbuf[p:p + vlen]; p += vlen
            idata = sbuf[p:p + ilen]; p += ilen
            if vcnt == 0 or icnt == 0:
                continue

            # Decode PICA200 vertex attributes from cmd_blocks[si * 3 + 0] (enable) & [+2] (draw)
            regs = _decode_pica_cmds(cmd_blocks[si * 3 + 0])
            fmt_lo = regs.get(0x201, [0])[0]
            fmt_hi = regs.get(0x202, [0])[0]
            attr_fmt = fmt_lo | (fmt_hi << 32)
            buf_lo = regs.get(0x204, [0])[0]
            buf_hi = regs.get(0x205, [0])[0]
            attr_perm = buf_lo | ((buf_hi & 0xFFFF) << 32)
            stride = (buf_hi >> 16) & 0xFF
            buf_attr_cnt = (buf_hi >> 28) & 0xF
            if stride == 0:
                stride = vlen // vcnt

            # Decode fixed attributes (0x232 = index, 0x233/234/235 = vec4)
            fixed_attrs = {}
            r232 = regs.get(0x232, [])
            r233 = regs.get(0x233, [])
            r234 = regs.get(0x234, [])
            r235 = regs.get(0x235, [])
            for fi in range(min(len(r232), len(r233), len(r234), len(r235))):
                fixed_attrs[r232[fi] & 0xF] = _decode_pica_fixed_vec4(r233[fi], r234[fi], r235[fi])

            # Parse attribute slots in buffer order
            # PICA200 attribute types: 0=s8, 1=u8, 2=s16, 3=f32
            # PICA200 semantic slots in GFModel:
            #   0=Pos, 1=Norm, 2=Tangent, 3=Color, 4=UV0, 5=UV1, 6=UV2, 7=BoneIdx, 8=BoneWeight
            # Wait! Check actual slot mapping from BodyA regs:
            #   0x201 = 0x0dddb7bb:
            #     slot 0: 0xb (3x f32) = Position
            #     slot 1: 0xb (3x f32) = Normal
            #     slot 2: 0x7 (2x f32) = UV0!! (Wait: check slot 2 vs slot 3!)
            #     slot 3: 0xb (3x f32) = Tangent!!
            #     slot 4: 0xd (4x u8)  = Color!
            #     slot 5: 0xd (4x u8)  = BoneIndices!
            #     slot 6: 0xd (4x u8)  = BoneWeights!
            # Verify with Eye_OptMesh: 0x201 = 0x000db7bb (slots 0..4 in buffer, 5..8 fixed!):
            #     fixed 5 = (0,0,0,0) -> BoneIndices (slot 0 in bidx!)
            #     fixed 6 = (1,0,0,0)? -> BoneWeights!
            # YES!! In GFModel, PICA200 attributes are mapped via `0x203` or shader input permutation, OR directly:
            #   Let's check `buf_attr_cnt` slots!
            #   0 = Position (3xf32)
            #   1 = Normal (3xf32 or 3xs16/s8)
            #   2 = UV0 (2xf32 or 2xs16)   [Wait: in GFModel, UV0 IS at offset 24! Earlier we verified UV0 at offset 24 = slot 2!]
            #   3 = Tangent (3xf32)
            #   4 = Color (4xu8)
            #   5 = BoneIdx (4xu8)
            #   6 = BoneWeight (4xu8)
            # Wait: what if a mesh has UV1 or no Tangent? Check via attr_fmt nibble (type & count)!
            # In GFModel (SPICA GFMesh.cs):
            #   Each nibble `nib = (attr_fmt >> (slot * 4)) & 0xF`:
            #     dtype = nib & 3 (0=s8, 1=u8, 2=s16, 3=f32)
            #     cnt   = (nib >> 2) + 1 (1..4)
            #   And the semantic meaning of slot index (0..8) in GFModel shader is FIXED by the shader permutation (0x2BB/0x2BC) — Wait:
            #   Let's check `regs` for `0x2BB` (VSH_ATTRIBUTES_PERMUTATION_LOW)! In SPICA GFMesh.cs, `0x2BB` maps attribute indices to:
            #     0=Position, 1=Normal, 2=Tangent, 3=Color, 4=UV0, 5=UV1, 6=UV2, 7=BoneIdx, 8=BoneWeight!
            #   Let's check whether slot 2 in BodyA was UV0 (offset 24, 8 bytes) because `attr_perm = 0x06543210` puts buffer slots 0..6 into attributes 0..6, AND `0x2BB` maps shader inputs!
            #   We can read `0x204/0x205` (buffer order -> attr_idx) AND identify each attribute cleanly by (attr_idx, dtype, cnt):
            #     In ALL Pokemon Sun/Moon/USUM GFModels:
            #       slot 0 = Position
            #       slot 1 = Normal
            #       slot 2 = UV0 (2 comps) OR Tangent (3 comps)!
            #       slot 3 = Tangent (3 comps) OR UV0 (2 comps)!
            #       Wait: in BodyA, slot 2 has 2 comps (0x7 = 2xf32) = UV0, slot 3 has 3 comps (0xb = 3xf32) = Tangent!
            #       In Eye, slot 2 has 2 comps = UV0, slot 3 has 3 comps = Tangent, slot 4 has 4xu8 = Color!
            #   Let's inspect the exact buffer layout dynamically:
            # Decode PICA200 shader input permutation (0x2BB low, 0x2BC high):
            # Maps each buffer/fixed attribute index `aidx` (0..11) to GFModel semantic:
            #   0=Pos, 1=Norm, 2=Tangent, 3=Color, 4=UV0, 5=UV1, 6=UV2, 7=BoneIdx, 8=BoneWeight
            vsh_perm_lo = regs.get(0x2BB, [0])[0]
            vsh_perm_hi = regs.get(0x2BC, [0])[0]
            vsh_perm = vsh_perm_lo | (vsh_perm_hi << 32)
            has_vsh_perm = (0x2BB in regs)

            slots = []
            boff = 0
            type_fmt = {0: ("b", 1), 1: ("B", 1), 2: ("h", 2), 3: ("f", 4)}
            for bi_slot in range(buf_attr_cnt):
                aidx = (attr_perm >> (bi_slot * 4)) & 0xF
                if aidx >= 12:  # padding nibble (12=4B, 13=8B, 14=12B, 15=16B)
                    boff += (aidx - 11) * 4
                    continue
                nib = (attr_fmt >> (aidx * 4)) & 0xF
                dt = nib & 3
                cnt = (nib >> 2) + 1
                ch, sz = type_fmt[dt]
                slots.append((aidx, boff, dt, cnt, ch, sz))
                boff += cnt * sz

            # Decode indices (u8 or u16)
            isz = ilen // icnt if icnt else 2
            if isz == 2:
                indices = list(struct.unpack_from(f"<{icnt}H", idata, 0))
            else:
                indices = list(idata[:icnt])

            # Map attributes by true GFModel semantic (0..8) using 0x2BB/0x2BC when present
            sem_slot = {}
            sem_fixed = {}
            if has_vsh_perm:
                for sl in slots:
                    sem = (vsh_perm >> (sl[0] * 4)) & 0xF
                    sem_slot[sem] = sl
                for aidx, fval in fixed_attrs.items():
                    sem = (vsh_perm >> (aidx * 4)) & 0xF
                    sem_fixed[sem] = fval
                pos_s  = sem_slot.get(0)
                norm_s = sem_slot.get(1)
                tan_s  = sem_slot.get(2)
                col_s  = sem_slot.get(3)
                uv0_s  = sem_slot.get(4)
                bidx_s = sem_slot.get(7)
                bwgt_s = sem_slot.get(8)
            else:
                smap = {s[0]: s for s in slots}
                pos_s  = smap.get(0)
                norm_s = smap.get(1) if (1 in smap and smap[1][3] >= 3) else None
                uv0_s  = smap.get(2) if (2 in smap and smap[2][3] == 2) else (smap.get(4) if (4 in smap and smap[4][3] == 2) else None)
                tan_s  = smap.get(3) if (3 in smap and smap[3][3] == 3) else (smap.get(2) if (2 in smap and smap[2][3] == 3) else None)
                col_s  = smap.get(4) if (4 in smap and smap[4][3] == 4 and smap[4][2] == 1) else (smap.get(3) if (3 in smap and smap[3][3] == 4) else None)
                bidx_s = smap.get(5) if (5 in smap and 6 in smap and smap[5][2] in (0, 1)) else (smap.get(7) if (7 in smap and 8 in smap) else None)
                bwgt_s = smap.get(6) if (bidx_s and bidx_s[0] == 5) else (smap.get(8) if (bidx_s and bidx_s[0] == 7) else None)

            def read_slot(vbase, sl):
                aidx, boff, dt, cnt, ch, sz = sl
                return struct.unpack_from(f"<{cnt}{ch}", vdata, vbase + boff)

            # Fixed fallback values (e.g. single-bone rigid meshes or unlit effect meshes)
            def_bone = bidx[0] if bidx else 0
            if not bidx_s and 7 in sem_fixed and bidx:
                fb = int(round(sem_fixed[7][0]))
                if 0 <= fb < len(bidx):
                    def_bone = bidx[fb]
            fixed_bwgt = None
            if not bwgt_s and 8 in sem_fixed:
                fw = list(sem_fixed[8])
                if max(fw) <= 1.5:
                    fixed_bwgt = [int(round(max(0.0, min(1.0, w)) * 255)) for w in fw]
                else:
                    fixed_bwgt = [int(round(max(0.0, min(255.0, w)))) for w in fw]
            fixed_norm = (0.0, 1.0, 0.0)
            if not norm_s and 1 in sem_fixed:
                fnx, fny, fnz = sem_fixed[1][:3]
                fnl = math.sqrt(fnx * fnx + fny * fny + fnz * fnz)
                if fnl > 1e-6:
                    fixed_norm = (fnx / fnl, fny / fnl, fnz / fnl)
            fixed_col = (255, 255, 255, 255)
            if not col_s and 3 in sem_fixed:
                fc = sem_fixed[3]
                if max(fc) <= 1.5:
                    fixed_col = tuple(int(round(max(0.0, min(1.0, c)) * 255)) for c in fc)
                else:
                    fixed_col = tuple(int(round(max(0.0, min(255.0, c)))) for c in fc)

            verts = []
            for vi in range(vcnt):
                vb = vi * stride
                # Pos
                if pos_s and pos_s[3] >= 3:
                    pr = read_slot(vb, pos_s)
                    px, py, pz = float(pr[0]), float(pr[1]), float(pr[2])
                else:
                    px, py, pz = 0.0, 0.0, 0.0
                # Normal
                if norm_s and norm_s[3] >= 3:
                    nr = read_slot(vb, norm_s)
                    sc = 1.0 / 127.0 if norm_s[2] == 0 else (1.0 / 32767.0 if norm_s[2] == 2 else 1.0)
                    nx, ny, nz = nr[0] * sc, nr[1] * sc, nr[2] * sc
                    nl = math.sqrt(nx * nx + ny * ny + nz * nz)
                    if nl > 1e-6:
                        nx /= nl; ny /= nl; nz /= nl
                    else:
                        nx, ny, nz = 0.0, 1.0, 0.0
                else:
                    nx, ny, nz = fixed_norm
                # Tangent -> Binormal = cross(N, T)
                if tan_s and tan_s[3] >= 3:
                    tr = read_slot(vb, tan_s)
                    sc = 1.0 / 127.0 if tan_s[2] == 0 else (1.0 / 32767.0 if tan_s[2] == 2 else 1.0)
                    tx, ty, tz = tr[0] * sc, tr[1] * sc, tr[2] * sc
                    bx = ny * tz - nz * ty
                    by = nz * tx - nx * tz
                    bz = nx * ty - ny * tx
                    bl = math.sqrt(bx * bx + by * by + bz * bz)
                    if bl > 1e-6:
                        bx /= bl; by /= bl; bz /= bl
                    else:
                        bx, by, bz = 1.0, 0.0, 0.0
                else:
                    bx, by, bz = 1.0, 0.0, 0.0
                # UV0
                if uv0_s and uv0_s[3] >= 2:
                    ur = read_slot(vb, uv0_s)
                    sc = 1.0 / 32767.0 if uv0_s[2] == 2 else 1.0
                    u0, v0 = ur[0] * sc, ur[1] * sc
                else:
                    u0, v0 = 0.0, 0.0
                # Color0
                if col_s and col_s[3] >= 3:
                    cr = read_slot(vb, col_s)
                    if col_s[2] == 3:
                        c0 = tuple(int(round(max(0.0, min(1.0, c)) * 255)) for c in (list(cr) + [1.0])[:4])
                    else:
                        c0 = (cr[0], cr[1], cr[2], cr[3] if len(cr) >= 4 else 255)
                else:
                    c0 = fixed_col
                # Bone IDs & Weights (mapped via submesh palette bidx!)
                if bidx_s and (bwgt_s or fixed_bwgt is not None):
                    bir = list(read_slot(vb, bidx_s))
                    if bwgt_s:
                        bwr = list(read_slot(vb, bwgt_s))
                        if bwgt_s[2] == 3:
                            bwr = [int(round(max(0.0, min(1.0, w)) * 255)) for w in bwr]
                    else:
                        bwr = list(fixed_bwgt)
                    while len(bir) < 4: bir.append(0)
                    while len(bwr) < 4: bwr.append(0)
                    # Remap local palette index -> global bone index
                    gids = []
                    gwts = []
                    for bi_l, bw_l in zip(bir[:4], bwr[:4]):
                        if bw_l > 0 and 0 <= bi_l < len(bidx):
                            gids.append(bidx[bi_l])
                            gwts.append(bw_l)
                        else:
                            gids.append(0)
                            gwts.append(0)
                    s_w = sum(gwts)
                    if s_w == 0:
                        gids = [def_bone, 0, 0, 0]
                        gwts = [255, 0, 0, 0]
                    elif s_w != 255:
                        # Normalize so weights sum to 255
                        mx_i = max(range(4), key=lambda k: gwts[k])
                        gwts[mx_i] = max(0, min(255, gwts[mx_i] + (255 - s_w)))
                else:
                    gids = [def_bone, 0, 0, 0]
                    gwts = [255, 0, 0, 0]

                verts.append((px, py, pz, nx, ny, nz, bx, by, bz, u0, v0, c0, tuple(gids), tuple(gwts)))

            mat_idx = mat_name_to_idx.get(sm_mat, 0)
            submeshes.append({
                "mesh_name": mname,
                "mat_name": sm_mat,
                "mat_idx": mat_idx,
                "verts": verts,
                "indices": indices,
            })

    return {
        "bbox_min": bbox_min,
        "bbox_max": bbox_max,
        "bones": bones,
        "materials": materials,
        "submeshes": submeshes,
    }


# ---------------------------------------------------------------------------
# UltraSun GFMotion Parser (SPICA-accurate skeletal keyframe evaluator)
# ---------------------------------------------------------------------------
def _eval_hermite(t, t0, t1, v0, v1, s0, s1):
    dt = t1 - t0
    if dt <= 0:
        return v0
    u = (t - t0) / dt
    u2 = u * u
    u3 = u2 * u
    return ((2 * u3 - 3 * u2 + 1) * v0 +
            (u3 - 2 * u2 + u) * dt * s0 +
            (-2 * u3 + 3 * u2) * v1 +
            (u3 - u2) * dt * s1)


def _read_gf_mot_track(buf: bytes, p: int, mode: int, frames: int):
    """SPICA-exact GFMotKeyFrame track reader. Returns (keyframe_list_of_(frame, val, slope), new_p)."""
    if mode == 0:
        return None, p
    if mode == 1:  # Constant 0.0 (0 bytes in stream)
        return [(0, 0.0, 0.0)], p
    if mode == 2:  # Constant 1.0 (0 bytes in stream)
        return [(0, 1.0, 0.0)], p
    if mode == 3:  # Constant float32 (4 bytes)
        v = struct.unpack_from("<f", buf, p)[0]
        return [(0, v, 0.0)], p + 4
    if mode in (4, 5):
        kcnt = struct.unpack_from("<I", buf, p)[0]; p += 4
        if frames > 255:
            kfs = list(struct.unpack_from(f"<{kcnt}H", buf, p)); p += kcnt * 2
        else:
            kfs = list(buf[p:p + kcnt]); p += kcnt
        while p & 3:
            p += 1
        out = []
        if mode == 4:  # Quantized u16 Hermite (4 floats + kcnt * 2 u16)
            v_scale, v_off, s_scale, s_off = struct.unpack_from("<ffff", buf, p); p += 16
            qs = struct.unpack_from(f"<{kcnt * 2}H", buf, p); p += kcnt * 4
            for i, f in enumerate(kfs):
                v = (qs[i * 2] / 65535.0) * v_scale + v_off
                s = (qs[i * 2 + 1] / 65535.0) * s_scale + s_off
                out.append((f, v, s))
        elif mode == 5:  # Float32 Hermite (kcnt * 2 floats)
            vs = struct.unpack_from(f"<{kcnt * 2}f", buf, p); p += kcnt * 8
            for i, f in enumerate(kfs):
                out.append((f, vs[i * 2], vs[i * 2 + 1]))
        return out, p
    return None, p


def _sample_track(kfs, t: float, default: float) -> float:
    if not kfs:
        return default
    if len(kfs) == 1 or t <= kfs[0][0]:
        return kfs[0][1]
    if t >= kfs[-1][0]:
        return kfs[-1][1]
    for i in range(len(kfs) - 1):
        f0, v0, s0 = kfs[i]
        f1, v1, s1 = kfs[i + 1]
        if f0 <= t <= f1:
            if s0 is None or s1 is None:
                u = (t - f0) / (f1 - f0) if f1 > f0 else 0.0
                return v0 + (v1 - v0) * u
            return _eval_hermite(t, f0, f1, v0, v1, s0, s1)
    return kfs[-1][1]


def _euler_xyz_to_quat(rx: float, ry: float, rz: float):
    """3DS / Maya XYZ intrinsic = Z * Y * X extrinsic quaternion (x, y, z, w)."""
    cx, sx = math.cos(rx * 0.5), math.sin(rx * 0.5)
    cy, sy = math.cos(ry * 0.5), math.sin(ry * 0.5)
    cz, sz = math.cos(rz * 0.5), math.sin(rz * 0.5)
    qx = sx * cy * cz - cx * sy * sz
    qy = cx * sy * cz + sx * cy * sz
    qz = cx * cy * sz - sx * sy * cz
    qw = cx * cy * cz + sx * sy * sz
    return (qx, qy, qz, qw)


def _axis_angle_to_quat(ax: float, ay: float, az: float):
    """SPICA GFMotion AxisAngle: angle = len(v) * 2 (stored as half-angle * axis!)."""
    # Wait: in SPICA GFMotBoneTransform.cs:
    #   angle = v.Length() * 2  (because GF stores 0.5 * angle * unit_axis!)
    half_angle = math.sqrt(ax * ax + ay * ay + az * az)
    if half_angle < 1e-7:
        return (0.0, 0.0, 0.0, 1.0)
    s = math.sin(half_angle) / half_angle
    return (ax * s, ay * s, az * s, math.cos(half_angle))


def parse_gf_motion(buf: bytes):
    """Parses a 3DS GFMotion (magic 0x00060000) into {frames, loop, bones: {name: (is_axis_angle, tracks9)}}."""
    if len(buf) < 20:
        return None
    magic, cnt = struct.unpack_from("<II", buf, 0)
    if magic != 0x00060000:
        return None
    frames = 0
    is_loop = 1
    skel_sec = None
    for k in range(cnt):
        stype, slen, soff = struct.unpack_from("<III", buf, 8 + k * 12)
        if stype == 0:
            frames, is_loop, _ = struct.unpack_from("<IHH", buf, soff)
        elif stype == 1:
            skel_sec = (soff, slen)
    if not skel_sec or frames == 0:
        return None

    soff, slen = skel_sec
    bcnt, names_len = struct.unpack_from("<II", buf, soff)
    p = soff + 8
    end_n = p + names_len
    bnames = []
    while p < end_n and len(bnames) < bcnt:
        ln = buf[p]; p += 1
        bnames.append(buf[p:p + ln].decode("ascii", "replace")); p += ln

    dp = soff + 8 + names_len
    bone_tracks = {}
    for bi in range(bcnt):
        fl, blen = struct.unpack_from("<II", buf, dp); dp += 8
        next_dp = dp + blen
        is_axis_angle = ((fl & 0x80000000) == 0)
        # 9 tracks: SX, SY, SZ, RX, RY, RZ, TX, TY, TZ (3 bits each, starting at bit 0)
        tp = dp
        tracks = []
        for ti in range(9):
            mode = (fl >> (ti * 3)) & 7
            kfs, tp = _read_gf_mot_track(buf, tp, mode, frames)
            tracks.append(kfs)
        bone_tracks[bnames[bi]] = (is_axis_angle, tracks)
        dp = next_dp
    return {"frames": frames, "loop": bool(is_loop), "bones": bone_tracks}


# ---------------------------------------------------------------------------
# LGPE GFBANM FlatBuffer Writer (Dynamic/Fixed Vector & 48-bit Quat Tracks)
# ---------------------------------------------------------------------------
def pack_quat48(qx: float, qy: float, qz: float, qw: float):
    """Packs unit quaternion into LGPE Vec3s (3x u16).
    LGPE quantizes the 3 smallest components linearly over [-pi/4, +pi/4] into [0..0x7FFF]:
      bits 0..1: largest component index (0=x, 1=y, 2=z, 3=w)
      bit  2   : sign bit (1 if original largest component was negative; negates unpacked quat!)
      bits 3..47: 3x 15-bit quantized remaining components."""
    n = math.sqrt(qx * qx + qy * qy + qz * qz + qw * qw)
    if n < 1e-7:
        return (0x0003, 0x0002, 0x8001)
    q = [qx / n, qy / n, qz / n, qw / n]
    idx = max(range(4), key=lambda i: abs(q[i]))
    neg = 1 if q[idx] < 0.0 else 0
    if neg:
        q = [-v for v in q]
    others = [q[i] for i in range(4) if i != idx]
    inv_half_pi = 2.0 / math.pi
    qs = [max(0, min(0x7FFF, int(round((v * inv_half_pi + 0.5) * 0x7FFF)))) for v in others]
    pack = idx | (neg << 2) | (qs[0] << 3) | (qs[1] << 18) | (qs[2] << 33)
    return (pack & 0xFFFF, (pack >> 16) & 0xFFFF, (pack >> 32) & 0xFFFF)


def build_gfbanm(mot: dict, model_bones: list, fps: int = 30) -> bytes:
    """Builds a valid LGPE .gfbanm FlatBuffer from parsed GFMotion + model bind pose."""
    frames = max(1, mot["frames"])
    loop = 1 if mot["loop"] else 0
    fb = FBBuilder()

    # Build BoneTrack tables
    track_offs = []
    for b in model_bones:
        bname = b["name"]
        bs = b["scale"]
        br = b["rot"]
        bt = b["trans"]
        b_mot = mot["bones"].get(bname)
        if not b_mot:
            continue

        is_aa, t9 = b_mot
        has_s = any(t9[0:3])
        has_r = any(t9[3:6])
        has_t = any(t9[6:9])

        # Helper to build FixedVectorTrack (type=1) or DynamicVectorTrack (type=2)
        def mk_vec_track(has_tr, slice3, default3):
            if not has_tr:
                vt = fb.create_table([(0, "struct", struct.pack("<3f", *default3), 4)])
                return 1, vt
            # Sample frames 0..frames (frames+1 samples)
            pts = []
            for f in range(frames + 1):
                pts.append((
                    _sample_track(slice3[0], f, default3[0]),
                    _sample_track(slice3[1], f, default3[1]),
                    _sample_track(slice3[2], f, default3[2]),
                ))
            # Check if constant
            if all(abs(p[0] - pts[0][0]) < 1e-5 and abs(p[1] - pts[0][1]) < 1e-5 and abs(p[2] - pts[0][2]) < 1e-5 for p in pts):
                vt = fb.create_table([(0, "struct", struct.pack("<3f", *pts[0]), 4)])
                return 1, vt
            vvec = fb.create_struct_vector(b"".join(struct.pack("<3f", *p) for p in pts), len(pts), 4)
            vt = fb.create_table([(0, "off", vvec)])
            return 2, vt

        def mk_rot_track(has_tr, slice3, default3):
            if not has_tr:
                q = _euler_xyz_to_quat(*default3)
                p48 = pack_quat48(*q)
                rt = fb.create_table([(0, "struct", struct.pack("<3H", *p48), 2)])
                return 1, rt
            if is_aa:
                # Convert bind Euler XYZ -> half-angle axis-angle as default for any missing component
                qx, qy, qz, qw = _euler_xyz_to_quat(*default3)
                if qw < 0.0:
                    qx, qy, qz, qw = -qx, -qy, -qz, -qw
                sin_h = math.sqrt(qx * qx + qy * qy + qz * qz)
                if sin_h < 1e-7:
                    def_r = (0.0, 0.0, 0.0)
                else:
                    ha = math.atan2(sin_h, qw)
                    def_r = (qx * ha / sin_h, qy * ha / sin_h, qz * ha / sin_h)
            else:
                def_r = default3
            pts = []
            prev_q = None
            for f in range(frames + 1):
                rx = _sample_track(slice3[0], f, def_r[0])
                ry = _sample_track(slice3[1], f, def_r[1])
                rz = _sample_track(slice3[2], f, def_r[2])
                qx, qy, qz, qw = _axis_angle_to_quat(rx, ry, rz) if is_aa else _euler_xyz_to_quat(rx, ry, rz)
                qn = math.sqrt(qx * qx + qy * qy + qz * qz + qw * qw)
                if qn > 1e-7:
                    qx, qy, qz, qw = qx / qn, qy / qn, qz / qn, qw / qn
                # Enforce shortest-arc hemisphere continuity so LGPE slerp/nlerp never flips through -q!
                if prev_q is not None and (prev_q[0]*qx + prev_q[1]*qy + prev_q[2]*qz + prev_q[3]*qw) < 0.0:
                    qx, qy, qz, qw = -qx, -qy, -qz, -qw
                prev_q = (qx, qy, qz, qw)
                pts.append(pack_quat48(qx, qy, qz, qw))
            if all(p == pts[0] for p in pts):
                rt = fb.create_table([(0, "struct", struct.pack("<3H", *pts[0]), 2)])
                return 1, rt
            rvec = fb.create_struct_vector(b"".join(struct.pack("<3H", *p) for p in pts), len(pts), 2)
            rt = fb.create_table([(0, "off", rvec)])
            return 2, rt

        s_type, s_off = mk_vec_track(has_s, t9[0:3], bs)
        r_type, r_off = mk_rot_track(has_r, t9[3:6], br)
        t_type, t_off = mk_vec_track(has_t, t9[6:9], bt)
        name_off = fb.create_string(bname)
        bt_off = fb.create_table([
            (0, "off", name_off),
            (1, "u8",  s_type),
            (2, "off", s_off),
            (3, "u8",  r_type),
            (4, "off", r_off),
            (5, "u8",  t_type),
            (6, "off", t_off),
        ])
        track_offs.append(bt_off)

    tracks_vec = fb.create_offset_vector(track_offs)
    skel_tbl = fb.create_table([(0, "off", tracks_vec)])
    info_tbl = fb.create_table([
        (0, "u32", loop),
        (1, "u32", frames),
        (2, "u32", fps),
    ])
    root = fb.create_table([
        (0, "off", info_tbl),
        (1, "off", skel_tbl),
    ])
    return fb.finish(root)


# ---------------------------------------------------------------------------
# LGPE GFBMDL (0x18020511) FlatBuffer Writer
# ---------------------------------------------------------------------------
def _float_to_f16(v: float) -> int:
    return struct.unpack("<H", struct.pack("<e", max(-65504.0, min(65504.0, v))))[0]


def _extract_template_material_params(donor_gfbmdl: bytes, mat_name: str = "BodyA"):
    """Reads BodyA material's Switches, Values, Colors from native LGPE donor gfbmdl (e.g. pm0150_51.gfbmdl)."""
    root = fb_root(donor_gfbmdl)
    vt, _ = fb_vtable(donor_gfbmdl, root)
    matvs, mcnt = fb_vec(donor_gfbmdl, root, vt[6])
    t0 = fb_tbl(donor_gfbmdl, matvs, 0)
    for mi in range(mcnt):
        cand = fb_tbl(donor_gfbmdl, matvs, mi)
        cvt, _ = fb_vtable(donor_gfbmdl, cand)
        if fb_str(donor_gfbmdl, cand, cvt[0]) == mat_name:
            t0 = cand
            break
    mvt, _ = fb_vtable(donor_gfbmdl, t0)

    switches = []
    vs, cnt = fb_vec(donor_gfbmdl, t0, mvt[12])
    for k in range(cnt):
        el = fb_tbl(donor_gfbmdl, vs, k)
        evt, _ = fb_vtable(donor_gfbmdl, el)
        name = fb_str(donor_gfbmdl, el, evt[0])
        val = donor_gfbmdl[el + evt[1]] if (len(evt) > 1 and evt[1]) else 0
        switches.append((name, val))

    values = []
    vs, cnt = fb_vec(donor_gfbmdl, t0, mvt[13])
    for k in range(cnt):
        el = fb_tbl(donor_gfbmdl, vs, k)
        evt, _ = fb_vtable(donor_gfbmdl, el)
        name = fb_str(donor_gfbmdl, el, evt[0])
        val = struct.unpack_from("<f", donor_gfbmdl, el + evt[1])[0] if (len(evt) > 1 and evt[1]) else 0.0
        values.append((name, val))

    colors = []
    vs, cnt = fb_vec(donor_gfbmdl, t0, mvt[14])
    for k in range(cnt):
        el = fb_tbl(donor_gfbmdl, vs, k)
        evt, _ = fb_vtable(donor_gfbmdl, el)
        name = fb_str(donor_gfbmdl, el, evt[0])
        c3 = struct.unpack_from("<3f", donor_gfbmdl, el + evt[1]) if (len(evt) > 1 and evt[1]) else (1.0, 1.0, 1.0)
        colors.append((name, c3))

    return switches, values, colors


def _map_usum_wrap_to_lgpe(w: int) -> int:
    # PICA200 wrap: 0=ClampToEdge, 1=ClampToBorder, 2=Repeat, 3=MirroredRepeat
    # LGPE GFBMDL TextureMapping WrapMode: 0=Repeat, 1=Clamp, 2=Mirror
    if w == 3:
        return 2  # Mirror
    if w in (0, 1):
        return 1  # Clamp
    return 0      # Repeat


def build_gfbmdl(model: dict, tex_bindings: dict, donor_gfbmdl: bytes, pm_id: str, lta_name: str = "pm0150_51_lta") -> bytes:
    """
    Builds a native LGPE 0x18020511 GFBMDL FlatBuffer from parsed USUM GFModel using native
    LGPE pm0150_51 BodyA PokeDefaultShader (NormalMapEnable=0, 9 samplers, 48B 7-attr vertices).
    """
    tpl_switches, tpl_values, tpl_colors = _extract_template_material_params(donor_gfbmdl, "BodyA")
    fb = FBBuilder()

    # 1. Build unified TextureNames list
    tex_list = ["dummy_col", "white_amb", lta_name, "projection_effect_col"]
    tex_to_idx = {n: i for i, n in enumerate(tex_list)}

    def add_tex(n: str) -> int:
        if n not in tex_to_idx:
            tex_to_idx[n] = len(tex_list)
            tex_list.append(n)
        return tex_to_idx[n]

    for mi in range(len(model["materials"])):
        tb = tex_bindings[mi]
        add_tex(tb["col"])
        add_tex(tb["amb"])
        add_tex(tb["nor"])

    # 2. Build Materials (opaque -> native LGPE BodyA; transparent/iris/wing/fire -> native LGPE BodyAlpha from pm0123_00 BodyB00!)
    has_any_alpha = any(tex_bindings[mi].get("is_alpha", False) for mi in range(len(model["materials"])))
    mat_offs = []
    mat_names = []
    for mi, m in enumerate(model["materials"]):
        tb = tex_bindings[mi]
        mname = m["name"]
        mat_names.append(mname)
        is_alpha = tb.get("is_alpha", False)

        # Exact 9 samplers expected by native LGPE BodyA.bnsh_fsh (pm0150_51):
        # Col0Tex, EmissionMaskTex, ColSdw0Tex, LyCol0Tex, AmbientTex, NormalMapTex, LightTblTex, SphereMapTex, EffectTex
        wu = _map_usum_wrap_to_lgpe(tb["wrap_u"])
        wv = _map_usum_wrap_to_lgpe(tb["wrap_v"])
        sampler_specs = [
            ("Col0Tex",         tex_to_idx[tb["col"]], wu, wv),
            ("EmissionMaskTex", tex_to_idx["dummy_col"], 0, 0),
            ("ColSdw0Tex",      tex_to_idx[tb["col"]], wu, wv),
            ("LyCol0Tex",       tex_to_idx["dummy_col"], 0, 0),
            ("AmbientTex",      tex_to_idx["white_amb"], 0, 0),
            ("NormalMapTex",    tex_to_idx["dummy_col"], 0, 0),
            ("LightTblTex",     tex_to_idx[lta_name], 1, 1),
            ("SphereMapTex",    tex_to_idx["dummy_col"], 0, 0),
            ("EffectTex",       tex_to_idx["projection_effect_col"], 0, 0),
        ]
        tm_offs = []
        for s_name, t_idx, swu, swv in sampler_specs:
            p_tbl = fb.create_table([
                (1, "u32", swu),
                (2, "u32", swv),
            ])
            s_off = fb.create_string(s_name)
            tm_offs.append(fb.create_table([
                (0, "off", s_off),
                (1, "u32", t_idx),
                (2, "off", p_tbl),
            ]))
        tm_vec = fb.create_offset_vector(tm_offs)

        # Switches (native LGPE cel-shading: NormalMapEnable=0, AmbientMapEnable=1 with white dummy_col)
        sw_offs = []
        for s_name, s_val in tpl_switches:
            v = s_val
            if s_name == "NormalMapEnable":
                v = 0
            elif s_name == "AmbientMapEnable":
                v = 1
            so = fb.create_string(s_name)
            sw_offs.append(fb.create_table([(0, "off", so), (1, "u8", v)]))
        sw_vec = fb.create_offset_vector(sw_offs)

        # Values (inject exact USUM UV scale & translate!)
        val_offs = []
        for v_name, v_val in tpl_values:
            fv = v_val
            if v_name == "ColorUVScaleU":
                fv = tb["scale_u"]
            elif v_name == "ColorUVScaleV":
                fv = tb["scale_v"]
            elif v_name == "ColorUVTranslateU":
                fv = tb["trans_u"]
            elif v_name == "ColorUVTranslateV":
                fv = tb["trans_v"]
            elif v_name == "NormalMapUVScaleU":
                fv = 1.0
            elif v_name == "NormalMapUVScaleV":
                fv = 1.0
            elif v_name == "LightMul":
                fv = 1.15
            vo = fb.create_string(v_name)
            val_offs.append(fb.create_table([(0, "off", vo), (1, "f32", fv)]))
        val_vec = fb.create_offset_vector(val_offs)

        # Colors: match vibrant native LGPE brightness on 3DS-authored textures (whose whites peak at ~234/255)
        # Keep DeepShadowColor high (~0.88) so the back-facing shadow side in battle stays crisp & bright!
        col_offs = []
        for c_name, c3 in tpl_colors:
            out_c3 = c3
            if c_name == "ConstantColor0":
                out_c3 = (1.12, 1.12, 1.12)
            elif c_name == "ConstantColorSd0":
                out_c3 = (1.05, 1.05, 1.08)
            elif c_name == "DeepShadowColor":
                out_c3 = (0.86, 0.86, 0.90)
            elif c_name == "RimColor":
                out_c3 = (1.0, 1.0, 1.0)
            co = fb.create_string(c_name)
            col_offs.append(fb.create_table([(0, "off", co), (1, "struct", struct.pack("<3f", *out_c3), 4)]))
        col_vec = fb.create_offset_vector(col_offs)

        # Common table (empty table with default values)
        common_tbl = fb.create_table([])

        mn_off = fb.create_string(mname)
        sh_off = fb.create_string("PokeDefaultShader")
        mat_fields = [
            (0,  "off", mn_off),
            (1,  "off", sh_off),
        ]
        if is_alpha:
            mat_fields.append((2, "u32", 1))  # RenderPriority = 1 (draw irises/wings/flames over opaque body)
        mat_fields.extend([
            (3,  "u8",  1),       # RenderLayer
            (4,  "u8",  1),       # unk
        ])
        if is_alpha:
            mat_fields.append((6, "u32", 5))  # AlphaBlend / Transparent mode (matches stock pm0123_00 BodyB00)
        mat_fields.append((7, "u32", 1))      # RenderPass = 1
        if is_alpha:
            mat_fields.append((8, "i32", 1))  # VertexShaderIndex = 1 (BodyAlpha)
        mat_fields.append((9, "i32", -1))     # GeometryShaderIndex (-1 = none)
        if is_alpha:
            mat_fields.append((10, "i32", 1)) # FragmentShaderIndex = 1 (BodyAlpha)
        mat_fields.extend([
            (11, "off", tm_vec),
            (12, "off", sw_vec),
            (13, "off", val_vec),
            (14, "off", col_vec),
            (16, "u8",  1),
            (20, "off", common_tbl),
        ])
        mat_offs.append(fb.create_table(mat_fields))
    mats_vec = fb.create_offset_vector(mat_offs)

    # 3. Combine all submeshes into 1 unified Mesh with 1 Polygon per submesh (native LGPE 48B 7-attr stride!)
    #   0: Position   (type=0,  fmt=0 f32, cnt=3) -> 12B
    #   1: Normal     (type=1,  fmt=1 f16, cnt=4) -> 8B
    #   2: Binormal   (type=2,  fmt=1 f16, cnt=4) -> 8B
    #   3: UV0        (type=3,  fmt=0 f32, cnt=2) -> 8B
    #   4: Color0     (type=7,  fmt=3 u8,  cnt=4) -> 4B  (native LGPE matches USUM (255,255,255,A) 1:1!)
    #   5: BoneID     (type=11, fmt=3 u8,  cnt=4) -> 4B
    #   6: BoneWeight (type=12, fmt=8 u8n, cnt=4) -> 4B
    vbuf = bytearray()
    poly_offs = []
    v_offset = 0
    max_bone_idx = max(0, len(model["bones"]) - 1)
    for sm in model["submeshes"]:
        if not sm["verts"] or not sm["indices"]:
            continue
        if tex_bindings.get(sm["mat_idx"], {}).get("is_stencil", False):
            # Skip 3DS FireSten stencil-only shell submeshes so they never render as opaque blocks over flames
            continue
        for (px, py, pz, nx, ny, nz, bx, by, bz, u0, v0, c0, gids, gwts) in sm["verts"]:
            sids = [min(max_bone_idx, g) if w > 0 else 0 for g, w in zip(gids, gwts)]
            vbuf.extend(struct.pack(
                "<3f4H4H2f4B4B4B",
                px, py, pz,
                _float_to_f16(nx), _float_to_f16(ny), _float_to_f16(nz), _float_to_f16(1.0),
                _float_to_f16(bx), _float_to_f16(by), _float_to_f16(bz), _float_to_f16(1.0),
                u0, v0,
                c0[0], c0[1], c0[2], c0[3],
                sids[0], sids[1], sids[2], sids[3],
                gwts[0], gwts[1], gwts[2], gwts[3],
            ))
        shifted = [idx + v_offset for idx in sm["indices"]]
        fvec = fb.create_struct_vector(struct.pack(f"<{len(shifted)}H", *shifted), len(shifted), 2)
        poly_offs.append(fb.create_table([
            (0, "u32", sm["mat_idx"]),
            (1, "off", fvec),
        ]))
        v_offset += len(sm["verts"])

    polys_vec = fb.create_offset_vector(poly_offs)
    attr_specs = [
        (0, 0, 3),
        (1, 1, 4),
        (2, 1, 4),
        (3, 0, 2),
        (7, 3, 4),
        (11, 3, 4),
        (12, 8, 4),
    ]
    attr_offs = [fb.create_table([(0, "u32", t), (1, "u32", f), (2, "u32", c)]) for t, f, c in attr_specs]
    attrs_vec = fb.create_offset_vector(attr_offs)
    data_vec  = fb.create_byte_vector(bytes(vbuf))
    mesh0 = fb.create_table([
        (0, "off", polys_vec),
        (1, "off", attrs_vec),
        (2, "off", data_vec),
    ])
    meshes_vec = fb.create_offset_vector([mesh0])

    # 4. Bones (+ trailing BodySkin mesh-node bone matching stock LGPE)
    zero3 = struct.pack("<3f", 0.0, 0.0, 0.0)
    one3  = struct.pack("<3f", 1.0, 1.0, 1.0)
    bone_offs = []
    for bi, b in enumerate(model["bones"]):
        bname = pm_id if bi == 0 else b["name"]
        bn_off = fb.create_string(bname)
        btype = 0 if bi <= 1 else 1
        fields = [
            (0,  "off", bn_off),
            (1,  "u32", btype),
            (2,  "i32", b["parent"]),
        ]
        if btype == 1:
            fields.append((4, "u8", 1))  # IsSkinJoint (must match btype == 1 in LGPE!)
        fields.extend([
            (5,  "struct", struct.pack("<3f", *b["scale"]), 4),
            (6,  "struct", struct.pack("<3f", *b["rot"]),   4),
            (7,  "struct", struct.pack("<3f", *b["trans"]), 4),
            (8,  "struct", zero3, 4),
            (9,  "struct", zero3, 4),
        ])
        bone_offs.append(fb.create_table(fields))
    body_skin_idx = len(bone_offs)
    bone_offs.append(fb.create_table([
        (0, "off", fb.create_string(f"{pm_id}_BodySkin")),
        (1, "u32", 0),
        (2, "i32", 0),
        (5, "struct", one3, 4),
        (6, "struct", zero3, 4),
        (7, "struct", zero3, 4),
        (8, "struct", zero3, 4),
        (9, "struct", zero3, 4),
    ]))
    bones_vec = fb.create_offset_vector(bone_offs)

    # 5. Groups (1 group pointing to Mesh[0], BoneIndex=body_skin_idx, BBox)
    bbox_bytes = struct.pack("<6f", *model["bbox_min"], *model["bbox_max"])
    grp0 = fb.create_table([
        (0, "u32", body_skin_idx),  # BoneIndex (BodySkin node, matches stock LGPE)
        (1, "u32", 0),              # MeshIndex
        (2, "struct", bbox_bytes, 4),
    ])
    groups_vec = fb.create_offset_vector([grp0])

    # 6. Name vectors:
    #    f[2] = TextureNames (.bntx)
    #    f[3] = VertexShaderNames (.bnsh_vsh)
    #    f[4] = GeometryShaderNames (.bnsh_gsh)
    #    f[5] = FragmentShaderNames (.bnsh_fsh)  <-- MUST list only existing .bnsh_fsh files!
    tex_names_vec = fb.create_offset_vector([fb.create_string(s) for s in tex_list])
    sh_names = ["BodyA", "BodyAlpha"] if has_any_alpha else ["BodyA"]
    vsh_names_vec = fb.create_offset_vector([fb.create_string(s) for s in sh_names])
    gsh_names_vec = fb.create_offset_vector([])
    fsh_names_vec = fb.create_offset_vector([fb.create_string(s) for s in sh_names])
    col_vec       = fb.create_offset_vector([])
    rig_vec       = fb.create_offset_vector([])

    # 7. Root Model table
    root = fb.create_table([
        (0,  "u32", 0x18020511),
        (1,  "struct", bbox_bytes, 4),
        (2,  "off", tex_names_vec),
        (3,  "off", vsh_names_vec),
        (4,  "off", gsh_names_vec),
        (5,  "off", fsh_names_vec),
        (6,  "off", mats_vec),
        (7,  "off", groups_vec),
        (8,  "off", meshes_vec),
        (9,  "off", bones_vec),
        (10, "off", col_vec),
        (11, "off", rig_vec),
    ])
    return fb.finish(root)


# ---------------------------------------------------------------------------
# Calibrated LGPE gfbpokecfg generator from 3D BBox
# ---------------------------------------------------------------------------
def build_gfbpokecfg_from_bbox(bbox_min, bbox_max, donor_cfg: bytes) -> bytes:
    """
    Generates a calibrated LGPE .gfbpokecfg from 3D bounding box matching stock LGPE layout:
      f8..f10: height/scale metrics
      f11..f13: (min_x, min_y, min_z)
      f14..f16: (max_x, max_y, max_z)
      f17..f20: Summary/Pokedex camera params with f18 + f19 == -120
    """
    root = fb_root(donor_cfg)
    vt, _ = fb_vtable(donor_cfg, root)

    min_x, min_y, min_z = float(bbox_min[0]), float(bbox_min[1]), float(bbox_min[2])
    max_x, max_y, max_z = float(bbox_max[0]), float(bbox_max[1]), float(bbox_max[2])
    height = max(25.0, max_y - min(0.0, min_y))
    width  = max(20.0, max_x - min_x)
    cam_ref = max(height, width * 0.72)

    f8  = float(round(height))
    f9  = float(round(height))
    f10 = float(round(height * 1.15))
    f17 = float(round(cam_ref * 2.1 + 30.0))
    f18 = float(round(-cam_ref * 1.35))
    f19 = float(-120.0 - f18)  # LGPE invariant: f18 + f19 == -120
    f20 = float(round(height * 1.65 + 20.0))

    out = bytearray(donor_cfg)
    overrides = {
        8:  f8,    9:  f9,    10: f10,
        11: min_x, 12: min_y, 13: min_z,
        14: max_x, 15: max_y, 16: max_z,
        17: f17,   18: f18,   19: f19,   20: f20,
    }
    for fi, val in overrides.items():
        if fi < len(vt) and vt[fi]:
            struct.pack_into("<f", out, root + vt[fi], val)
    return bytes(out)


# ---------------------------------------------------------------------------
# Full End-to-End UltraSun Slot -> LGPE GFPAK Converter
# ---------------------------------------------------------------------------
# Mapping from LGPE animation filenames -> UltraSun (+4 battle or +6 move) slot index
# 100% verified frame-for-frame against LGPE pm0065_51 (Mega Alakazam) & pm0150_51 (Mega Mewtwo X) vs USUM:
#   +4[0]=ba10_waitA01, +4[1]=ba10_waitB01,
#   +4[3]=ba01_landA01, +4[4]=ba01_landB01, +4[5]=ba01_landC01, +4[6]=ba01_land01 (floating),
#   +4[7]=ba02_megaappeal01 (90f Mega Evolution pose/roar!),
#   +4[8]=ba20_buturi01 (Physical 1), +4[9]=ba20_buturi02 (Physical 2),
#   +4[12]=ba21_tokusyu01 (Special 1), +4[13]=ba21_tokusyu02 (Special 2),
#   +4[16]=ba30_damageS01 (Damage), +4[17]=ba41_down01 (Faint/Down), +4[22]=mouth01 (Jaw),
#   +6[0]=fi01_wait01, +6[2]=fi20_walk01, +6[3]=fi21_run01
_LGPE_TO_USUM_ANM = {
    "ba10_waitA01":      ("btl", [0]),
    "ba10_waitB01":      ("btl", [1, 0]),
    "ba11_waitB01":      ("btl", [1, 0]),
    "ba12_waitC01":      ("btl", [1, 0]),
    "ba01_jump01":       ("btl", [3, 6, 0]),
    "ba01_land01":       ("btl", [6, 3, 5, 0]),
    "ba01_landA01":      ("btl", [3, 6, 0]),
    "ba01_landB01":      ("btl", [4, 3, 6, 0]),
    "ba01_landC01":      ("btl", [5, 3, 6, 0]),
    "ba02_megaappeal01": ("btl", [7, 8, 1, 0]),
    "ba20_buturi01":     ("btl", [8, 9, 12, 0]),
    "ba20_buturi02":     ("btl", [9, 8, 12, 0]),
    "ba21_buturi02":     ("btl", [9, 8, 12, 0]),
    "ba22_buturi03":     ("btl", [8, 9, 0]),
    "ba21_tokusyu01":    ("btl", [12, 13, 8, 0]),
    "ba21_tokusyu02":    ("btl", [13, 12, 8, 0]),
    "ba25_tokusyu01":    ("btl", [12, 13, 8, 0]),
    "ba26_tokusyu02":    ("btl", [13, 12, 8, 0]),
    "ba27_tokusyu03":    ("btl", [12, 8, 0]),
    "ba30_damageS01":    ("btl", [16, 0]),
    "ba30_damageA01":    ("btl", [16, 0]),
    "ba31_damageB01":    ("btl", [16, 0]),
    "ba40_down01":       ("btl", [17, 16, 0]),
    "ba41_down01":       ("btl", [17, 16, 0]),
    "ba41_down02":       ("btl", [17, 0]),
    "ba50_landA01":      ("btl", [3, 6, 0]),
    "ba51_landB01":      ("btl", [4, 3, 6, 0]),
    "ba52_landC01":      ("btl", [5, 3, 6, 0]),
    "ba60_roar01":       ("btl", [7, 8, 1, 0]),
    "ba70_mega01":       ("btl", [7, 8, 1, 0]),
    "mouth01":           ("btl_opt", [22]),
    "eye01":             ("noop", []),
    "kw01_wait01":       ("btl", [0]),
    "kw02_wait02":       ("btl", [1, 0]),
    "kw10_happy01":      ("btl", [7, 1, 0]),
    "kw11_happy02":      ("btl", [1, 0]),
    "kw20_walk01":       ("mov", [2, 0]),
    "kw21_run01":        ("mov", [3, 2, 0]),
    "kw30_sleep01":      ("btl", [0]),
    "kw31_sleep02":      ("btl", [0]),
    "kw32_sleep03":      ("btl", [0]),
    "fi01_wait01":       ("mov", [0]),
    "fi02_wait02":       ("btl", [1, 0]),
    "fi10_glad01":       ("btl", [7, 1, 0]),
    "fi20_walk01":       ("mov", [2, 0]),
    "fi21_run01":        ("mov", [3, 2, 0]),
    "fi30_turnL01":      ("mov", [2, 0]),
    "fi31_turnR01":      ("mov", [2, 0]),
    "fi40_land01":       ("btl", [3, 6, 0]),
}


def _extract_donor_assets(donor_gfpak_path: str, anmcfg_donor_gfpak: str = None, anmcfg_donor_pm_id: str = "pm0150_51"):
    """Extracts reusable NATIVE LGPE BodyA BNSH shaders, utility BNTX (dummy_col, lta, effect),
    donor GFBMDL, gfbpokecfg, and 4 gfbanmcfg directly from stock LGPE pm0150_51.gfpak (or donor_gfpak_path)."""
    src_pak = anmcfg_donor_gfpak or donor_gfpak_path
    src_pm = anmcfg_donor_pm_id
    fh, folders, ents = read_gfpak_raw(src_pak)
    lta_name = f"{src_pm}_lta"
    assets = {"bnsh": {}, "util_bntx": {}, "anmcfg": {}, "anmcfg_pm_id": src_pm, "lta_name": lta_name, "gfbmdl": None, "pokecfg": None}

    probe_names = [
        f"bin/pokemon/{src_pm}/mdl/BodyA.bnsh_vsh",
        f"bin/pokemon/{src_pm}/mdl/BodyA.bnsh_fsh",
        f"bin/pokemon/{src_pm}/mdl/{lta_name}.bntx",
        f"bin/pokemon/{src_pm}/mdl/dummy_col.bntx",
        f"bin/pokemon/{src_pm}/mdl/projection_effect_col.bntx",
        f"bin/pokemon/{src_pm}/mdl/{src_pm}.gfbmdl",
        f"bin/pokemon/{src_pm}/{src_pm}.gfbpokecfg",
        f"bin/pokemon/{src_pm}/anm/{src_pm}_field01.gfbanmcfg",
        f"bin/pokemon/{src_pm}/anm/{src_pm}_battle01.gfbanmcfg",
        f"bin/pokemon/{src_pm}/anm/{src_pm}_capture01.gfbanmcfg",
        f"bin/pokemon/{src_pm}/anm/{src_pm}_app01.gfbanmcfg",
    ]
    hmap = {fnv1a_64(n): n for n in probe_names}
    for h, ent in zip(fh, ents):
        if h in hmap:
            name = hmap[h]
            dec = ent[5]
            base = os.path.basename(name)
            if ".bnsh_" in base:
                assets["bnsh"][base] = dec
            elif base.endswith(".bntx"):
                assets["util_bntx"][base] = dec
            elif base.endswith(".gfbmdl"):
                assets["gfbmdl"] = dec
            elif base.endswith(".gfbpokecfg"):
                assets["pokecfg"] = dec
            elif base.endswith(".gfbanmcfg"):
                suffix = base.replace(f"{src_pm}_", "")
                assets["anmcfg"][suffix] = dec

    if donor_gfpak_path and donor_gfpak_path != src_pak:
        # Optionally override the 4 gfbanmcfg files from donor_gfpak_path (e.g. wild-capturable pm0106_00)
        d_pm = os.path.splitext(os.path.basename(donor_gfpak_path))[0]
        dfh, _, dents = read_gfpak_raw(donor_gfpak_path)
        anm_probes = {
            fnv1a_64(f"bin/pokemon/{d_pm}/anm/{d_pm}_{sfx}.gfbanmcfg"): f"{sfx}.gfbanmcfg"
            for sfx in ("field01", "battle01", "capture01", "app01")
        }
        got_anm = {}
        for h, ent in zip(dfh, dents):
            if h == fnv1a_64(f"bin/pokemon/{d_pm}/{d_pm}.gfbpokecfg"):
                assets["pokecfg"] = ent[5]
            elif h in anm_probes:
                got_anm[anm_probes[h]] = ent[5]
        if len(got_anm) == 4:
            assets["anmcfg"] = got_anm
            assets["anmcfg_pm_id"] = d_pm

    # Also extract native LGPE transparent PokeDefaultShader (BodyB00 from pm0123_00 Scyther -> BodyAlpha)
    # Identical 9 samplers & switches to BodyA, with native alpha-blending for irises/wings/flames/cutouts!
    alpha_pak = os.path.join(os.path.dirname(src_pak), "pm0123_00.gfpak")
    if os.path.exists(alpha_pak):
        afh, _, aents = read_gfpak_raw(alpha_pak)
        for ext in ("bnsh_vsh", "bnsh_fsh"):
            ah = fnv1a_64(f"bin/pokemon/pm0123_00/mdl/BodyB00.{ext}")
            if ah in afh:
                assets["bnsh"][f"BodyAlpha.{ext}"] = aents[afh.index(ah)][5]

    assert assets["gfbmdl"] and "BodyA.bnsh_vsh" in assets["bnsh"] and "BodyA.bnsh_fsh" in assets["bnsh"] and len(assets["anmcfg"]) == 4, \
        f"Missing donor assets in {src_pak}: bnsh={list(assets['bnsh'].keys())} anmcfg={list(assets['anmcfg'].keys())} util={list(assets['util_bntx'].keys())}"
    return assets


def _patch_anmcfg_pm_id(cfg_bytes: bytes, old_pm: str, new_pm: str) -> bytes:
    """Replaces equal-length pmXXXX_YY strings inside an LGPE .gfbanmcfg FlatBuffer."""
    assert len(old_pm) == len(new_pm), "pm_id must be 9 chars (pmXXXX_YY)"
    return cfg_bytes.replace(old_pm.encode("ascii"), new_pm.encode("ascii"))


def _extract_anm_names_from_anmcfg(cfg_bytes: bytes, pm_id: str):
    """Finds all pmXXXX_YY_*.gfbanm basenames referenced in a .gfbanmcfg."""
    import re
    return set(re.findall(rb"(" + pm_id.encode("ascii") + rb"_[A-Za-z0-9_]+\.gfbanm)", cfg_bytes))


def convert_usum_slot_to_gfpak(
    garc: USUMModelsGARC,
    model_slot: int,
    pm_id: str,
    out_gfpak_path: str,
    donor_assets: dict,
):
    """
    Converts UltraSun /a/0/9/4 `model_slot` into a complete LGPE `pmXXXX_YY.gfpak`.
    """
    slot_data = garc.read_model_slot(model_slot)
    model = parse_gf_model(slot_data["model_pc"][0])

    # 1. Decode all Normal & Shiny textures from USUM
    # Note: flip_y=False matches LGPE BNTX + BodyA shader V-sampling (1 - frac(v)) 1:1
    # for BodyA, BodyB, Normal maps, AND 4-row Eye atlases (wide-open eyes sit at top band!).
    norm_tex = {}
    for tbuf in slot_data["tex_pc"]:
        if len(tbuf) >= 0x80 and struct.unpack_from("<I", tbuf, 0)[0] == 0x15041213:
            tname, w, h, rgba = decode_gf_texture(tbuf, flip_y=False)
            norm_tex[tname] = (w, h, rgba)

    shiny_tex = {}
    for tbuf in slot_data["shiny_pc"]:
        if len(tbuf) >= 0x80 and struct.unpack_from("<I", tbuf, 0)[0] == 0x15041213:
            tname, w, h, rgba = decode_gf_texture(tbuf, flip_y=False)
            shiny_tex[tname] = (w, h, rgba)

    # 2. Build BNTX files & material bindings
    # Include a true pure-white 4x4 white_amb.bntx (stock dummy_col is a ~75% gray checkerboard!)
    bntx_files = {
        "white_amb.bntx": build_bntx_single_rgba8("white_amb", 4, 4, b"\xff" * (4 * 4 * 4), srgb=False),
    }  # filename (e.g. pm0448_51_BodyA_col.bntx) -> bytes
    tex_bindings = {}
    for mi, m in enumerate(model["materials"]):
        u0 = m["units"][0] if len(m["units"]) > 0 else None
        u1 = m["units"][1] if len(m["units"]) > 1 else None
        u2 = m["units"][2] if len(m["units"]) > 2 else None

        mname = m["name"]
        mshd = m["shader"]
        is_stencil = ("FireSten" in mname or "FireSten" in mshd)

        col_u = u0
        mask_src = None
        if u0 and ("Mask" in u0["tex"]) and u1 and (u1["tex"] in norm_tex) and not any(k in u1["tex"] for k in ("Dummy", "Mask", "Nor")):
            # Multi-texture effect (e.g. Yveltal/Cosmoem): u0 is alpha mask, u1 is color texture
            col_u = u1
            mask_src = u0["tex"]

        col_src = col_u["tex"] if col_u else None
        nor_src = None
        for u in m["units"]:
            if "Nor" in u["tex"] or "nor" in u["tex"]:
                nor_src = u["tex"]
                break

        # Clean unique LGPE texture stem per material index
        mat_tag = "".join(ch if (ch.isalnum() or ch == "_") else "_" for ch in mname)
        col_stem = f"{pm_id}_m{mi}_{mat_tag}_col"

        has_tex_alpha = False
        if col_src and col_src in norm_tex:
            w, h, rgba = norm_tex[col_src]
            sw, sh, srgba = shiny_tex.get(col_src, (w, h, rgba))
            if mask_src and mask_src in norm_tex:
                mw, mh, mrgba = norm_tex[mask_src]
                if mw == w and mh == h:
                    ba_n = bytearray(rgba)
                    ba_s = bytearray(srgba)
                    for px in range(0, len(ba_n), 4):
                        ba_n[px + 3] = mrgba[px]
                        if px + 3 < len(ba_s):
                            ba_s[px + 3] = mrgba[px]
                    rgba, srgba = bytes(ba_n), bytes(ba_s)
            # Check if texture actually uses alpha transparency/cutout (e.g. Medicham Iris1.tga, wings, flames)
            has_tex_alpha = any(a < 250 for a in rgba[3::4])
            if f"{col_stem}.bntx" not in bntx_files:
                bntx_files[f"{col_stem}.bntx"] = build_bntx_single_rgba8(col_stem, w, h, rgba, srgb=True)
            # Shiny texture (_col_rare)
            if f"{col_stem}_rare.bntx" not in bntx_files:
                bntx_files[f"{col_stem}_rare.bntx"] = build_bntx_single_rgba8(f"{col_stem}_rare", sw, sh, srgba, srgb=True)
            col_name = col_stem
        else:
            col_name = "dummy_col"

        is_alpha = (not is_stencil) and (
            has_tex_alpha
            or any(k in mshd for k in ("Tra", "CutOut", "Billbord", "FireCore", "Iris"))
        )

        # Native LGPE BodyA/BodyAlpha uses clean vertex-normal cel-shading (NormalMapEnable=0), so skip 3DS normal maps!
        tex_bindings[mi] = {
            "col": col_name,
            "amb": "dummy_col",
            "nor": "dummy_col",
            "has_amb": False,
            "has_nor": False,
            "is_alpha": is_alpha,
            "is_stencil": is_stencil,
            "scale_u": col_u["scale"][0] if col_u else 1.0,
            "scale_v": col_u["scale"][1] if col_u else 1.0,
            "trans_u": col_u["trans"][0] if col_u else 0.0,
            "trans_v": col_u["trans"][1] if col_u else 0.0,
            "wrap_u":  col_u["wrap"][0]  if col_u else 2,
            "wrap_v":  col_u["wrap"][1]  if col_u else 2,
        }

    # 3. Build Normal + Shiny GFBMDL
    lta_name = donor_assets.get("lta_name", "pm0150_51_lta")
    gfbmdl_bytes = build_gfbmdl(model, tex_bindings, donor_assets["gfbmdl"], pm_id, lta_name=lta_name)
    rare_bindings = {}
    for mi, tb in tex_bindings.items():
        rb = dict(tb)
        if rb["col"] != "dummy_col" and f"{rb['col']}_rare.bntx" in bntx_files:
            rb["col"] = f"{rb['col']}_rare"
        rare_bindings[mi] = rb
    gfbmdl_rare_bytes = build_gfbmdl(model, rare_bindings, donor_assets["gfbmdl"], pm_id, lta_name=lta_name)

    # 4. Build GFBANM clips from UltraSun battle (+4) and move (+6) motions
    parsed_btl = {}
    for idx, abuf in enumerate(slot_data["anm_btl"]):
        if len(abuf) >= 20 and struct.unpack_from("<I", abuf, 0)[0] == 0x00060000:
            mot = parse_gf_motion(abuf)
            if mot:
                parsed_btl[idx] = mot
    parsed_mov = {}
    for idx, abuf in enumerate(slot_data["anm_mov"]):
        if len(abuf) >= 20 and struct.unpack_from("<I", abuf, 0)[0] == 0x00060000:
            mot = parse_gf_motion(abuf)
            if mot:
                parsed_mov[idx] = mot

    # Cache converted gfbanm bytes by (pool, slot_idx) so duplicates compile once
    anm_cache = {}
    noop_anm = build_gfbanm({"frames": 1, "loop": True, "bones": {}}, model["bones"])

    def get_anm_bytes(pool_name, candidates):
        if pool_name == "noop":
            return noop_anm
        if pool_name == "btl_opt":
            for c in candidates:
                if c in parsed_btl:
                    key = ("btl", c)
                    if key not in anm_cache:
                        anm_cache[key] = build_gfbanm(parsed_btl[c], model["bones"])
                    return anm_cache[key]
            return noop_anm
        pool = parsed_btl if pool_name == "btl" else parsed_mov
        for c in candidates:
            if c in pool:
                key = (pool_name, c)
                if key not in anm_cache:
                    anm_cache[key] = build_gfbanm(pool[c], model["bones"])
                return anm_cache[key]
        # Fallback to WaitA01 (btl[0]) or any valid animation
        for p_nm, p_dict in [("btl", parsed_btl), ("mov", parsed_mov)]:
            if 0 in p_dict:
                key = (p_nm, 0)
                if key not in anm_cache:
                    anm_cache[key] = build_gfbanm(p_dict[0], model["bones"])
                return anm_cache[key]
            for k in sorted(p_dict):
                key = (p_nm, k)
                if key not in anm_cache:
                    anm_cache[key] = build_gfbanm(p_dict[k], model["bones"])
                return anm_cache[key]
        return noop_anm

    # Patch the 4 donor gfbanmcfg files and discover EVERY .gfbanm filename they reference!
    anmcfg_files = {}
    needed_anms = set()
    src_pm = donor_assets.get("anmcfg_pm_id", "pm0448_00")
    for suffix, raw_cfg in donor_assets["anmcfg"].items():
        patched = _patch_anmcfg_pm_id(raw_cfg, src_pm, pm_id)
        anmcfg_files[f"{pm_id}_{suffix}"] = patched
        for m in _extract_anm_names_from_anmcfg(patched, pm_id):
            needed_anms.add(m.decode("ascii"))

    # Add standard LGPE animation names too
    for tag in _LGPE_TO_USUM_ANM:
        needed_anms.add(f"{pm_id}_{tag}.gfbanm")

    gfbanm_files = {}
    for fname in sorted(needed_anms):
        tag = fname[len(pm_id) + 1:-len(".gfbanm")]
        if tag in _LGPE_TO_USUM_ANM:
            pool_name, cands = _LGPE_TO_USUM_ANM[tag]
        elif "megaappeal" in tag.lower():
            pool_name, cands = ("btl", [7, 8, 1, 0])
        elif "eye" in tag.lower():
            pool_name, cands = ("noop", [])
        elif "mouth" in tag.lower():
            pool_name, cands = ("btl_opt", [22])
        elif "walk" in tag.lower():
            pool_name, cands = ("mov", [2, 0])
        elif "run" in tag.lower():
            pool_name, cands = ("mov", [3, 2, 0])
        elif "buturi" in tag.lower() or "attack" in tag.lower():
            pool_name, cands = ("btl", [8, 9, 12, 0])
        elif "tokusyu" in tag.lower():
            pool_name, cands = ("btl", [12, 13, 8, 0])
        elif "damage" in tag.lower():
            pool_name, cands = ("btl", [16, 0])
        elif "down" in tag.lower():
            pool_name, cands = ("btl", [17, 16, 0])
        elif "roar" in tag.lower() or "glad" in tag.lower() or "happy" in tag.lower():
            pool_name, cands = ("btl", [7, 8, 1, 0])
        elif "land" in tag.lower():
            pool_name, cands = ("btl", [3, 6, 0])
        else:
            pool_name, cands = ("btl", [0])
        gfbanm_files[fname] = get_anm_bytes(pool_name, cands)

    # 5. Calibrated gfbpokecfg
    pokecfg_bytes = build_gfbpokecfg_from_bbox(model["bbox_min"], model["bbox_max"], donor_assets["pokecfg"])

    # 6. Pack into 3-folder LGPE GFPAK (anm/, mdl/, root — MUST match exact trailing slashes!)
    base_dir = f"bin/pokemon/{pm_id}/"
    anm_dir  = f"bin/pokemon/{pm_id}/anm/"
    mdl_dir  = f"bin/pokemon/{pm_id}/mdl/"

    def pack_item(dir_path, fname, raw_bytes):
        full_p = f"{dir_path}{fname}"
        comp = lz4_compress_literal(raw_bytes)
        return (fnv1a_64(full_p), fnv1a_64(fname), 2, len(raw_bytes), comp)

    mot_items = []
    for fname, raw in sorted(gfbanm_files.items()):
        mot_items.append(pack_item(anm_dir, fname, raw))
    for fname, raw in sorted(anmcfg_files.items()):
        mot_items.append(pack_item(anm_dir, fname, raw))

    mdl_items = []
    mdl_items.append(pack_item(mdl_dir, f"{pm_id}.gfbmdl", gfbmdl_bytes))
    mdl_items.append(pack_item(mdl_dir, f"{pm_id}_rare.gfbmdl", gfbmdl_rare_bytes))
    has_any_alpha = any(tb.get("is_alpha", False) for tb in tex_bindings.values())
    for fname, raw in sorted(donor_assets["bnsh"].items()):
        if fname.startswith("BodyAlpha.") and not has_any_alpha:
            continue
        mdl_items.append(pack_item(mdl_dir, fname, raw))
    for fname, raw in sorted(donor_assets["util_bntx"].items()):
        mdl_items.append(pack_item(mdl_dir, fname, raw))
    for fname, raw in sorted(bntx_files.items()):
        mdl_items.append(pack_item(mdl_dir, fname, raw))

    root_items = [pack_item(base_dir, f"{pm_id}.gfbpokecfg", pokecfg_bytes)]

    folder_specs = [
        (fnv1a_64(anm_dir), mot_items),
        (fnv1a_64(mdl_dir), mdl_items),
        (fnv1a_64(base_dir), root_items),
    ]
    write_gfpak(out_gfpak_path, folder_specs)
    return {
        "pm_id": pm_id,
        "bones": len(model["bones"]),
        "verts": sum(len(s["verts"]) for s in model["submeshes"]),
        "tris": sum(len(s["indices"]) // 3 for s in model["submeshes"]),
        "textures": len(bntx_files),
        "anims": len(gfbanm_files),
    }


# ---------------------------------------------------------------------------
# UltraSun 2D Icon Extractor (/a/2/4/4 -> 68x56 A1B5G5R5 for LGPE dummy.arc)
# ---------------------------------------------------------------------------
class USUMIconsGARC(GARCReader):
    def __init__(self, rom_path: str = USUM_ROM_DEFAULT):
        super().__init__(rom_path, USUM_ICONS_GARC_OFF)
        self._index = None

    def _build_index(self):
        if self._index is not None:
            return
        self._index = {}
        for i in range(len(self.entries)):
            if 0 not in self.entries[i]:
                continue
            dec = self.read_decomp(i)
            if len(dec) < 0x80:
                continue
            tname = dec[0x28:0x68].split(b"\x00")[0].decode("ascii", "replace")
            # pokepic_448_01s_n_picfl.tga
            self._index[tname] = i

    def get_icon_rgba(self, species: int, form: int = 0, female: bool = False, shiny: bool = False):
        self._build_index()
        r = "r" if shiny else "n"
        # Try gender tags: s (shared), f (female), m (male), n (genderless)
        gtags = ["f", "s", "n", "m"] if female else ["s", "m", "n", "f"]
        for g in gtags:
            key = f"pokepic_{species:03d}_{form:02d}{g}_{r}_picfl.tga"
            if key in self._index:
                dec = self.read_decomp(self._index[key])
                # _picfl.tga icons in /a/2/4/4 are already pre-flipped vertically
                _, w, h, rgba = decode_gf_texture(dec, flip_y=False)
                return w, h, rgba
        return None


def resize_rgba_bilinear(w: int, h: int, rgba: bytes, dst_w: int, dst_h: int) -> bytes:
    """Clean bilinear resize with premultiplied alpha so icon edges have zero dark halo."""
    # Find tight non-transparent bounding box to frame the 128x128 portrait nicely inside 68x56
    min_x, min_y, max_x, max_y = w, h, 0, 0
    for y in range(h):
        row = y * w * 4
        for x in range(w):
            if rgba[row + x * 4 + 3] > 16:
                if x < min_x: min_x = x
                if x > max_x: max_x = x
                if y < min_y: min_y = y
                if y > max_y: max_y = y
    if max_x <= min_x or max_y <= min_y:
        min_x, min_y, max_x, max_y = 0, 0, w - 1, h - 1

    bw = max_x - min_x + 1
    bh = max_y - min_y + 1
    # Fit inside (dst_w - 4) x (dst_h - 4) preserving aspect ratio
    avail_w = dst_w - 4
    avail_h = dst_h - 4
    scale = min(avail_w / bw, avail_h / bh)
    out_w = max(1, int(round(bw * scale)))
    out_h = max(1, int(round(bh * scale)))
    off_x = (dst_w - out_w) // 2
    off_y = (dst_h - out_h) // 2

    out = bytearray(dst_w * dst_h * 4)
    for dy in range(out_h):
        sy = min_y + (dy + 0.5) / scale - 0.5
        y0 = max(0, min(h - 1, int(math.floor(sy))))
        y1 = max(0, min(h - 1, y0 + 1))
        fy = sy - y0
        for dx in range(out_w):
            sx = min_x + (dx + 0.5) / scale - 0.5
            x0 = max(0, min(w - 1, int(math.floor(sx))))
            x1 = max(0, min(w - 1, x0 + 1))
            fx = sx - x0
            # Premultiplied bilinear sample
            o00 = (y0 * w + x0) * 4; o10 = (y0 * w + x1) * 4
            o01 = (y1 * w + x0) * 4; o11 = (y1 * w + x1) * 4
            w00 = (1 - fx) * (1 - fy); w10 = fx * (1 - fy)
            w01 = (1 - fx) * fy;       w11 = fx * fy
            a00, a10, a01, a11 = rgba[o00 + 3], rgba[o10 + 3], rgba[o01 + 3], rgba[o11 + 3]
            a = w00 * a00 + w10 * a10 + w01 * a01 + w11 * a11
            if a < 1.0:
                continue
            r = (w00 * rgba[o00] * a00 + w10 * rgba[o10] * a10 + w01 * rgba[o01] * a01 + w11 * rgba[o11] * a11) / a
            g = (w00 * rgba[o00 + 1] * a00 + w10 * rgba[o10 + 1] * a10 + w01 * rgba[o01 + 1] * a01 + w11 * rgba[o11 + 1] * a11) / a
            b = (w00 * rgba[o00 + 2] * a00 + w10 * rgba[o10 + 2] * a10 + w01 * rgba[o01 + 2] * a01 + w11 * rgba[o11 + 2] * a11) / a
            do = ((off_y + dy) * dst_w + (off_x + dx)) * 4
            out[do]     = _clamp8(int(round(r)))
            out[do + 1] = _clamp8(int(round(g)))
            out[do + 2] = _clamp8(int(round(b)))
            out[do + 3] = _clamp8(int(round(a)))
    return bytes(out)


# ---------------------------------------------------------------------------
# UltraSun Hand-Drawn 3DS Pixel-Art Party Icons (/a/0/6/2 -> LGPE 68x56 style)
# ---------------------------------------------------------------------------
USUM_PIXEL_ICONS_GARC_OFF = 0x4873940


class USUMPixelIconsGARC(GARCReader):
    """Reads authentic hand-drawn Game Freak 3DS pixel-art box/party icons from USUM /a/0/6/2."""
    def __init__(self, rom_path: str = USUM_ROM_DEFAULT):
        super().__init__(rom_path, USUM_PIXEL_ICONS_GARC_OFF)

    def get_icon_rgba(self, entry_idx: int):
        """Decodes BFLIM (64x32, fmt=7 RGBA5551, flags=4 rotated 90 deg) -> tight-cropped upright (w, h, rgba)."""
        dec = self.read_decomp(entry_idx)
        imag_pos = dec.rfind(b"imag")
        if imag_pos < 0:
            return None
        fw, fh, _align = struct.unpack_from("<HHH", dec, imag_pos + 8)
        fmt, flags = dec[imag_pos + 14], dec[imag_pos + 15]
        out = bytearray(fw * fh * 4)
        pw, ph = (fh, fw) if flags == 4 else (fw, fh)
        pidx = 0
        for ty in range(ph // 8):
            for tx in range(pw // 8):
                for i in range(64):
                    lx = (i & 1) | ((i >> 1) & 2) | ((i >> 2) & 4)
                    ly = ((i >> 1) & 1) | ((i >> 2) & 2) | ((i >> 3) & 4)
                    px = tx * 8 + lx
                    py = ty * 8 + ly
                    v = struct.unpack_from("<H", dec, pidx)[0]
                    pidx += 2
                    a = (v & 1) * 255
                    b = (((v >> 1) & 0x1F) * 255 + 15) // 31
                    g = (((v >> 6) & 0x1F) * 255 + 15) // 31
                    r = (((v >> 11) & 0x1F) * 255 + 15) // 31
                    if flags == 4:
                        x = py
                        y = fh - 1 - px
                    else:
                        x = px
                        y = py
                    o = (y * fw + x) * 4
                    out[o:o + 4] = bytes([r, g, b, a])
        xs = [x for y in range(fh) for x in range(fw) if out[(y * fw + x) * 4 + 3] > 0]
        ys = [y for y in range(fh) for x in range(fw) if out[(y * fw + x) * 4 + 3] > 0]
        if not xs:
            return None
        x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
        cw, ch = x1 - x0 + 1, y1 - y0 + 1
        crop = bytearray(cw * ch * 4)
        for y in range(ch):
            for x in range(cw):
                so = ((y0 + y) * fw + (x0 + x)) * 4
                do = (y * cw + x) * 4
                crop[do:do + 4] = out[so:so + 4]
        return cw, ch, bytes(crop)


def upscale_usum_pixel_icon_to_lgpe(
    w: int,
    h: int,
    rgba: bytes,
    mega_orb_rgba: bytes = None,
    dst_w: int = 68,
    dst_h: int = 56,
) -> bytes:
    """
    Converts an authentic 3DS pixel-art icon (e.g. 19x24 Mega Lucario) into LGPE Switch 68x56 style:
      1. EPX / Scale2x diagonal-preserving pixel-art 2x upscale (zero blur, exact palette!).
      2. Thin doubled dark-gray 3DS outline -> crisp 1px LGPE near-black (#080810) outline.
      3. Bottom-align at y=53 (matching all stock LGPE icons) & composite official rainbow Mega Stone orb.
    """
    def _px(bw, bh, buf, x, y):
        if 0 <= x < bw and 0 <= y < bh:
            o = (y * bw + x) * 4
            return (buf[o], buf[o + 1], buf[o + 2], buf[o + 3])
        return (0, 0, 0, 0)

    # Pad 1px so EPX & 1px outline never clip
    pw, ph = w + 2, h + 2
    pad = bytearray(pw * ph * 4)
    for y in range(h):
        pad[((y + 1) * pw + 1) * 4 : ((y + 1) * pw + 1 + w) * 4] = rgba[y * w * 4 : (y + 1) * w * 4]

    # Step 1: EPX / AdvMAME2x
    ew, eh = pw * 2, ph * 2
    epx = bytearray(ew * eh * 4)
    for y in range(ph):
        for x in range(pw):
            P = _px(pw, ph, pad, x, y)
            A = _px(pw, ph, pad, x, y - 1)
            B = _px(pw, ph, pad, x + 1, y)
            C = _px(pw, ph, pad, x - 1, y)
            D = _px(pw, ph, pad, x, y + 1)
            if A != D and C != B:
                p1 = C if C == A else P
                p2 = B if A == B else P
                p3 = C if C == D else P
                p4 = B if D == B else P
            else:
                p1 = p2 = p3 = p4 = P
            for dx, dy, val in ((0, 0, p1), (1, 0, p2), (0, 1, p3), (1, 1, p4)):
                o = ((y * 2 + dy) * ew + (x * 2 + dx)) * 4
                epx[o:o + 4] = bytes(val)

    # Cap extreme sprites (e.g. Mega Rayquaza) so height <= 50 and width <= 60 before re-inking
    xs = [x for y in range(eh) for x in range(ew) if epx[(y * ew + x) * 4 + 3] > 0]
    ys = [y for y in range(eh) for x in range(ew) if epx[(y * ew + x) * 4 + 3] > 0]
    bw, bh = (max(xs) - min(xs) + 1), (max(ys) - min(ys) + 1)
    if bw > 58 or bh > 50:
        sc = min(58 / bw, 50 / bh)
        nw, nh = max(1, int(round(ew * sc))), max(1, int(round(eh * sc)))
        scaled = bytearray(nw * nh * 4)
        for y in range(nh):
            sy = min(eh - 1, int(y * eh / nh))
            for x in range(nw):
                sx = min(ew - 1, int(x * ew / nw))
                scaled[(y * nw + x) * 4 : (y * nw + x) * 4 + 4] = epx[(sy * ew + sx) * 4 : (sy * ew + sx) * 4 + 4]
        ew, eh, epx = nw, nh, scaled

    # Step 2: Strip 1px of doubled dark-gray 3DS border & re-ink crisp 1px LGPE black outline
    to_clear = []
    for y in range(eh):
        for x in range(ew):
            r, g, b, a = _px(ew, eh, epx, x, y)
            if a == 0:
                continue
            if (r * 30 + g * 59 + b * 11) // 100 < 85:
                n4 = [_px(ew, eh, epx, x + dx, y + dy)[3] > 0 for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1))]
                if not all(n4) and sum(n4) >= 2:
                    has_dark = any(
                        _px(ew, eh, epx, x + dx, y + dy)[3] > 0
                        and (_px(ew, eh, epx, x + dx, y + dy)[0] * 30
                             + _px(ew, eh, epx, x + dx, y + dy)[1] * 59
                             + _px(ew, eh, epx, x + dx, y + dy)[2] * 11) // 100 < 95
                        for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1))
                    )
                    if has_dark:
                        to_clear.append((x, y))
    for x, y in to_clear:
        epx[(y * ew + x) * 4 : (y * ew + x) * 4 + 4] = b"\x00\x00\x00\x00"

    reinked = bytearray(epx)
    for y in range(eh):
        for x in range(ew):
            r, g, b, a = _px(ew, eh, epx, x, y)
            if a == 0:
                if any(
                    _px(ew, eh, epx, x + dx, y + dy)[3] > 0
                    and (_px(ew, eh, epx, x + dx, y + dy)[0] * 30
                         + _px(ew, eh, epx, x + dx, y + dy)[1] * 59
                         + _px(ew, eh, epx, x + dx, y + dy)[2] * 11) // 100 >= 75
                    for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1))
                ):
                    reinked[(y * ew + x) * 4 : (y * ew + x) * 4 + 4] = b"\x08\x08\x10\xff"
            else:
                if (r * 30 + g * 59 + b * 11) // 100 < 75:
                    if any(_px(ew, eh, epx, x + dx, y + dy)[3] == 0 for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1))):
                        reinked[(y * ew + x) * 4 : (y * ew + x) * 4 + 4] = b"\x08\x08\x10\xff"

    # 3. Step 3: Tight-crop & bottom-align at y=53 (with -5px shift when Mega orb is present)
    xs = [x for y in range(eh) for x in range(ew) if reinked[(y * ew + x) * 4 + 3] > 0]
    ys = [y for y in range(eh) for x in range(ew) if reinked[(y * ew + x) * 4 + 3] > 0]
    if not xs or not ys:
        return bytes(dst_w * dst_h * 4)
    x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
    cw, ch = x1 - x0 + 1, y1 - y0 + 1
    out = bytearray(dst_w * dst_h * 4)
    ox = (dst_w - cw) // 2 + (-5 if mega_orb_rgba is not None else 0)
    oy = max(2, 54 - ch)  # bottom row sits at y=53, matching all stock LGPE icons
    for y in range(ch):
        dy = oy + y
        if not (0 <= dy < dst_h):
            continue
        for x in range(cw):
            dx = ox + x
            if not (0 <= dx < dst_w):
                continue
            so = ((y0 + y) * ew + (x0 + x)) * 4
            if reinked[so + 3] > 0:
                do = (dy * dst_w + dx) * 4
                out[do:do + 4] = reinked[so:so + 4]

    if mega_orb_rgba is not None:
        for i in range(0, min(len(out), len(mega_orb_rgba)), 4):
            if mega_orb_rgba[i + 3] > 0:
                out[i:i + 4] = mega_orb_rgba[i:i + 4]
    return bytes(out)


if __name__ == "__main__":
    # Self-test: convert Mega Lucario (slot=641 -> pm0448_51.gfpak)!
    donor_path = r"c:\PORTS a PC\Switch2\pokemonletsgo\mods\pilot_lucario\romfs\bin\archive\pokemon\pm0448_00.gfpak"
    out_path   = r"c:\PORTS a PC\Switch2\pokemonletsgo\mods\pilot_lucario\romfs\bin\archive\pokemon\pm0448_51.gfpak"
    garc = USUMModelsGARC()
    donor = _extract_donor_assets(donor_path)
    info = convert_usum_slot_to_gfpak(garc, 641, "pm0448_51", out_path, donor)
    garc.close()
    print("[SELF-TEST OK] Mega Lucario:", info)
