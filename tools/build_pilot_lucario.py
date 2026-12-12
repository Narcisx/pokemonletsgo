#!/usr/bin/env python3
"""
Pilot mod builder for adding Lucario (#448) from Pokemon Shield to Pokemon Let's Go (letsgo-recomp).
Outputs a LayeredFS mod at: mods/pilot_lucario/romfs/
"""
import os
import re
import struct

ROOT = os.path.abspath(".")
LGPE = os.path.join(ROOT, "extracted", "romfs")
SHIELD = os.environ.get("SHIELD_EXTRACTED_DIR") or os.path.join(ROOT, "CopiasJuegos", "Shield_Extracted")
OUT_ROMFS = os.path.join(ROOT, "mods", "pilot_lucario", "romfs")

# ---------------------------------------------------------------------------
# Hash & LZ4 helpers
# ---------------------------------------------------------------------------
def fnv1a_64(s: str) -> int:
    h = 0xCBF29CE484222645
    for b in s.encode("utf-8"):
        h ^= b
        h = (h * 0x00000100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h

def lz4_decompress(src: bytes, expected_size: int) -> bytes:
    out = bytearray()
    i, n = 0, len(src)
    while i < n:
        token = src[i]; i += 1
        lit_len = token >> 4
        if lit_len == 15:
            while i < n:
                b = src[i]; i += 1
                lit_len += b
                if b != 255:
                    break
        out.extend(src[i:i + lit_len]); i += lit_len
        if i >= n:
            break
        off = src[i] | (src[i + 1] << 8); i += 2
        match_len = (token & 0x0F) + 4
        if (token & 0x0F) == 15:
            while i < n:
                b = src[i]; i += 1
                match_len += b
                if b != 255:
                    break
        start = len(out) - off
        for k in range(match_len):
            out.append(out[start + k])
    assert len(out) == expected_size, f"LZ4 size mismatch {len(out)} != {expected_size}"
    return bytes(out)

def lz4_compress_literal(raw: bytes) -> bytes:
    """Valid LZ4 block encoding raw bytes as a single literal sequence (zero deps)."""
    n = len(raw)
    if n == 0:
        return b""
    out = bytearray()
    if n < 15:
        out.append(n << 4)
    else:
        out.append(0xF0)
        rem = n - 15
        while rem >= 255:
            out.append(255)
            rem -= 255
        out.append(rem)
    out.extend(raw)
    return bytes(out)

# ---------------------------------------------------------------------------
# GFPAK reader / writer
# ---------------------------------------------------------------------------
def read_gfpak_raw(path: str):
    """Returns (full_hashes, folders, entries) where each entry is (lvl, ctype, dsz, csz, comp_bytes, decomp_bytes)."""
    data = open(path, "rb").read()
    magic, ver, pad, file_cnt, folder_cnt, info_off, hash_off = struct.unpack_from("<8sIIIIQQ", data, 0)
    assert magic == b"GFLXPACK", f"Bad GFPAK magic: {magic}"
    full_hashes = [struct.unpack_from("<Q", data, hash_off + i * 8)[0] for i in range(file_cnt)]
    folders = []
    for fi in range(folder_cnt):
        pos = struct.unpack_from("<Q", data, 0x28 + fi * 8)[0]
        fhash, fcnt, pad2 = struct.unpack_from("<QII", data, pos)
        pos += 16
        ents = []
        for _ in range(fcnt):
            ehash, idx, pad3 = struct.unpack_from("<QII", data, pos)
            pos += 16
            ents.append((ehash, idx))
        folders.append((fhash, ents))
    entries = []
    for i in range(file_cnt):
        lvl, ctype, dsz, csz, pad4, off = struct.unpack_from("<HHIIIQ", data, info_off + i * 24)
        comp = data[off:off + csz]
        decomp = lz4_decompress(comp, dsz) if ctype == 2 else comp
        entries.append((lvl, ctype, dsz, csz, comp, decomp))
    return full_hashes, folders, entries

def write_gfpak(out_path: str, folder_specs):
    """
    folder_specs: list of (folder_hash, list of (full_hash, entry_hash, ctype, dsz, comp_bytes))
    Packs into valid GFLXPACK v0x1000 matching exact stock LGPE header/section layout:
      [0x00..0x28): header (magic, ver, pad, file_cnt, folder_cnt, info_off, hash_off)
      [0x28..0x28+8*folder_cnt): per-folder offset table
      hash_off: file_cnt * u64 full path hashes
      folders:  folder[0], folder[1], ...
      info_off: file_cnt * 24B FileInfo entries
      data:     16-byte aligned compressed payloads
    """
    flat_files = []  # (full_hash, ctype, dsz, comp_bytes)
    folders_out = []  # (folder_hash, [(entry_hash, file_idx), ...])
    for fhash, items in folder_specs:
        f_ents = []
        for full_h, ent_h, ctype, dsz, comp in items:
            idx = len(flat_files)
            flat_files.append((full_h, ctype, dsz, comp))
            f_ents.append((ent_h, idx))
        folders_out.append((fhash, f_ents))

    file_cnt = len(flat_files)
    folder_cnt = len(folders_out)
    hash_off = (0x28 + folder_cnt * 8 + 7) & ~7  # 0x40 for 3 folders (matches stock LGPE!)
    cur = hash_off + file_cnt * 8
    folder_offs = []
    for _, ents in folders_out:
        folder_offs.append(cur)
        cur += 16 + len(ents) * 16
    info_off = cur
    data_start = (info_off + file_cnt * 24 + 0xF) & ~0xF

    # compute data offsets (16-byte aligned)
    cur = data_start
    offsets = []
    for _, _, _, comp in flat_files:
        cur = (cur + 0xF) & ~0xF
        offsets.append(cur)
        cur += len(comp)

    buf = bytearray(cur)
    struct.pack_into("<8sIIIIQQ", buf, 0, b"GFLXPACK", 0x1000, 0, file_cnt, folder_cnt, info_off, hash_off)
    for fi, foff in enumerate(folder_offs):
        struct.pack_into("<Q", buf, 0x28 + fi * 8, foff)

    for i, (full_h, ctype, dsz, comp) in enumerate(flat_files):
        struct.pack_into("<Q", buf, hash_off + i * 8, full_h)
        struct.pack_into("<HHIIIQ", buf, info_off + i * 24, 9, ctype, dsz, len(comp), 0xCC, offsets[i])
        buf[offsets[i]:offsets[i] + len(comp)] = comp

    for fi, (fhash, ents) in enumerate(folders_out):
        pos = folder_offs[fi]
        struct.pack_into("<QII", buf, pos, fhash, len(ents), 0xCC)
        pos += 16
        for ent_h, idx in ents:
            struct.pack_into("<QII", buf, pos, ent_h, idx, 0xCC)
            pos += 16

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(buf)
    print(f"[OK] Wrote GFPAK {out_path} ({len(buf):,} bytes, {file_cnt} files, folders={[hex(x) for x in folder_offs]})")

# ---------------------------------------------------------------------------
# FlatBuffer reader & minimal writer for poke_resource_table.gfbpmcatalog
# ---------------------------------------------------------------------------
def fb_root(buf): return struct.unpack_from("<I", buf, 0)[0]
def fb_vtable(buf, t):
    vt = t - struct.unpack_from("<i", buf, t)[0]
    vsize, tsize = struct.unpack_from("<HH", buf, vt)
    return [struct.unpack_from("<H", buf, vt + 4 + i * 2)[0] for i in range((vsize - 4) // 2)], tsize
def fb_str(buf, t, fo):
    if not fo: return ""
    p = t + fo + struct.unpack_from("<I", buf, t + fo)[0]
    ln = struct.unpack_from("<I", buf, p)[0]
    return buf[p + 4:p + 4 + ln].decode("utf-8")
def fb_vec(buf, t, fo):
    if not fo: return 0, 0
    p = t + fo + struct.unpack_from("<I", buf, t + fo)[0]
    return p + 4, struct.unpack_from("<I", buf, p)[0]
def fb_tbl(buf, vs, i):
    el = vs + i * 4
    return el + struct.unpack_from("<I", buf, el)[0]

class FBBuilder:
    """Simple bottom-up FlatBuffer builder (matches standard flatc layout)."""
    def __init__(self):
        self.buf = bytearray()
        self.vtables = {}  # bytes -> head_pos
        self.strings = {}  # str -> head_pos

    def head(self):
        return len(self.buf)

    def _pad(self, align):
        rem = len(self.buf) % align
        if rem:
            self.buf.extend(b"\x00" * (align - rem))

    def _prep(self, size, extra_bytes=0):
        # We build forward? Wait: FlatBuffers builds BACKWARD (right-to-left) so offsets are positive!
        # Let's build backward cleanly by prepending or reversing chunk positions.
        raise NotImplementedError

class FlatBufWriter:
    """Clean right-to-left FlatBuffer writer using a growing reversed buffer."""
    def __init__(self):
        self.chunks = []  # we'll write into a large bytearray from right to left
        self.cap = 2 * 1024 * 1024
        self.buf = bytearray(self.cap)
        self.pos = self.cap
        self.vtables = {}  # vtable_bytes -> offset_from_end
        self.strings = {}  # str -> offset_from_end

    def _ensure(self, n):
        if self.pos < n + 64:
            grow = max(self.cap, n + 1024 * 1024)
            self.buf = bytearray(grow) + self.buf
            self.pos += grow
            self.cap += grow

    def offset(self):
        return self.cap - self.pos

    def align(self, a, extra=0):
        # Ensure (self.cap - self.pos + extra) % a == 0? No, align final position relative to start.
        # In FlatBuffers, alignment is measured from the end of the buffer (which equals final size mod a == 0 if finished aligned).
        cur = self.offset() + extra
        pad = (-cur) % a
        if pad:
            self._ensure(pad)
            self.pos -= pad
            self.buf[self.pos:self.pos + pad] = b"\x00" * pad

    def push_bytes(self, b: bytes):
        n = len(b)
        self._ensure(n)
        self.pos -= n
        self.buf[self.pos:self.pos + n] = b

    def push_u8(self, v):
        self._ensure(1); self.pos -= 1; self.buf[self.pos] = v & 0xFF
    def push_u16(self, v):
        self.align(2); self._ensure(2); self.pos -= 2; struct.pack_into("<H", self.buf, self.pos, v)
    def push_u32(self, v):
        self.align(4); self._ensure(4); self.pos -= 4; struct.pack_into("<I", self.buf, self.pos, v)
    def push_u64(self, v):
        self.align(8); self._ensure(8); self.pos -= 8; struct.pack_into("<Q", self.buf, self.pos, v)
    def push_i32(self, v):
        self.align(4); self._ensure(4); self.pos -= 4; struct.pack_into("<i", self.buf, self.pos, v)
    def push_uoffset(self, target_off):
        self.align(4)
        rel = self.offset() + 4 - target_off
        self.push_u32(rel)

    def create_string(self, s: str) -> int:
        if s in self.strings:
            return self.strings[s]
        b = s.encode("utf-8")
        self.align(4, len(b) + 1)
        self.push_u8(0)
        self.push_bytes(b)
        self.push_u32(len(b))
        off = self.offset()
        self.strings[s] = off
        return off

    def create_offset_vector(self, offsets) -> int:
        self.align(4, len(offsets) * 4 + 4)
        for o in reversed(offsets):
            self.push_uoffset(o)
        self.push_u32(len(offsets))
        return self.offset()

    def create_u32_vector(self, vals) -> int:
        self.align(4, len(vals) * 4 + 4)
        for v in reversed(vals):
            self.push_u32(v)
        self.push_u32(len(vals))
        return self.offset()

    def write_table(self, num_fields, field_specs):
        """
        field_specs: list of (field_idx, kind, value)
        kind in ('u8', 'u16', 'u32', 'uoffset')
        Fields are written in order; default values (0) are omitted unless explicitly passed.
        """
        # Align table start
        max_align = max((8 if k == 'u64' else 4 if k in ('uoffset', 'u32') else 2 if k == 'u16' else 1 for _, k, _ in field_specs), default=4)
        self.align(max_align)
        tbl_end = self.offset()
        f_offsets = [0] * num_fields
        # Write fields in order of size (push smallest first -> higher addr, largest last -> closer to table start)
        order = {'u64': 8, 'uoffset': 4, 'u32': 4, 'u16': 2, 'u8': 1}
        sorted_specs = sorted(field_specs, key=lambda x: order[x[1]])
        for fidx, kind, val in sorted_specs:
            if kind == 'u8':
                self.push_u8(val)
            elif kind == 'u16':
                self.push_u16(val)
            elif kind == 'u32':
                self.push_u32(val)
            elif kind == 'u64':
                self.push_u64(val)
            elif kind == 'uoffset':
                self.push_uoffset(val)
            f_offsets[fidx] = self.offset()
        self.align(4)
        # Reserve soffset to vtable
        self.push_i32(0)
        tbl_pos = self.offset()
        tbl_size = tbl_pos - tbl_end

        # Convert field positions to relative offsets from tbl_pos
        vt_entries = [0] * num_fields
        for i in range(num_fields):
            if f_offsets[i]:
                vt_entries[i] = tbl_pos - f_offsets[i]
        # Trim trailing zero vtable entries? Keep full num_fields for compatibility with stock LGPE
        vsize = 4 + num_fields * 2
        vt_bytes = struct.pack("<HH", vsize, tbl_size) + struct.pack(f"<{num_fields}H", *vt_entries)
        if vt_bytes in self.vtables:
            vt_off = self.vtables[vt_bytes]
        else:
            self.align(2)
            self.push_bytes(vt_bytes)
            vt_off = self.offset()
            self.vtables[vt_bytes] = vt_off

        # Patch soffset at tbl_pos: soffset = vt_off - tbl_pos (positive because vt is before table in file!)
        # Wait: in FlatBuffers, table_ptr - soffset = vtable_ptr.
        # In file coordinates: file_pos = total - offset.
        # So file_pos(tbl) - file_pos(vt) = (total - tbl_pos) - (total - vt_off) = vt_off - tbl_pos!
        soff = vt_off - tbl_pos
        struct.pack_into("<i", self.buf, self.cap - tbl_pos, soff)
        return tbl_pos

    def finish(self, root_off: int) -> bytes:
        self.align(8, 4)
        self.push_uoffset(root_off)
        return bytes(self.buf[self.pos:])

# ---------------------------------------------------------------------------
# Step 1a: Convert Shield .gfbanm Framed8 (type=4, u8 frames) -> LGPE Framed16 (type=3, u16 frames)
# ---------------------------------------------------------------------------
def convert_gfbanm_framed8_to_framed16(raw: bytes) -> tuple[bytes, int]:
    """
    LGPE only supports track union types 1 (Fixed), 2 (Dynamic), 3 (Framed16).
    Sword/Shield added type 4 (Framed8, u8 keyframe indices).
    Converts every type=4 track in Skeleton/Material/Visibility in-place by:
      - Changing the union type byte 4 -> 3
      - Appending a 4-byte aligned u16[] frame index vector at the end of the FlatBuffer
      - Updating the track table's field 0 forward u32 offset to point to the new u16[] vector
    Returns (converted_bytes, num_converted_tracks).
    """
    ba = bytearray(raw)
    r = fb_root(ba)
    rf, _ = fb_vtable(ba, r)

    converted = 0

    def fix_track_holder(holder_tbl, type_fi, data_fi):
        nonlocal converted
        hf, _ = fb_vtable(ba, holder_tbl)
        if len(hf) <= data_fi or not hf[type_fi] or not hf[data_fi]:
            return
        tbyte_pos = holder_tbl + hf[type_fi]
        if ba[tbyte_pos] != 4:
            return
        tr_field_pos = holder_tbl + hf[data_fi]
        tr = tr_field_pos + struct.unpack_from("<I", ba, tr_field_pos)[0]
        trf, _ = fb_vtable(ba, tr)
        assert len(trf) >= 2 and trf[0] and trf[1], f"Unexpected Framed8 vtable: {trf}"
        f0_field_pos = tr + trf[0]
        vec_u8_pos = f0_field_pos + struct.unpack_from("<I", ba, f0_field_pos)[0]
        cnt = struct.unpack_from("<I", ba, vec_u8_pos)[0]
        frames_u8 = list(ba[vec_u8_pos + 4 : vec_u8_pos + 4 + cnt])

        # Align end of buffer to 4 bytes and append u16[] vector
        pad = (-len(ba)) & 3
        if pad:
            ba.extend(b"\x00" * pad)
        new_vec_pos = len(ba)
        ba.extend(struct.pack("<I", cnt))
        if cnt:
            ba.extend(struct.pack(f"<{cnt}H", *frames_u8))

        # Patch union type 4 -> 3 and f0 forward u32 offset
        ba[tbyte_pos] = 3
        assert new_vec_pos > f0_field_pos
        struct.pack_into("<I", ba, f0_field_pos, new_vec_pos - f0_field_pos)
        converted += 1

    # 1) Skeleton (root field 1)
    if len(rf) > 1 and rf[1]:
        skel = r + rf[1] + struct.unpack_from("<I", ba, r + rf[1])[0]
        sf, _ = fb_vtable(ba, skel)
        if sf and sf[0]:
            tvs, tvn = fb_vec(ba, skel, sf[0])
            for i in range(tvn):
                bt = fb_tbl(ba, tvs, i)
                fix_track_holder(bt, 1, 2)  # scale
                fix_track_holder(bt, 3, 4)  # rot
                fix_track_holder(bt, 5, 6)  # trans

    # 2) Material (root field 2)
    if len(rf) > 2 and rf[2]:
        mat = r + rf[2] + struct.unpack_from("<I", ba, r + rf[2])[0]
        mf, _ = fb_vtable(ba, mat)
        if mf and mf[0]:
            mvs, mvn = fb_vec(ba, mat, mf[0])
            for mi in range(mvn):
                mt = fb_tbl(ba, mvs, mi)
                mtf, _ = fb_vtable(ba, mt)
                for subfi in (1, 2, 3):  # flags, values, vectors
                    if len(mtf) > subfi and mtf[subfi]:
                        svs, svn = fb_vec(ba, mt, mtf[subfi])
                        for si in range(svn):
                            st = fb_tbl(ba, svs, si)
                            fix_track_holder(st, 1, 2)

    # 3) Visibility (root field 3)
    if len(rf) > 3 and rf[3]:
        vis = r + rf[3] + struct.unpack_from("<I", ba, r + rf[3])[0]
        vf, _ = fb_vtable(ba, vis)
        if vf and vf[0]:
            vvs, vvn = fb_vec(ba, vis, vf[0])
            for vi in range(vvn):
                vt = fb_tbl(ba, vvs, vi)
                fix_track_holder(vt, 1, 2)

    out = bytes(ba)
    # Round-trip verify: zero type=4 tracks remain!
    if converted:
        vr = fb_root(out); vrf, _ = fb_vtable(out, vr)
        if len(vrf) > 1 and vrf[1]:
            sk = vr + vrf[1] + struct.unpack_from("<I", out, vr + vrf[1])[0]
            vsf, _ = fb_vtable(out, sk)
            tvs, tvn = fb_vec(out, sk, vsf[0])
            for i in range(tvn):
                bt = fb_tbl(out, tvs, i); bf, _ = fb_vtable(out, bt)
                for tf_i in (1, 3, 5):
                    assert not (len(bf) > tf_i and bf[tf_i] and out[bt + bf[tf_i]] == 4)
    return out, converted

# ---------------------------------------------------------------------------
# Step 1: Convert Shield pm0448_00.gfpak -> LGPE-compatible pm0448_00.gfpak
# ---------------------------------------------------------------------------
def build_lucario_gfpak():
    sh_path = os.path.join(SHIELD, "bin", "archive", "pokemon", "pm0448_00.gfpak")
    lg_tpl_path = os.path.join(LGPE, "bin", "archive", "pokemon", "pm0106_00.gfpak")

    sh_fh, sh_folders, sh_entries = read_gfpak_raw(sh_path)
    lg_fh, lg_folders, lg_entries = read_gfpak_raw(lg_tpl_path)

    prefix = "pm0448_00"
    tpl_prefix = "pm0106_00"

    # Build folder[0] (anm), folder[1] (mdl), folder[2] (root)
    anm_dir = f"bin/pokemon/{prefix}/anm/"
    mdl_dir = f"bin/pokemon/{prefix}/mdl/"
    root_dir = f"bin/pokemon/{prefix}/"

    # 1) Gather Shield folder[0] animations (drop Shield's _field/_battle/_camp.gfbanmcfg, keep all .gfbanm)
    # Convert all Shield Framed8 (type=4) tracks -> LGPE Framed16 (type=3)!
    anm_items = []
    existing_anm_hashes = set()
    sh_anm_by_hash = {}
    total_f8_conv = 0
    for eh, idx in sh_folders[0][1]:
        lvl, ctype, dsz, csz, comp, decomp = sh_entries[idx]
        # Skip Shield's gfbanmcfg files (we'll inject LGPE's 4 gfbanmcfg files)
        if eh in (
            fnv1a_64(f"{prefix}_field.gfbanmcfg"),
            fnv1a_64(f"{prefix}_battle.gfbanmcfg"),
            fnv1a_64(f"{prefix}_camp.gfbanmcfg"),
        ):
            continue
        conv_raw, n_conv = convert_gfbanm_framed8_to_framed16(decomp)
        if n_conv > 0:
            total_f8_conv += n_conv
            ctype = 2
            dsz = len(conv_raw)
            comp = lz4_compress_literal(conv_raw)
            decomp = conv_raw
        anm_items.append((sh_fh[idx], eh, ctype, dsz, comp))
        existing_anm_hashes.add(eh)
        sh_anm_by_hash[eh] = (ctype, dsz, comp, decomp)
    print(f"  [anm] Converted {total_f8_conv} Framed8 (type=4) tracks -> LGPE Framed16 (type=3) across {len(anm_items)} clips!")

    # Alias any clips required by LGPE pm0106_00 template that Shield pm0448_00 lacks
    fallback_anm = sh_anm_by_hash[fnv1a_64(f"{prefix}_ba10_waitA01.gfbanm")]
    for missing_clip in ["ba01_jump01.gfbanm", "fi01_wait01.gfbanm", "kw01_wait01.gfbanm"]:
        fname = f"{prefix}_{missing_clip}"
        eh = fnv1a_64(fname)
        if eh not in existing_anm_hashes:
            full_h = fnv1a_64(anm_dir + fname)
            ctype, dsz, comp, _ = fallback_anm
            anm_items.append((full_h, eh, ctype, dsz, comp))
            existing_anm_hashes.add(eh)
            print(f"  [anm] Aliased missing clip {fname} -> ba10_waitA01")

    # Add LGPE's 4 gfbanmcfg files adapted from pm0106_00 (exact 9-char prefix replacement!)
    lg_anm_map = {eh: lg_entries[idx][5] for eh, idx in lg_folders[0][1]}
    for sfx in ["field01", "battle01", "capture01", "app01"]:
        tpl_name = f"{tpl_prefix}_{sfx}.gfbanmcfg"
        new_name = f"{prefix}_{sfx}.gfbanmcfg"
        raw_cfg = lg_anm_map[fnv1a_64(tpl_name)]
        assert len(tpl_prefix) == len(prefix)
        patched_cfg = raw_cfg.replace(tpl_prefix.encode("ascii"), prefix.encode("ascii"))
        # Verify every .gfbanm referenced in patched_cfg exists in existing_anm_hashes!
        for m in re.finditer(rb"pm0448_00_[A-Za-z0-9_]+\.gfbanm", patched_cfg):
            ref = m.group(0).decode("ascii")
            assert fnv1a_64(ref) in existing_anm_hashes, f"Missing referenced animation: {ref}"
        comp_cfg = lz4_compress_literal(patched_cfg)
        anm_items.append((fnv1a_64(anm_dir + new_name), fnv1a_64(new_name), 2, len(patched_cfg), comp_cfg))
        print(f"  [anmcfg] Added {new_name} ({len(patched_cfg)}B)")

    # 2) Gather Shield folder[1] (mdl: gfbmdl, bntx, bnsh)
    # Patch gfbmdl version 0x18100920 -> 0x18020511 in-place!
    mdl_items = []
    mdl_hashes = {fnv1a_64(f"{prefix}.gfbmdl"), fnv1a_64(f"{prefix}_rare.gfbmdl")}
    for eh, idx in sh_folders[1][1]:
        lvl, ctype, dsz, csz, comp, decomp = sh_entries[idx]
        if eh in mdl_hashes:
            ba = bytearray(decomp)
            rt = fb_root(ba)
            vt, _ = fb_vtable(ba, rt)
            old_ver = struct.unpack_from("<I", ba, rt + vt[0])[0]
            struct.pack_into("<I", ba, rt + vt[0], 0x18020511)
            new_raw = bytes(ba)
            new_comp = lz4_compress_literal(new_raw)
            mdl_items.append((sh_fh[idx], eh, 2, len(new_raw), new_comp))
            print(f"  [mdl] Patched gfbmdl hash={eh:016x} ver {old_ver:#x} -> 0x18020511 ({len(new_raw)}B)")
        elif decomp[:4] == b"BNSH":
            ba = bytearray(decomp)
            if ba[8] != 5:
                ba[8] = 5  # Match LGPE nn::gfx BNSH micro version 2.1.5
            new_raw = bytes(ba)
            new_comp = lz4_compress_literal(new_raw)
            mdl_items.append((sh_fh[idx], eh, 2, len(new_raw), new_comp))
        else:
            mdl_items.append((sh_fh[idx], eh, ctype, dsz, comp))

    # 3) Gather Shield folder[2] (gfbpokecfg) and calibrate to LGPE conventions:
    #    - LGPE Summary camera uses f18 + f19 == -120 (Shield uses f18 + f19 == 0 -> +120 cm too high!)
    #    - Shield Lucario's long tail pushes minZ=-83.35, maxZ=+19.47 so capture ring clips its head;
    #      calibrate Z bounds & radii to match LGPE humanoid Hitmonchan (yMax=120.6) / Hitmonlee (yMax=146.1).
    root_items = []
    cfg_hash = fnv1a_64(f"{prefix}.gfbpokecfg")
    for eh, idx in sh_folders[2][1]:
        lvl, ctype, dsz, csz, comp, decomp = sh_entries[idx]
        if eh == cfg_hash:
            ba = bytearray(decomp)
            rt = fb_root(ba)
            vt, _ = fb_vtable(ba, rt)
            patches = {
                9:  116.0,   # target/capture height (was 124.0)
                13: -35.0,   # bbox minZ (was -83.35 tail -> shifted capture ring into head!)
                16:  52.0,   # bbox maxZ (was +19.47 -> match Hitmonchan +56.56)
                17: 275.0,   # camera dist (was 380.0)
                18: -165.0,  # summary/camera offset A (was -192.0)
                19:  45.0,   # summary/camera offset B (was +192.0; LGPE needs f18+f19 == -120!)
                20: 215.0,   # camera framing (was 194.0)
            }
            for fi, fval in patches.items():
                assert len(vt) > fi and vt[fi], f"gfbpokecfg missing field {fi}"
                struct.pack_into("<f", ba, rt + vt[fi], fval)
            new_raw = bytes(ba)
            new_comp = lz4_compress_literal(new_raw)
            root_items.append((sh_fh[idx], eh, 2, len(new_raw), new_comp))
            print(f"  [cfg] Calibrated {prefix}.gfbpokecfg for LGPE Summary & Capture Ring ({len(new_raw)}B)")
        else:
            root_items.append((sh_fh[idx], eh, ctype, dsz, comp))

    out_gfpak = os.path.join(OUT_ROMFS, "bin", "archive", "pokemon", f"{prefix}.gfpak")
    write_gfpak(out_gfpak, [
        (fnv1a_64(anm_dir), anm_items),
        (fnv1a_64(mdl_dir), mdl_items),
        (fnv1a_64(root_dir), root_items),
    ])

    # Verify round-trip read!
    vfh, vfold, vent = read_gfpak_raw(out_gfpak)
    assert len(vent) == len(anm_items) + len(mdl_items) + len(root_items)
    print(f"  [VERIFY] Round-trip GFPAK read passed: {len(vent)} files decompressed cleanly!")

def build_mega_lucario_gfpak():
    """Convert UltraSun slot 641 (Mega Lucario) -> LGPE pm0448_51.gfpak.
    Uses stock LGPE pm0150_51.gfpak (Mega Mewtwo X) for the 4 gfbanmcfg state machines so
    ba02_megaappeal01 plays Mega Lucario's official 90-frame Mega Evolution animation on reveal!"""
    import usum_to_lgpe as u
    donor_path = os.path.join(OUT_ROMFS, "bin", "archive", "pokemon", "pm0448_00.gfpak")
    mega_anmcfg_donor = os.path.join(LGPE, "bin", "archive", "pokemon", "pm0150_51.gfpak")
    out_gfpak = os.path.join(OUT_ROMFS, "bin", "archive", "pokemon", "pm0448_51.gfpak")
    donor = u._extract_donor_assets(donor_path, anmcfg_donor_gfpak=mega_anmcfg_donor, anmcfg_donor_pm_id="pm0150_51")
    garc = u.USUMModelsGARC()
    try:
        info = u.convert_usum_slot_to_gfpak(garc, 641, "pm0448_51", out_gfpak, donor)
    finally:
        garc.close()
    print(f"[OK] Built Mega Lucario GFPAK: {info}")

def build_mega_evolution():
    """Patch bin/pokelib/mega_evolution/mega_448.bin -> method=3 (no held item, matching Kanto Megas)."""
    out_path = os.path.join(OUT_ROMFS, "bin", "pokelib", "mega_evolution", "mega_448.bin")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    # 2 entries of 4 x u16: (target_form=1, method=3, arg=0, pad=0), (0, 0, 0, 0)
    data = struct.pack("<8H", 1, 3, 0, 0, 0, 0, 0, 0)
    with open(out_path, "wb") as f:
        f.write(data)
    print(f"[OK] Wrote {out_path} (16 bytes: form=1, method=3)")

# ---------------------------------------------------------------------------
# Step 2: Rebuild poke_resource_table.gfbpmcatalog with Lucario (#448)
# ---------------------------------------------------------------------------
def build_catalog():
    src_path = os.path.join(LGPE, "bin", "pokemon", "table", "poke_resource_table.gfbpmcatalog")
    cat = open(src_path, "rb").read()
    r = fb_root(cat)
    rf, _ = fb_vtable(cat, r)
    vs, vn = fb_vec(cat, r, rf[0])

    entries = []
    for i in range(vn):
        e = fb_tbl(cat, vs, i)
        ef, _ = fb_vtable(cat, e)
        sp = struct.unpack_from("<H", cat, e + ef[0])[0] if len(ef) > 0 and ef[0] else 0
        fm = struct.unpack_from("<H", cat, e + ef[1])[0] if len(ef) > 1 and ef[1] else 0
        fe = cat[e + ef[2]] if len(ef) > 2 and ef[2] else 0
        ra = cat[e + ef[3]] if len(ef) > 3 and ef[3] else 0
        mp = fb_str(cat, e, ef[4]) if len(ef) > 4 else ""
        cp = fb_str(cat, e, ef[5]) if len(ef) > 5 else ""
        pp = fb_str(cat, e, ef[6]) if len(ef) > 6 else ""
        anims = []
        if len(ef) > 7 and ef[7]:
            avs, avn = fb_vec(cat, e, ef[7])
            for ai in range(avn):
                ae = fb_tbl(cat, avs, ai)
                aef, _ = fb_vtable(cat, ae)
                an = fb_str(cat, ae, aef[0]) if len(aef) > 0 else ""
                ap = fb_str(cat, ae, aef[1]) if len(aef) > 1 else ""
                anims.append((an, ap))
        entries.append((sp, fm, fe, ra, mp, cp, pp, anims))

    # Add Lucario (#448, form=0) and Mega Lucario (#448, form=1), male+female, normal+rare
    new_entries = []
    for fm, prefix in [(0, "pm0448_00"), (1, "pm0448_51")]:
        anims = [
            ("field",   f"bin/pokemon/{prefix}/anm/{prefix}_field01.gfbanmcfg"),
            ("battle",  f"bin/pokemon/{prefix}/anm/{prefix}_battle01.gfbanmcfg"),
            ("capture", f"bin/pokemon/{prefix}/anm/{prefix}_capture01.gfbanmcfg"),
            ("app",     f"bin/pokemon/{prefix}/anm/{prefix}_app01.gfbanmcfg"),
        ]
        new_entries.extend([
            (448, fm, 0, 0, f"bin/pokemon/{prefix}/mdl/{prefix}.gfbmdl",      f"bin/pokemon/{prefix}/{prefix}.gfbpokecfg", f"bin/archive/pokemon/{prefix}.gfpak", anims),
            (448, fm, 0, 1, f"bin/pokemon/{prefix}/mdl/{prefix}_rare.gfbmdl", f"bin/pokemon/{prefix}/{prefix}.gfbpokecfg", f"bin/archive/pokemon/{prefix}.gfpak", anims),
            (448, fm, 1, 0, f"bin/pokemon/{prefix}/mdl/{prefix}.gfbmdl",      f"bin/pokemon/{prefix}/{prefix}.gfbpokecfg", f"bin/archive/pokemon/{prefix}.gfpak", anims),
            (448, fm, 1, 1, f"bin/pokemon/{prefix}/mdl/{prefix}_rare.gfbmdl", f"bin/pokemon/{prefix}/{prefix}.gfbpokecfg", f"bin/archive/pokemon/{prefix}.gfpak", anims),
        ])
    entries.extend(new_entries)
    # Sort by (sp, fm, fe, ra) matching stock LGPE ordering!
    entries.sort(key=lambda x: (x[0], x[1], x[2], x[3]))

    # Serialize FlatBuffer
    w = FlatBufWriter()
    ent_offsets = []
    for sp, fm, fe, ra, mp, cp, pp, anims in entries:
        anim_offs = []
        for an, ap in anims:
            an_o = w.create_string(an)
            ap_o = w.create_string(ap)
            anim_offs.append(w.write_table(2, [(0, 'uoffset', an_o), (1, 'uoffset', ap_o)]))
        anims_vec = w.create_offset_vector(anim_offs)
        mp_o = w.create_string(mp)
        cp_o = w.create_string(cp)
        pp_o = w.create_string(pp)
        specs = [
            (4, 'uoffset', mp_o),
            (5, 'uoffset', cp_o),
            (6, 'uoffset', pp_o),
            (7, 'uoffset', anims_vec),
        ]
        if sp != 0: specs.append((0, 'u16', sp))
        if fm != 0: specs.append((1, 'u16', fm))
        if fe != 0: specs.append((2, 'u8', fe))
        if ra != 0: specs.append((3, 'u8', ra))
        ent_offsets.append(w.write_table(8, specs))

    vec_off = w.create_offset_vector(ent_offsets)
    root_off = w.write_table(1, [(0, 'uoffset', vec_off)])
    out_bytes = w.finish(root_off)

    out_path = os.path.join(OUT_ROMFS, "bin", "pokemon", "table", "poke_resource_table.gfbpmcatalog")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(out_bytes)
    print(f"[OK] Wrote catalog {out_path} ({len(out_bytes):,} bytes, {len(entries)} entries)")

    # Round-trip verify!
    r2 = fb_root(out_bytes)
    rf2, _ = fb_vtable(out_bytes, r2)
    vs2, vn2 = fb_vec(out_bytes, r2, rf2[0])
    assert vn2 == len(entries)
    found_448 = 0
    for i in range(vn2):
        e = fb_tbl(out_bytes, vs2, i)
        ef, _ = fb_vtable(out_bytes, e)
        sp = struct.unpack_from("<H", out_bytes, e + ef[0])[0] if ef[0] else 0
        fm = struct.unpack_from("<H", out_bytes, e + ef[1])[0] if ef[1] else 0
        fe = out_bytes[e + ef[2]] if ef[2] else 0
        ra = out_bytes[e + ef[3]] if ef[3] else 0
        mp = fb_str(out_bytes, e, ef[4])
        cp = fb_str(out_bytes, e, ef[5])
        pp = fb_str(out_bytes, e, ef[6])
        if sp == 448:
            found_448 += 1
            print(f"  [VERIFY] catalog[{i}]: sp={sp} fm={fm} fem={fe} rare={ra} mdl={mp} pak={pp}")
    assert found_448 == 8

# ---------------------------------------------------------------------------
# Step 2b: Rebuild poke_appearance_list.bin with Lucario (#448)
# ---------------------------------------------------------------------------
def build_appearance_list():
    src_path = os.path.join(LGPE, "bin", "pokemon", "table", "poke_appearance_list.bin")
    d = open(src_path, "rb").read()
    r = fb_root(d)
    rf, _ = fb_vtable(d, r)
    vs, vn = fb_vec(d, r, rf[0])

    rows = []
    for i in range(vn):
        e = fb_tbl(d, vs, i)
        ef, _ = fb_vtable(d, e)
        sp = struct.unpack_from("<I", d, e + ef[0])[0] if len(ef) > 0 and ef[0] else 0
        fm = struct.unpack_from("<I", d, e + ef[1])[0] if len(ef) > 1 and ef[1] else 0
        mask = struct.unpack_from("<I", d, e + ef[2])[0] if len(ef) > 2 and ef[2] else 0
        unk = struct.unpack_from("<I", d, e + ef[3])[0] if len(ef) > 3 and ef[3] else 0
        rows.append((sp, fm, mask, unk))

    rows.append((448, 0, 15, 0))
    rows.append((448, 1, 15, 0))
    rows.sort(key=lambda x: (x[0], x[1]))

    w = FlatBufWriter()
    offs = []
    for sp, fm, mask, unk in rows:
        specs = []
        if sp != 0: specs.append((0, 'u32', sp))
        if fm != 0: specs.append((1, 'u32', fm))
        if mask != 0: specs.append((2, 'u32', mask))
        if unk != 0: specs.append((3, 'u32', unk))
        offs.append(w.write_table(4, specs))
    vec_off = w.create_offset_vector(offs)
    root_off = w.write_table(1, [(0, 'uoffset', vec_off)])
    out_bytes = w.finish(root_off)

    # Round-trip verify u32 fields!
    r2 = fb_root(out_bytes); rf2, _ = fb_vtable(out_bytes, r2)
    vs2, vn2 = fb_vec(out_bytes, r2, rf2[0])
    assert vn2 == len(rows)
    found_448 = False
    for i in range(vn2):
        e = fb_tbl(out_bytes, vs2, i); ef, _ = fb_vtable(out_bytes, e)
        sp = struct.unpack_from("<I", out_bytes, e + ef[0])[0] if ef[0] else 0
        fm = struct.unpack_from("<I", out_bytes, e + ef[1])[0] if ef[1] else 0
        mk = struct.unpack_from("<I", out_bytes, e + ef[2])[0] if ef[2] else 0
        uk = struct.unpack_from("<I", out_bytes, e + ef[3])[0] if ef[3] else 0
        assert (sp, fm, mk, uk) == rows[i], f"Mismatch at {i}: {(sp,fm,mk,uk)} != {rows[i]}"
        if sp == 448: found_448 = True
    assert found_448

    out_path = os.path.join(OUT_ROMFS, "bin", "pokemon", "table", "poke_appearance_list.bin")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(out_bytes)
    print(f"[OK] Wrote appearance list {out_path} ({len(out_bytes):,} bytes, {len(rows)} entries, u32 verified)")

# ---------------------------------------------------------------------------
# Step 2c: Rebuild poke_name_list.bin with Lucario (#448) & Mega Lucario (#448_1)
# ---------------------------------------------------------------------------
LUCARIO_SP_HASH = 0xCBDA6B4776803B16  # From LGPE monsname_hash_param.bin [447]
FORM_NORMAL_HASH = 0x7FEB4ADDBAEAA912
FORM_MEGA_HASH   = 0x7433B091CE1937B3
FNV_EMPTY        = 0xCBF29CE484222645

def build_poke_name_list():
    src_path = os.path.join(LGPE, "bin", "pokemon", "table", "poke_name_list.bin")
    d = open(src_path, "rb").read()
    r = fb_root(d)
    rf, _ = fb_vtable(d, r)
    vs, vn = fb_vec(d, r, rf[0])

    rows = []
    for i in range(vn):
        e = fb_tbl(d, vs, i)
        ef, _ = fb_vtable(d, e)
        h0 = struct.unpack_from("<Q", d, e + ef[0])[0] if len(ef) > 0 and ef[0] else 0
        h1 = struct.unpack_from("<Q", d, e + ef[1])[0] if len(ef) > 1 and ef[1] else 0
        sp = struct.unpack_from("<I", d, e + ef[2])[0] if len(ef) > 2 and ef[2] else 0
        fm = struct.unpack_from("<I", d, e + ef[3])[0] if len(ef) > 3 and ef[3] else 0
        rows.append((h0, h1, sp, fm))

    # Add Lucario (#448 form 0) and Mega Lucario (#448 form 1) matching Venusaur (#3) pattern
    rows.append((LUCARIO_SP_HASH, FORM_NORMAL_HASH, 448, 0))
    rows.append((LUCARIO_SP_HASH, FORM_MEGA_HASH,   448, 1))
    rows.sort(key=lambda x: (x[2], x[3]))

    w = FlatBufWriter()
    offs = []
    for h0, h1, sp, fm in rows:
        specs = [(0, 'u64', h0), (1, 'u64', h1)]
        if sp != 0: specs.append((2, 'u32', sp))
        if fm != 0: specs.append((3, 'u32', fm))
        offs.append(w.write_table(4, specs))
    vec_off = w.create_offset_vector(offs)
    root_off = w.write_table(1, [(0, 'uoffset', vec_off)])
    out_bytes = w.finish(root_off)

    # Round-trip verify every row!
    r2 = fb_root(out_bytes); rf2, _ = fb_vtable(out_bytes, r2)
    vs2, vn2 = fb_vec(out_bytes, r2, rf2[0])
    assert vn2 == len(rows)
    found_448 = []
    for i in range(vn2):
        e = fb_tbl(out_bytes, vs2, i); ef, _ = fb_vtable(out_bytes, e)
        h0 = struct.unpack_from("<Q", out_bytes, e + ef[0])[0] if ef[0] else 0
        h1 = struct.unpack_from("<Q", out_bytes, e + ef[1])[0] if ef[1] else 0
        sp = struct.unpack_from("<I", out_bytes, e + ef[2])[0] if ef[2] else 0
        fm = struct.unpack_from("<I", out_bytes, e + ef[3])[0] if ef[3] else 0
        assert (h0, h1, sp, fm) == rows[i], f"Mismatch at {i}"
        if sp == 448:
            found_448.append((hex(h0), hex(h1), sp, fm))
    assert len(found_448) == 2

    out_path = os.path.join(OUT_ROMFS, "bin", "pokemon", "table", "poke_name_list.bin")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(out_bytes)
    print(f"[OK] Wrote poke_name_list.bin ({len(out_bytes):,} bytes, {len(rows)} entries, Lucario={found_448})")

# ---------------------------------------------------------------------------
# Step 2d: Patch bin/archive/field/placement.gfpak -> template_data.bin
# Adds Lucario (#448) overworld templates to Field 1 (Partner), Field 5 (Wild), Field 6 (GO Park)
# ---------------------------------------------------------------------------
def build_placement_gfpak():
    src_path = os.path.join(LGPE, "bin", "archive", "field", "placement.gfpak")
    raw_pak = bytearray(open(src_path, "rb").read())
    fh, folders, entries = read_gfpak_raw(src_path)
    t_idx = fh.index(fnv1a_64("bin/field/param/placement/template_data.bin"))
    orig_td = entries[t_idx][5]

    r = fb_root(orig_td)
    rf, r_tsz = fb_vtable(orig_td, r)
    num_rf = len(rf)
    orig_targets = []
    for fi in range(num_rf):
        fo = rf[fi]
        orig_targets.append((r + fo + struct.unpack_from("<I", orig_td, r + fo)[0]) if fo else 0)

    # Extract Machop's self-contained template block in Field 1 (idx 66), Field 5 (idx 66), Field 6 (idx 65)
    expand_specs = [
        # (field_idx, machop_idx, rel_tables, sp_hash_rel, fm_hash_rel, name_hash_rel)
        (1, 66, [0x00, 0x48, 0x50, 0x84, 0xA4], 0x6C, 0x74, 0xB4),
        (5, 66, [0x00, 0x14, 0x1C, 0x54, 0x74], 0x3C, 0x44, 0x84),
        (6, 65, [0x00, 0x28, 0x30, 0x68, 0x88], 0x50, 0x58, 0x98),
    ]

    orig_vecs = {}
    clones = {}  # field_idx -> (block_bytes, orig_vt_addrs, sp_rel, fm_rel, nm_rel)
    for fi, midx, rel_tables, sp_rel, fm_rel, nm_rel in expand_specs:
        vs, vn = fb_vec(orig_td, r, rf[fi])
        eps = [fb_tbl(orig_td, vs, i) for i in range(vn)]
        orig_vecs[fi] = eps
        ep = eps[midx]
        prev_ep = eps[midx - 1]
        blk = orig_td[ep:prev_ep]
        # Verify Machop's hash!
        assert struct.unpack_from("<Q", blk, sp_rel)[0] == 0x0CB2286574D0B1B3
        # Record absolute vtable addresses in orig_td for each of the 5 tables
        vts = []
        for rt_rel in rel_tables:
            soff = struct.unpack_from("<i", orig_td, ep + rt_rel)[0]
            vts.append((rt_rel, (ep + rt_rel) - soff))
        clones[fi] = (blk, vts, sp_rel, fm_rel, nm_rel)

    # New FlatBuffer layout:
    #   [0x00..0x04): u32 new_root_pos
    #   [0x04..]:     new_root_vt (4 + num_rf*2 bytes, aligned)
    #   [new_root]:   root table (4 + num_rf*4 bytes)
    #   [vecs]:       new Field 1, Field 5, Field 6 vectors (each 4 + (vn+1)*4 bytes)
    #   [prefix_len]: 16-byte aligned copy of ENTIRE orig_td verbatim! (all internal offsets stay valid!)
    #   [append]:     new cloned Lucario blocks for Field 1, Field 5, Field 6 (16-byte aligned each)
    new_vt_pos = 4
    vt_size = 4 + num_rf * 2
    root_tbl_size = 4 + num_rf * 4
    new_root_pos = (new_vt_pos + vt_size + 3) & ~3
    cur = new_root_pos + root_tbl_size

    new_vec_pos = {}
    for fi, _, _, _, _, _ in expand_specs:
        cur = (cur + 3) & ~3
        new_vec_pos[fi] = cur
        cur += 4 + (len(orig_vecs[fi]) + 1) * 4

    prefix_len = (cur + 15) & ~15
    append_pos = (prefix_len + len(orig_td) + 15) & ~15

    # Place appended Lucario blocks
    cur_app = append_pos
    new_ep_pos = {}
    for fi, _, _, _, _, _ in expand_specs:
        cur_app = (cur_app + 15) & ~15
        new_ep_pos[fi] = cur_app
        cur_app += len(clones[fi][0])
    total_len = (cur_app + 15) & ~15

    out_td = bytearray(total_len)
    # 1) Write root pointer, root vtable, root table
    struct.pack_into("<I", out_td, 0, new_root_pos)
    struct.pack_into("<HH", out_td, new_vt_pos, vt_size, root_tbl_size)
    for fi in range(num_rf):
        struct.pack_into("<H", out_td, new_vt_pos + 4 + fi * 2, 4 + fi * 4)
    struct.pack_into("<i", out_td, new_root_pos, new_root_pos - new_vt_pos)
    for fi in range(num_rf):
        fpos = new_root_pos + 4 + fi * 4
        if fi in new_vec_pos:
            target = new_vec_pos[fi]
        else:
            target = prefix_len + orig_targets[fi]
        assert target > fpos
        struct.pack_into("<I", out_td, fpos, target - fpos)

    # 2) Copy orig_td verbatim at prefix_len
    out_td[prefix_len:prefix_len + len(orig_td)] = orig_td

    # 3) Write expanded vectors & appended Lucario blocks
    for fi, _, _, _, _, _ in expand_specs:
        blk, vts, sp_rel, fm_rel, nm_rel = clones[fi]
        ep_dst = new_ep_pos[fi]
        new_blk = bytearray(blk)
        # Patch all 5 vtable soffsets to point to shifted shared vtables inside orig_td
        for rt_rel, orig_vt in vts:
            shifted_vt = prefix_len + orig_vt
            soff = (ep_dst + rt_rel) - shifted_vt
            struct.pack_into("<i", new_blk, rt_rel, soff)
        # Patch species hash -> Lucario, form hash -> "", unique name hash
        struct.pack_into("<Q", new_blk, sp_rel, LUCARIO_SP_HASH)
        struct.pack_into("<Q", new_blk, fm_rel, FNV_EMPTY)
        struct.pack_into("<Q", new_blk, nm_rel, fnv1a_64(f"pm0448_00_tpl_f{fi}"))
        out_td[ep_dst:ep_dst + len(new_blk)] = new_blk

        # Write vector
        vp = new_vec_pos[fi]
        orig_eps = orig_vecs[fi]
        struct.pack_into("<I", out_td, vp, len(orig_eps) + 1)
        for i, oep in enumerate(orig_eps):
            el_pos = vp + 4 + i * 4
            target = prefix_len + oep
            assert target > el_pos
            struct.pack_into("<I", out_td, el_pos, target - el_pos)
        el_last = vp + 4 + len(orig_eps) * 4
        assert ep_dst > el_last
        struct.pack_into("<I", out_td, el_last, ep_dst - el_last)

    new_td = bytes(out_td)

    # Strict round-trip verify matching main_069.c:4967-5233!
    vr = fb_root(new_td); vrf, _ = fb_vtable(new_td, vr)
    for fi, _, _, _, _, _ in expand_specs:
        vvs, vvn = fb_vec(new_td, vr, vrf[fi])
        assert vvn == len(orig_vecs[fi]) + 1
        # Verify last entry (Lucario) AND first/Machop entries!
        bulba_i = 0 if fi == 6 else 1
        for check_i, expected_hash in [(bulba_i, 0xE5B0D0817163C6F0), (vvn - 1, LUCARIO_SP_HASH)]:
            ep = fb_tbl(new_td, vvs, check_i)
            ef, _ = fb_vtable(new_td, ep)
            t0 = ep + ef[0] + struct.unpack_from("<I", new_td, ep + ef[0])[0]
            t0f, _ = fb_vtable(new_td, t0)
            t1 = t0 + t0f[0] + struct.unpack_from("<I", new_td, t0 + t0f[0])[0]
            t1f, _ = fb_vtable(new_td, t1)
            got_h = struct.unpack_from("<Q", new_td, t1 + t1f[2])[0]
            got_fm = struct.unpack_from("<Q", new_td, t1 + t1f[3])[0]
            assert got_h == expected_hash, f"Field {fi}[{check_i}] hash mismatch: {got_h:#x} != {expected_hash:#x}"
            assert got_fm == FNV_EMPTY
    print(f"  [VERIFY] template_data.bin ({len(orig_td):,} -> {len(new_td):,}B): Field 1/5/6 Lucario templates verified!")

    # Repack placement.gfpak by appending LZ4-compressed new_td and updating file_info[t_idx]
    comp_td = lz4_compress_literal(new_td)
    assert lz4_decompress(comp_td, len(new_td)) == new_td
    fi_off = struct.unpack_from("<Q", raw_pak, 0x18)[0]
    pad_len = (-len(raw_pak)) & 0xF
    if pad_len:
        raw_pak.extend(b"\x00" * pad_len)
    new_off = len(raw_pak)
    raw_pak.extend(comp_td)
    tail_pad = (-len(raw_pak)) & 0xF
    if tail_pad:
        raw_pak.extend(b"\x00" * tail_pad)
    struct.pack_into("<HHIIIQ", raw_pak, fi_off + t_idx * 24, 9, 2, len(new_td), len(comp_td), 0xCC, new_off)

    out_path = os.path.join(OUT_ROMFS, "bin", "archive", "field", "placement.gfpak")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(raw_pak)

    # Round-trip verify GFPAK read!
    vfh, vfold, vent = read_gfpak_raw(out_path)
    assert vent[t_idx][5] == new_td
    print(f"[OK] Wrote placement.gfpak ({len(raw_pak):,} bytes, 148 files, template_data.bin verified)")

# ---------------------------------------------------------------------------
# Step 2e: Add Poké Ball Plus (palma) LED & wave files for Lucario (#448)
# (Loaded when initiating wild capture encounter; missing file -> ReadFile(NULL) crash!)
# ---------------------------------------------------------------------------
def build_palma_files():
    pairs = [
        ("bin/app/palma/rgbled/poke_c_0106_000_N.bin", "bin/app/palma/rgbled/poke_c_0448_000_N.bin"),
        ("bin/app/palma/rgbled/poke_c_0106_000_R.bin", "bin/app/palma/rgbled/poke_c_0448_000_R.bin"),
        ("bin/app/palma/rgbled/poke_f_0106_000_N.bin", "bin/app/palma/rgbled/poke_f_0448_000_N.bin"),
        ("bin/app/palma/rgbled/poke_f_0106_000_R.bin", "bin/app/palma/rgbled/poke_f_0448_000_R.bin"),
        ("bin/app/palma/wave/pv0106_Common_adpcm.wav", "bin/app/palma/wave/pv0448_Common_adpcm.wav"),
        ("bin/app/palma/wave/pv0106_Happy_adpcm.wav",  "bin/app/palma/wave/pv0448_Happy_adpcm.wav"),
    ]
    for src_rel, dst_rel in pairs:
        src = os.path.join(LGPE, *src_rel.split("/"))
        dst = os.path.join(OUT_ROMFS, *dst_rel.split("/"))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        data = open(src, "rb").read()
        with open(dst, "wb") as f:
            f.write(data)
    print(f"[OK] Added {len(pairs)} palma RGB/wave files for Lucario (#448)")

# ---------------------------------------------------------------------------
# Step 2f: Add LGPE-compatible move learnset bin/pokelib/waza_oboe/wot_448.bin
# (LGPE preloads only 0..151 + 808..809 from waza_oboe.gfpak then unmounts it;
#  loose wot_448.bin is loaded on-demand by WazaOboe::Load. All moves are
#  strictly verified to have .bseq battle animations in LGPE!)
# ---------------------------------------------------------------------------
def build_waza_oboe():
    seq_dir = os.path.join(LGPE, "bin", "battle", "waza", "sequence")
    valid_moves = set()
    for fn in os.listdir(seq_dir):
        m = re.match(r"ew(\d+)\.bseq$", fn)
        if m:
            valid_moves.add(int(m.group(1)))

    # Lucario (#448) learnset using 100% verified animated LGPE moves:
    # (move_id, level)
    learnset = [
        (98,  1),   # Quick Attack
        (67,  1),   # Low Kick
        (43,  1),   # Leer
        (68,  1),   # Counter
        (364, 6),   # Feint
        (24,  11),  # Double Kick
        (14,  15),  # Swords Dance
        (231, 20),  # Iron Tail
        (280, 25),  # Brick Break
        (347, 30),  # Calm Mind
        (430, 36),  # Flash Cannon
        (399, 42),  # Dark Pulse
        (406, 48),  # Dragon Pulse
        (276, 54),  # Superpower
        (63,  60),  # Hyper Beam
    ]
    buf = bytearray()
    for mid, lvl in learnset:
        assert mid in valid_moves, f"Move {mid} has no LGPE .bseq animation!"
        buf.extend(struct.pack("<HH", mid, lvl))
    buf.extend(struct.pack("<HH", 0xFFFF, 0xFFFF))

    out_path = os.path.join(OUT_ROMFS, "bin", "pokelib", "waza_oboe", "wot_448.bin")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(buf)
    print(f"[OK] Wrote {out_path} ({len(buf)} bytes, {len(learnset)} verified LGPE moves)")

# ---------------------------------------------------------------------------
# Step 2g: Convert Shield 2D party/box icon -> LGPE dummy.arc + pokecaplist.bin
# ---------------------------------------------------------------------------
def _div_round_up(n, d):
    return (n + d - 1) // d

def _tegra_gob_offset(x_bytes, y, width_bytes, bh_gobs):
    gob_x = x_bytes // 64
    gob_y = y // 8
    block_y = gob_y // bh_gobs
    in_block_y = gob_y % bh_gobs
    width_in_gobs = _div_round_up(width_bytes, 64)
    gob_idx = block_y * width_in_gobs * bh_gobs + gob_x * bh_gobs + in_block_y
    in_gob = (((x_bytes & 0x3f) // 32) * 256
              + (((y & 7) // 2) * 64)
              + (((x_bytes & 0x1f) // 16) * 32)
              + ((y & 1) * 16)
              + (x_bytes & 0x0f))
    return gob_idx * 512 + in_gob

def _deswizzle_tegra(data, w_units, h_units, bpu, bh_log2):
    bh_gobs = 1 << bh_log2
    w_bytes = w_units * bpu
    out = bytearray(w_bytes * h_units)
    for y in range(h_units):
        for x in range(w_units):
            src = _tegra_gob_offset(x * bpu, y, w_bytes, bh_gobs)
            dst = (y * w_units + x) * bpu
            out[dst:dst + bpu] = data[src:src + bpu]
    return bytes(out)

def _swizzle_tegra(linear, w_units, h_units, bpu, bh_log2):
    bh_gobs = 1 << bh_log2
    w_bytes = w_units * bpu
    w_gobs = _div_round_up(w_bytes, 64)
    h_blocks = _div_round_up(_div_round_up(h_units, 8), bh_gobs)
    out = bytearray(w_gobs * h_blocks * bh_gobs * 512)
    for y in range(h_units):
        for x in range(w_units):
            dst = _tegra_gob_offset(x * bpu, y, w_bytes, bh_gobs)
            src = (y * w_units + x) * bpu
            out[dst:dst + bpu] = linear[src:src + bpu]
    return bytes(out)

def _decode_bc1_rgba(lin, w, h):
    rgba = bytearray(w * h * 4)
    bw, bh = w // 4, h // 4
    for by in range(bh):
        for bx in range(bw):
            off = (by * bw + bx) * 8
            c0, c1, bits = struct.unpack_from("<HHI", lin, off)
            p0 = (((c0 >> 11) & 31) * 255 // 31, ((c0 >> 5) & 63) * 255 // 63, (c0 & 31) * 255 // 31, 255)
            p1 = (((c1 >> 11) & 31) * 255 // 31, ((c1 >> 5) & 63) * 255 // 63, (c1 & 31) * 255 // 31, 255)
            if c0 > c1:
                p2 = ((2 * p0[0] + p1[0]) // 3, (2 * p0[1] + p1[1]) // 3, (2 * p0[2] + p1[2]) // 3, 255)
                p3 = ((p0[0] + 2 * p1[0]) // 3, (p0[1] + 2 * p1[1]) // 3, (p0[2] + 2 * p1[2]) // 3, 255)
            else:
                p2 = ((p0[0] + p1[0]) // 2, (p0[1] + p1[1]) // 2, (p0[2] + p1[2]) // 2, 255)
                p3 = (0, 0, 0, 0)
            pal = (p0, p1, p2, p3)
            for py in range(4):
                for px in range(4):
                    idx = (bits >> ((py * 4 + px) * 2)) & 3
                    di = ((by * 4 + py) * w + (bx * 4 + px)) * 4
                    rgba[di:di + 4] = bytes(pal[idx])
    return bytes(rgba)

def convert_shield_icon_to_lgpe_swizzled(shield_bntx_path: str) -> bytes:
    """Decode Shield 136x112 BC1 BNTX icon -> downsample 2x -> LGPE 68x56 A1B5G5R5 Tegra-swizzled (12288 B)."""
    sb = open(shield_bntx_path, "rb").read()
    b0 = struct.unpack_from("<Q", sb, 0x198)[0]
    w, h = struct.unpack_from("<II", sb, b0 + 0x24)
    img_sz = struct.unpack_from("<I", sb, b0 + 0x50)[0]
    pa = struct.unpack_from("<Q", sb, b0 + 0x70)[0]
    mip0 = struct.unpack_from("<Q", sb, pa)[0]
    assert (w, h) == (136, 112), f"Unexpected Shield icon dims {w}x{h}"
    lin_bc1 = _deswizzle_tegra(sb[mip0:mip0 + img_sz], w // 4, h // 4, 8, 2)
    rgba_hi = _decode_bc1_rgba(lin_bc1, w, h)

    # 2x2 box-filter downsample (alpha-weighted RGB) -> 68x56 A1B5G5R5 (bit15=A, 10..14=B, 5..9=G, 0..4=R)
    dst_w, dst_h = 68, 56
    lin_5551 = bytearray(dst_w * dst_h * 2)
    for y in range(dst_h):
        for x in range(dst_w):
            rs = gs = bs = asum = cnt = 0
            for dy in (0, 1):
                for dx in (0, 1):
                    si = ((y * 2 + dy) * w + (x * 2 + dx)) * 4
                    a = rgba_hi[si + 3]
                    asum += a
                    if a > 0:
                        rs += rgba_hi[si]
                        gs += rgba_hi[si + 1]
                        bs += rgba_hi[si + 2]
                        cnt += 1
            if asum >= 510 and cnt > 0:  # >= 2 of 4 subpixels opaque
                r5 = min(31, ((rs // cnt) * 31 + 127) // 255)
                g5 = min(31, ((gs // cnt) * 31 + 127) // 255)
                b5 = min(31, ((bs // cnt) * 31 + 127) // 255)
                val = (1 << 15) | (b5 << 10) | (g5 << 5) | r5
            else:
                val = 0
            struct.pack_into("<H", lin_5551, (y * dst_w + x) * 2, val)

    swiz = _swizzle_tegra(bytes(lin_5551), dst_w, dst_h, 2, 3)
    assert len(swiz) == 0x3000
    return swiz

def _build_resdic(names: list[str]):
    """Build Nintendo nn::util::ResDic Patricia trie (from-end bit order) and verify 100% lookup."""
    def get_bit(kb: bytes, ref: int) -> int:
        byte_idx = ref >> 3
        bit_idx = ref & 7
        if byte_idx < len(kb):
            return (kb[len(kb) - 1 - byte_idx] >> bit_idx) & 1
        return 0

    def first_diff_bit(a: bytes, b: bytes) -> int:
        mlen = max(len(a), len(b))
        for byte_idx in range(mlen):
            ba = a[len(a) - 1 - byte_idx] if byte_idx < len(a) else 0
            bb = b[len(b) - 1 - byte_idx] if byte_idx < len(b) else 0
            diff = ba ^ bb
            if diff:
                for bit_idx in range(8):
                    if (diff >> bit_idx) & 1:
                        return (byte_idx << 3) | bit_idx
        raise ValueError(f"Duplicate ResDic key: {a!r}")

    # Node format: [ref_bit, left_idx, right_idx, key_bytes]
    nodes = [[-1, 0, 0, b""]]
    for nm in names:
        kb = nm.encode("utf-8")
        idx = len(nodes)
        # 1) Find closest existing node
        parent = 0
        cur = nodes[0][1]
        while nodes[parent][0] < nodes[cur][0]:
            parent = cur
            cur = nodes[cur][2] if get_bit(kb, nodes[cur][0]) else nodes[cur][1]
        ref = first_diff_bit(kb, nodes[cur][3])
        # 2) Find insertion edge with ref_bit < ref
        parent = 0
        cur = nodes[0][1]
        while nodes[parent][0] < nodes[cur][0] and nodes[cur][0] < ref:
            parent = cur
            cur = nodes[cur][2] if get_bit(kb, nodes[cur][0]) else nodes[cur][1]
        # 3) Insert node
        if get_bit(kb, ref):
            nodes.append([ref, cur, idx, kb])
        else:
            nodes.append([ref, idx, cur, kb])
        if parent == 0 or get_bit(kb, nodes[parent][0]) == 0:
            nodes[parent][1] = idx
        else:
            nodes[parent][2] = idx

    # Verify every single key matches Nintendo ResDic::FindIndex!
    for expected_idx, nm in enumerate(names, start=1):
        kb = nm.encode("utf-8")
        parent = 0
        cur = nodes[0][1]
        while nodes[parent][0] < nodes[cur][0]:
            parent = cur
            cur = nodes[cur][2] if get_bit(kb, nodes[cur][0]) else nodes[cur][1]
        assert cur == expected_idx and nodes[cur][3] == kb, f"ResDic verify failed for {nm}: got {cur}"
    return nodes

def build_icons():
    # 1) Read stock LGPE dummy.arc and pokecaplist.bin
    arc_src = os.path.join(LGPE, "bin", "app", "icon_pokemon", "dummy.arc")
    pcl_src = os.path.join(LGPE, "bin", "app", "icon_pokemon", "pokecaplist.bin")
    ad = open(arc_src, "rb").read()
    doff = struct.unpack_from("<I", ad, 12)[0]
    sfat_hl, ncnt = struct.unpack_from("<HH", ad, 0x18)
    assert ncnt == 3
    bntx_rel_start, bntx_rel_end = struct.unpack_from("<II", ad, 0x14 + sfat_hl + 2 * 16 + 8)
    orig_bntx = ad[doff + bntx_rel_start : doff + bntx_rel_end]

    orig_cnt = struct.unpack_from("<I", orig_bntx, 0x24)[0]
    info_ptr_off = struct.unpack_from("<Q", orig_bntx, 0x28)[0]
    assert info_ptr_off == 0x198

    # Extract all 221 stock (name, swizzled_12288B) pairs & template BRTI[0]
    b0_off = struct.unpack_from("<Q", orig_bntx, info_ptr_off)[0]
    tpl_brti = bytearray(orig_bntx[b0_off : b0_off + 0x2a8])
    icons = []
    for i in range(orig_cnt):
        bi = struct.unpack_from("<Q", orig_bntx, info_ptr_off + i * 8)[0]
        nm_off = struct.unpack_from("<Q", orig_bntx, bi + 0x60)[0]
        nm_len = struct.unpack_from("<H", orig_bntx, nm_off)[0]
        nm = orig_bntx[nm_off + 2 : nm_off + 2 + nm_len].decode("utf-8")
        pa = struct.unpack_from("<Q", orig_bntx, bi + 0x70)[0]
        mip0 = struct.unpack_from("<Q", orig_bntx, pa)[0]
        img_sz = struct.unpack_from("<I", orig_bntx, bi + 0x50)[0]
        assert img_sz == 0x3000
        icons.append((nm, orig_bntx[mip0 : mip0 + 0x3000]))

    # 2) Convert Shield Lucario icon + UltraSun Mega Lucario icon -> LGPE 68x56 A1B5G5R5
    sh_icon_path = os.path.join(SHIELD, "bin", "appli", "icon_pokemon", "poke_icon_0448_00s_n.bntx")
    luc_swiz = convert_shield_icon_to_lgpe_swizzled(sh_icon_path)
    icons.append(("poke_icon_448_00s_n^j", luc_swiz))

    # Extract official 188px LGPE rainbow Mega Stone orb badge shared by all stock Kanto Mega icons
    idx_buf = bytearray(68 * 56 * 2)
    for i in range(68 * 56):
        struct.pack_into("<H", idx_buf, i * 2, i)
    sw_idx = _swizzle_tegra(bytes(idx_buf), 68, 56, 2, 3)

    def _deswiz_5551(swiz_bytes):
        rgba = bytearray(68 * 56 * 4)
        for so in range(0, len(sw_idx), 2):
            pi = struct.unpack_from("<H", sw_idx, so)[0]
            if pi < 68 * 56:
                v = struct.unpack_from("<H", swiz_bytes, so)[0]
                if v & 0x8000:
                    rgba[pi * 4 + 0] = ((v & 0x1F) * 255 + 15) // 31
                    rgba[pi * 4 + 1] = (((v >> 5) & 0x1F) * 255 + 15) // 31
                    rgba[pi * 4 + 2] = (((v >> 10) & 0x1F) * 255 + 15) // 31
                    rgba[pi * 4 + 3] = 255
        return bytes(rgba)

    mega_stock_rgbas = [
        _deswiz_5551(sw) for nm, sw in icons
        if any(nm.startswith(f"poke_icon_{sp:03d}_0") for sp in (15, 18, 65, 80, 94, 115, 127, 130, 142, 150))
        and "_00" not in nm
    ]
    mega_orb = bytearray(68 * 56 * 4)
    if mega_stock_rgbas:
        for y in range(30, 56):
            for x in range(44, 68):
                off = (y * 68 + x) * 4
                p0 = mega_stock_rgbas[0][off:off + 4]
                if p0[3] > 0 and sum(1 for mr in mega_stock_rgbas if mr[off:off + 4] == p0) >= len(mega_stock_rgbas) - 2:
                    mega_orb[off:off + 4] = p0

    # Authentic hand-drawn USUM 3DS pixel-art Mega Lucario (/a/0/6/2 entry 606) -> LGPE 68x56 pixel art!
    import usum_to_lgpe as u
    pg = u.USUMPixelIconsGARC()
    try:
        iw, ih, irgba = pg.get_icon_rgba(606)
    finally:
        pg.close()
    rgba68 = u.upscale_usum_pixel_icon_to_lgpe(iw, ih, irgba, mega_orb_rgba=bytes(mega_orb))
    lin_5551 = bytearray(68 * 56 * 2)
    for y in range(56):
        for x in range(68):
            si = (y * 68 + x) * 4
            if rgba68[si + 3] >= 128:
                r5 = min(31, (rgba68[si] * 31 + 127) // 255)
                g5 = min(31, (rgba68[si + 1] * 31 + 127) // 255)
                b5 = min(31, (rgba68[si + 2] * 31 + 127) // 255)
                val = (1 << 15) | (b5 << 10) | (g5 << 5) | r5
            else:
                val = 0
            struct.pack_into("<H", lin_5551, (y * 68 + x) * 2, val)
    mluc_swiz = _swizzle_tegra(bytes(lin_5551), 68, 56, 2, 3)
    assert len(mluc_swiz) == 0x3000
    icons.append(("poke_icon_448_01s_n^j", mluc_swiz))
    N = len(icons)

    # 3) Rebuild timg/__Combined.bntx cleanly
    # Layout: [0..0x198 header] [info_ptr[N]] [_STR] [_DIC] [BRTI[N]] [pad -> 0x1000-0x10] [BRTD] [_RLT]
    names = [nm for nm, _ in icons]
    dic_nodes = _build_resdic(names)

    # Build _STR section
    str_off = (0x198 + N * 8 + 7) & ~7
    str_buf = bytearray()
    str_buf.extend(struct.pack("<4sIIII", b"_STR", 0, 0, 0, N + 1))  # count = "__Combined" + N names
    empty_str_off = str_off + len(str_buf)
    str_buf.extend(b"\x00\x00\x00\x00")  # "" (u16 len=0, NUL, pad)
    combined_str_off = str_off + len(str_buf)
    cb = b"__Combined"
    str_buf.extend(struct.pack("<H", len(cb)) + cb + b"\x00")
    if len(str_buf) & 1:
        str_buf.append(0)
    name_offs = []
    for nm in names:
        name_offs.append(str_off + len(str_buf))
        nb = nm.encode("utf-8")
        str_buf.extend(struct.pack("<H", len(nb)) + nb + b"\x00")
        if len(str_buf) & 1:
            str_buf.append(0)
    while len(str_buf) & 7:
        str_buf.append(0)
    struct.pack_into("<II", str_buf, 4, len(str_buf), len(str_buf))

    dict_off = str_off + len(str_buf)
    dic_buf = bytearray()
    dic_buf.extend(struct.pack("<4sI", b"_DIC", N))
    for ni, (ref, li, ri, _) in enumerate(dic_nodes):
        noff = empty_str_off if ni == 0 else name_offs[ni - 1]
        dic_buf.extend(struct.pack("<iHHQ", ref, li, ri, noff))

    brti0_off = (dict_off + len(dic_buf) + 7) & ~7
    brti_end = brti0_off + N * 0x2a8
    brtd_data_start = (brti_end + 0x10 + 0xFFF) & ~0xFFF
    brtd_off = brtd_data_start - 0x10
    brtd_size = 0x10 + N * 0x3000
    reloc_off = brtd_off + brtd_size
    assert (reloc_off & 0xFFF) == 0

    # Build _RLT (exact 2 sections, 8 entries matching stock LGPE)
    rlt_buf = bytearray()
    rlt_buf.extend(struct.pack("<4sIII", b"_RLT", reloc_off, 2, 0))
    # Section 0: [0 .. brti_end], entries 0..5 (6 entries)
    rlt_buf.extend(struct.pack("<QIIII", 0, 0, brti_end, 0, 6))
    # Section 1: [brtd_off .. brtd_off + brtd_size], entries 6..7 (2 entries)
    rlt_buf.extend(struct.pack("<QIIII", 0, brtd_off, brtd_size, 6, 2))
    # 8 relocation entries: (pos, struct_cnt, offset_cnt, pad_cnt)
    rlt_entries = [
        (0x28,           1,     1,  0),  # info_ptr_off
        (0x38,           1,     2,  0),  # dict_off, mem_pool_off (0x40)
        (0x198,          1,     N,  0),  # info_ptr[0..N-1] (note: off_cnt is u8! handle N > 255 in Phase 1!)
        (dict_off + 0x10, N + 1, 1, 1),  # _DIC node.name_off
        (brti0_off + 0x60, N,   3, 82),  # BRTI name_ptr, parent_ptr, ptr_arr
        (brti0_off + 0x80, N,   2, 83),  # BRTI tex_slot, samp_slot
        (0x30,           1,     1,  0),  # data_blk_off (Section 1)
        (brti0_off + 0x2a0, N,  1, 84),  # BRTI mip0_off (Section 1)
    ]
    assert N <= 255, "For N > 255 split entry 2 into struct_cnt=N, off_cnt=1, pad_cnt=0!"
    for pos, sc, oc, pc in rlt_entries:
        rlt_buf.extend(struct.pack("<IHBB", pos, sc, oc, pc))

    file_sz = reloc_off + len(rlt_buf)
    bntx_out = bytearray(file_sz)
    # Header [0..0x198) from stock, patched
    bntx_out[0:0x198] = orig_bntx[0:0x198]
    struct.pack_into("<I", bntx_out, 0x10, combined_str_off + 2)  # points to "__Combined" chars
    struct.pack_into("<H", bntx_out, 0x16, str_off)
    struct.pack_into("<II", bntx_out, 0x18, reloc_off, file_sz)
    struct.pack_into("<I", bntx_out, 0x24, N)
    struct.pack_into("<QQQ", bntx_out, 0x28, 0x198, brtd_off, dict_off)
    # info_ptr[0..N-1]
    for i in range(N):
        struct.pack_into("<Q", bntx_out, 0x198 + i * 8, brti0_off + i * 0x2a8)
    # _STR & _DIC
    bntx_out[str_off : str_off + len(str_buf)] = str_buf
    bntx_out[dict_off : dict_off + len(dic_buf)] = dic_buf
    # BRTI[0..N-1] & BRTD pixel payloads
    struct.pack_into("<4sIII", bntx_out, brtd_off, b"BRTD", 0, brtd_size, 0)
    for i, (_, swiz) in enumerate(icons):
        bi = brti0_off + i * 0x2a8
        bntx_out[bi : bi + 0x2a8] = tpl_brti
        struct.pack_into("<QQQ", bntx_out, bi + 0x60, name_offs[i], 0x20, bi + 0x2a0)
        struct.pack_into("<QQ", bntx_out, bi + 0x80, bi + 0xa0, bi + 0x1a0)
        mip_off = brtd_data_start + i * 0x3000
        struct.pack_into("<Q", bntx_out, bi + 0x2a0, mip_off)
        bntx_out[mip_off : mip_off + 0x3000] = swiz
    bntx_out[reloc_off : reloc_off + len(rlt_buf)] = rlt_buf

    # Pack into dummy.arc (timg/__Combined.bntx is the last SARC entry!)
    arc_out = bytearray(ad[:doff + bntx_rel_start])
    arc_out.extend(bntx_out)
    struct.pack_into("<I", arc_out, 0x08, len(arc_out))
    struct.pack_into("<I", arc_out, 0x14 + sfat_hl + 2 * 16 + 12, bntx_rel_start + len(bntx_out))

    out_arc = os.path.join(OUT_ROMFS, "bin", "app", "icon_pokemon", "dummy.arc")
    os.makedirs(os.path.dirname(out_arc), exist_ok=True)
    with open(out_arc, "wb") as f:
        f.write(arc_out)

    # 4) Update pokecaplist.bin (keep sorted by species, form, gender!)
    pcl_raw = open(pcl_src, "rb").read()
    pcl_ents = [struct.unpack_from("<HHHH", pcl_raw, i * 8) for i in range(len(pcl_raw) // 8)]
    pcl_ents.append((448, 0, 0, 0))
    pcl_ents.append((448, 1, 0, 0))
    pcl_ents.sort(key=lambda x: (x[0], x[1], x[2], x[3]))
    pcl_out = b"".join(struct.pack("<HHHH", *e) for e in pcl_ents)
    out_pcl = os.path.join(OUT_ROMFS, "bin", "app", "icon_pokemon", "pokecaplist.bin")
    with open(out_pcl, "wb") as f:
        f.write(pcl_out)
    print(f"[OK] Wrote dummy.arc ({len(arc_out):,} bytes, {N} icons, ResDic verified) & pokecaplist.bin ({len(pcl_ents)} entries)")

# ---------------------------------------------------------------------------
# Step 3: Patch Route 1 (Zone 18) ALL 3 ground slots -> Lucario (#448) for instant verification
# ---------------------------------------------------------------------------
def build_encounters():
    for fname in ["encount_data_p.bin", "encount_data_e.bin"]:
        src = os.path.join(LGPE, "bin", "field", "param", "encount", fname)
        ba = bytearray(open(src, "rb").read())
        r = fb_root(ba)
        rf, _ = fb_vtable(ba, r)
        vs, vn = fb_vec(ba, r, rf[0])
        z = fb_tbl(ba, vs, 18)  # Zone 18 = road001 (Route 1)
        zf, _ = fb_vtable(ba, z)
        svs, svn = fb_vec(ba, z, zf[10])  # Ground slots
        patched = []
        for k in range(3):
            st = fb_tbl(ba, svs, k)
            sf, _ = fb_vtable(ba, st)
            old_rate = struct.unpack_from("<H", ba, st + sf[0])[0]
            old_sp = struct.unpack_from("<H", ba, st + sf[1])[0]
            struct.pack_into("<H", ba, st + sf[1], 448)
            patched.append(f"slot[{k}]({old_rate}%):{old_sp}->448")
        out_path = os.path.join(OUT_ROMFS, "bin", "field", "param", "encount", fname)
        os.makedirs(os.path.dirname(out_path), exist_ok=True)
        with open(out_path, "wb") as f:
            f.write(ba)
        print(f"[OK] Patched {fname} Zone 18 (road001): {', '.join(patched)}")

# ---------------------------------------------------------------------------
# Step 4: Activate Lucarionite (item 673) at 0₽ & add to all Poké Mart tiers
# ---------------------------------------------------------------------------
def build_lucarionite_and_shop():
    # 1) Patch bin/pokelib/item/item673.dat (Lucarita):
    #    price = 0 (0₽), flags+pocket @+0x08 = 0x029F (Pocket 5 Mega Stones, matching Venusaurite item659.dat),
    #    sort index @+0x0F = 0x74 (right after 0x73 Mewtwonite Y).
    src_item = os.path.join(LGPE, "bin", "pokelib", "item", "item673.dat")
    item_ba = bytearray(open(src_item, "rb").read())
    assert len(item_ba) == 36
    struct.pack_into("<H", item_ba, 0x00, 0)       # 0 * 10 = 0₽
    struct.pack_into("<H", item_ba, 0x08, 0x029F)  # field_pocket = (0x029F >> 7) & 0xF = 5
    item_ba[0x0F] = 0x74
    out_item = os.path.join(OUT_ROMFS, "bin", "pokelib", "item", "item673.dat")
    os.makedirs(os.path.dirname(out_item), exist_ok=True)
    with open(out_item, "wb") as f:
        f.write(item_ba)

    # 2) Patch bin/pokelib/item/field_pocket.dat so Bag::AddItem / HasItem / GetItemCount accept item 673 in Pocket 5!
    src_fp = os.path.join(LGPE, "bin", "pokelib", "item", "field_pocket.dat")
    fp_ba = bytearray(open(src_fp, "rb").read())
    assert len(fp_ba) == 1058 and fp_ba[659] == 0x05
    fp_ba[673] = 0x05
    out_fp = os.path.join(OUT_ROMFS, "bin", "pokelib", "item", "field_pocket.dat")
    with open(out_fp, "wb") as f:
        f.write(fp_ba)

    # 3) Rebuild bin/app/shop/shop_data.bin adding item 673 (Lucarita) to all 9 Poké Mart badge tiers (0..8)
    src_shop = os.path.join(LGPE, "bin", "app", "shop", "shop_data.bin")
    sd = open(src_shop, "rb").read()
    r = fb_root(sd)
    rf, _ = fb_vtable(sd, r)

    # Parse field[0]: single-list specialty shops (table { f0: u64 hash, f1: table { f0: vec<u32> items } })
    single_shops = []
    vs0, vn0 = fb_vec(sd, r, rf[0])
    for i in range(vn0):
        t = fb_tbl(sd, vs0, i)
        tf, _ = fb_vtable(sd, t)
        h = struct.unpack_from("<Q", sd, t + tf[0])[0]
        lt = t + tf[1] + struct.unpack_from("<I", sd, t + tf[1])[0]
        lf, _ = fb_vtable(sd, lt)
        ivs, ivn = fb_vec(sd, lt, lf[0])
        items = [struct.unpack_from("<I", sd, ivs + j * 4)[0] for j in range(ivn)]
        single_shops.append((h, items))

    # Parse field[1]: badge-tiered Poké Mart (table { f0: u64 hash, f1: vec<table { f0: vec<u32> items }> })
    tiered_shops = []
    vs1, vn1 = fb_vec(sd, r, rf[1])
    for i in range(vn1):
        t = fb_tbl(sd, vs1, i)
        tf, _ = fb_vtable(sd, t)
        h = struct.unpack_from("<Q", sd, t + tf[0])[0]
        tvs, tvn = fb_vec(sd, t, tf[1])
        tiers = []
        for ti in range(tvn):
            tt = fb_tbl(sd, tvs, ti)
            ttf, _ = fb_vtable(sd, tt)
            ivs, ivn = fb_vec(sd, tt, ttf[0])
            items = [struct.unpack_from("<I", sd, ivs + j * 4)[0] for j in range(ivn)]
            if 673 not in items:
                items.append(673)
            tiers.append(items)
        tiered_shops.append((h, tiers))

    # Serialize shop_data.bin cleanly with FlatBufWriter
    fb = FlatBufWriter()
    s0_offs = []
    for h, items in single_shops:
        ivec = fb.create_u32_vector(items)
        lt = fb.write_table(1, [(0, "uoffset", ivec)])
        st = fb.write_table(2, [(0, "u64", h), (1, "uoffset", lt)])
        s0_offs.append(st)
    f0_vec = fb.create_offset_vector(s0_offs)

    s1_offs = []
    for h, tiers in tiered_shops:
        t_offs = []
        for items in tiers:
            ivec = fb.create_u32_vector(items)
            tt = fb.write_table(1, [(0, "uoffset", ivec)])
            t_offs.append(tt)
        tvec = fb.create_offset_vector(t_offs)
        st = fb.write_table(2, [(0, "u64", h), (1, "uoffset", tvec)])
        s1_offs.append(st)
    f1_vec = fb.create_offset_vector(s1_offs)

    root_off = fb.write_table(2, [(0, "uoffset", f0_vec), (1, "uoffset", f1_vec)])
    shop_out = fb.finish(root_off)

    # Round-trip verify shop_data.bin
    vr = fb_root(shop_out); vrf, _ = fb_vtable(shop_out, vr)
    vvs0, vvn0 = fb_vec(shop_out, vr, vrf[0])
    assert vvn0 == len(single_shops)
    for i, (eh, eitems) in enumerate(single_shops):
        t = fb_tbl(shop_out, vvs0, i); tf, _ = fb_vtable(shop_out, t)
        assert struct.unpack_from("<Q", shop_out, t + tf[0])[0] == eh
        lt = t + tf[1] + struct.unpack_from("<I", shop_out, t + tf[1])[0]
        lf, _ = fb_vtable(shop_out, lt)
        ivs, ivn = fb_vec(shop_out, lt, lf[0])
        assert [struct.unpack_from("<I", shop_out, ivs + j * 4)[0] for j in range(ivn)] == eitems
    vvs1, vvn1 = fb_vec(shop_out, vr, vrf[1])
    assert vvn1 == len(tiered_shops)
    for i, (eh, etiers) in enumerate(tiered_shops):
        t = fb_tbl(shop_out, vvs1, i); tf, _ = fb_vtable(shop_out, t)
        assert struct.unpack_from("<Q", shop_out, t + tf[0])[0] == eh
        tvs, tvn = fb_vec(shop_out, t, tf[1])
        assert tvn == len(etiers)
        for ti, eitems in enumerate(etiers):
            tt = fb_tbl(shop_out, tvs, ti); ttf, _ = fb_vtable(shop_out, tt)
            ivs, ivn = fb_vec(shop_out, tt, ttf[0])
            got = [struct.unpack_from("<I", shop_out, ivs + j * 4)[0] for j in range(ivn)]
            assert got == eitems and 673 in got

    out_shop = os.path.join(OUT_ROMFS, "bin", "app", "shop", "shop_data.bin")
    os.makedirs(os.path.dirname(out_shop), exist_ok=True)
    with open(out_shop, "wb") as f:
        f.write(shop_out)
    print(f"[OK] Wrote item673.dat (0₽, pocket 5), field_pocket.dat ([673]=0x05), and shop_data.bin ({len(shop_out)}B, Lucarita in all 9 Poké Mart tiers)")

# =============================================================================
# Step 2i: Audio — Mega Evolution SFX (em000_0.bseq) + Lucario/Mega Lucario Cries
# =============================================================================
USUM_CRY_GARC_OFF = 0x6038340  # /a/0/7/3 (4368 CSEQ + 965 CWAR DSP-ADPCM cries)
USUM_CRY_CWAR_BASE = 4368
USUM_CWAR_LUCARIO = 502        # #448 Lucario (0.687s, 32728 Hz)
USUM_CWAR_MEGA_LUCARIO = 503   # #448_1 Mega Lucario (1.324s, 32728 Hz)


def fnv1_32(s: str) -> int:
    h = 2166136261
    for c in s.lower().encode("ascii"):
        h = ((h * 16777619) ^ c) & 0xFFFFFFFF
    return h


def decode_cwav_dspadpcm(cwav: bytes):
    """Decode Nintendo 3DS CWAV mono DSP-ADPCM -> (sample_rate, list[int16])."""
    assert cwav[:4] == b"CWAV", f"Expected CWAV, got {cwav[:4]!r}"
    ioff = struct.unpack_from("<I", cwav, 0x18)[0]
    doff = struct.unpack_from("<I", cwav, 0x24)[0]
    assert cwav[ioff : ioff + 4] == b"INFO" and cwav[doff : doff + 4] == b"DATA"
    enc = cwav[ioff + 8]
    sr = struct.unpack_from("<I", cwav, ioff + 12)[0]
    lend = struct.unpack_from("<I", cwav, ioff + 20)[0]
    nch = struct.unpack_from("<I", cwav, ioff + 28)[0]
    assert enc == 2 and nch == 1, f"Unsupported CWAV enc={enc} nch={nch}"
    _, _, ch_ref_off = struct.unpack_from("<HHI", cwav, ioff + 32)
    ch_pos = ioff + 28 + ch_ref_off
    _, _, samp_off = struct.unpack_from("<HHI", cwav, ch_pos)
    _, _, adpcm_off = struct.unpack_from("<HHI", cwav, ch_pos + 8)
    adpcm_pos = ch_pos + adpcm_off
    coeffs = struct.unpack_from("<16h", cwav, adpcm_pos)
    _, yn1, yn2 = struct.unpack_from("<Hhh", cwav, adpcm_pos + 32)

    src = cwav[doff + 8 + samp_off :]
    samples = []
    pos = 0
    while len(samples) < lend and pos + 8 <= len(src):
        hdr = src[pos]
        pos += 1
        scale = 1 << (hdr & 0x0F)
        cidx = (hdr >> 4) & 0x07
        c1 = coeffs[cidx * 2]
        c2 = coeffs[cidx * 2 + 1]
        for b in src[pos : pos + 7]:
            for nib in ((b >> 4) & 0xF, b & 0xF):
                if nib >= 8:
                    nib -= 16
                s = (((nib * scale) << 11) + 1024 + c1 * yn1 + c2 * yn2) >> 11
                if s > 32767:
                    s = 32767
                elif s < -32768:
                    s = -32768
                samples.append(s)
                yn2 = yn1
                yn1 = s
                if len(samples) >= lend:
                    break
            if len(samples) >= lend:
                break
        pos += 7
    return sr, samples


def resample_catmull_rom(samples, src_sr: int, dst_sr: int = 48000):
    """Smooth Catmull-Rom cubic resample mono int16 -> int16 at dst_sr."""
    n = len(samples)
    out_n = int(round(n * dst_sr / src_sr))
    ratio = src_sr / dst_sr
    out = [0] * out_n
    for i in range(out_n):
        pos = i * ratio
        i1 = int(pos)
        t = pos - i1
        p0 = samples[i1 - 1] if i1 > 0 else samples[0]
        p1 = samples[i1] if i1 < n else samples[-1]
        p2 = samples[i1 + 1] if i1 + 1 < n else samples[-1]
        p3 = samples[i1 + 2] if i1 + 2 < n else samples[-1]
        t2 = t * t
        t3 = t2 * t
        v = 0.5 * (
            (2.0 * p1)
            + (-p0 + p2) * t
            + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2
            + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3
        )
        iv = int(round(v))
        if iv > 32767:
            iv = 32767
        elif iv < -32768:
            iv = -32768
        out[i] = iv
    return out


def encode_wwise_pcm16_wem(samples, sr: int = 48000) -> bytes:
    """Build native LGPE Wwise v128 PCM16 mono .wem (matching 602237896.wem fmt chunk)."""
    pcm = struct.pack(f"<{len(samples)}h", *samples)
    # Exact Wwise v128 extensible PCM16 mono 48kHz fmt chunk (24 bytes):
    # wFormatTag=0xFFFE, nCh=1, nSamplesPerSec=sr, nAvgBytesPerSec=sr*2,
    # nBlockAlign=2, wBitsPerSample=16, cbSize=6, dummy=0, dwChannelConfig=0x00004101
    fmt_body = struct.pack("<HHIIHHHHI", 0xFFFE, 1, sr, sr * 2, 2, 16, 6, 0, 0x00004101)
    fmt_chunk = b"fmt " + struct.pack("<I", len(fmt_body)) + fmt_body
    # 4-byte JUNK chunk so 'data' payload starts at 0x40 (16-byte aligned)
    junk_chunk = b"JUNK" + struct.pack("<I", 4) + b"\x00" * 4
    data_chunk = b"data" + struct.pack("<I", len(pcm)) + pcm
    riff_body = b"WAVE" + fmt_chunk + junk_chunk + data_chunk
    return b"RIFF" + struct.pack("<I", len(riff_body)) + riff_body


def build_audio():
    import shutil
    import usum_to_lgpe as u

    # 1) Mega Evolution fallback sequence: stock em000_0.bseq is missing all 3 Mega Evolution
    #    SFX (Play_SE_battle_sys_041/042/043_mega_shinka). Replace em000_0.bseq with stock
    #    em065_0.bseq (humanoid Mega Alakazam sequence with identical em000 particles + all 3 SFX).
    em_src = os.path.join(LGPE, "bin", "battle", "waza", "sequence", "em065_0.bseq")
    em_dst = os.path.join(OUT_ROMFS, "bin", "battle", "waza", "sequence", "em000_0.bseq")
    os.makedirs(os.path.dirname(em_dst), exist_ok=True)
    shutil.copy2(em_src, em_dst)

    # 2) Extract Lucario (#448) & Mega Lucario (#448_1) cries from UltraSun /a/0/7/3 -> 48kHz PCM16 .wem
    bank_dir = os.path.join(OUT_ROMFS, "bin", "sound", "NX64", "wwise", "bank")
    os.makedirs(bank_dir, exist_ok=True)
    gr = u.GARCReader(u.USUM_ROM_DEFAULT, USUM_CRY_GARC_OFF)

    cries = [
        ("Play_pv0448_00", USUM_CWAR_LUCARIO, 99044800),
        ("Play_pv0448_01", USUM_CWAR_MEGA_LUCARIO, 99044801),
    ]
    wem_sizes = {}
    for ev_name, cwar_idx, sid in cries:
        cwar = gr.read_raw(USUM_CRY_CWAR_BASE + cwar_idx)
        assert cwar[:4] == b"CWAR"
        ioff = struct.unpack_from("<I", cwar, 0x18)[0]
        foff = struct.unpack_from("<I", cwar, 0x24)[0]
        _, _, w_off, w_sz = struct.unpack_from("<HHII", cwar, ioff + 12)
        cwav = cwar[foff + 8 + w_off : foff + 8 + w_off + w_sz]
        sr, samps = decode_cwav_dspadpcm(cwav)
        samps48 = resample_catmull_rom(samps, sr, 48000)
        wem = encode_wwise_pcm16_wem(samps48, 48000)
        wem_path = os.path.join(bank_dir, f"{sid}.wem")
        with open(wem_path, "wb") as f:
            f.write(wem)
        wem_sizes[sid] = (len(wem), len(samps48) / 48000.0)

    # 3) Patch PokemonVoice_Common.bnk to register Play_pv0448_00 & Play_pv0448_01
    bnk_src = os.path.join(LGPE, "bin", "sound", "NX64", "wwise", "bank", "PokemonVoice_Common.bnk")
    bnk_raw = open(bnk_src, "rb").read()
    pos = 0
    chunks = []
    while pos + 8 <= len(bnk_raw):
        tag = bnk_raw[pos : pos + 4]
        sz = struct.unpack_from("<I", bnk_raw, pos + 4)[0]
        chunks.append((tag, bnk_raw[pos + 8 : pos + 8 + sz]))
        pos += 8 + sz

    hirc_idx = next(i for i, (t, _) in enumerate(chunks) if t == b"HIRC")
    hirc = chunks[hirc_idx][1]
    obj_cnt = struct.unpack_from("<I", hirc, 0)[0]
    p = 4
    hirc_objs = []
    used_ids = set()
    tpl = {}
    for _ in range(obj_cnt):
        ot = hirc[p]
        osz = struct.unpack_from("<I", hirc, p + 1)[0]
        body = bytearray(hirc[p + 5 : p + 5 + osz])
        oid = struct.unpack_from("<I", body, 0)[0]
        used_ids.add(oid)
        hirc_objs.append([ot, body])
        tpl[(ot, oid)] = bytes(body)
        p += 5 + osz

    # Use Play_pv0006_01 (Mega Charizard X) as exact HIRC template (normal + fainted -380c SFX,
    # SwitchContainer under ActorMixer 0x1b8b6d02, Play Action, Event)
    tpl_ev = tpl[(4, fnv1_32("Play_pv0006_01"))]
    tpl_aid = struct.unpack_from("<I", tpl_ev, 5)[0]
    tpl_act = tpl[(3, tpl_aid)]
    tpl_scid = struct.unpack_from("<I", tpl_act, 6)[0]
    tpl_sc = tpl[(6, tpl_scid)]
    tpl_sfx_norm = tpl[(2, 0x067EE3FA)]  # len 44, normal pitch
    tpl_sfx_faint = tpl[(2, 0x3E711EAB)] # len 49, fainted -380 cents pitch

    # Wwise non-Event HIRC IDs must be 30-bit ShortIDs (< 0x40000000); Events use full 32-bit FNV-1.
    next_id = 0x3E044800

    def alloc_id():
        nonlocal next_id
        while next_id in used_ids:
            next_id += 1
        val = next_id
        used_ids.add(val)
        next_id += 1
        return val

    new_sc_ids = []
    pre_mixer_objs = []   # Sound SFX (type 2) + SwitchContainer (type 6) MUST precede ActorMixer 0x1b8b6d02!
    post_events_objs = [] # Action (type 3) + Event (type 4) go after ActorMixers, matching stock HIRC order.
    for ev_name, _, sid in cries:
        eid = fnv1_32(ev_name)
        assert eid not in used_ids, f"Event {ev_name} ({eid:#x}) already exists"
        used_ids.add(eid)
        sfx_n_id = alloc_id()
        sfx_f_id = alloc_id()
        scid = alloc_id()
        aid = alloc_id()
        assert sfx_n_id < sfx_f_id < 0x40000000 and scid < 0x40000000 and aid < 0x40000000
        new_sc_ids.append(scid)

        # Build normal & fainted Sound SFX (type 2): switch plugin 0x110001 -> 0x00010001 (PCM16),
        # keep st=2 (Streamed), set sid & memsz=9728 (matching PokemonVoice_AibouIibui PCM SFX),
        # and update parent SwitchContainer ID
        sfx_n = bytearray(tpl_sfx_norm)
        struct.pack_into("<IIBII", sfx_n, 0, sfx_n_id, 0x00010001, 2, sid, 9728)
        sfx_n = bytearray(bytes(sfx_n).replace(struct.pack("<I", tpl_scid), struct.pack("<I", scid)))

        sfx_f = bytearray(tpl_sfx_faint)
        struct.pack_into("<IIBII", sfx_f, 0, sfx_f_id, 0x00010001, 2, sid, 9728)
        sfx_f = bytearray(bytes(sfx_f).replace(struct.pack("<I", tpl_scid), struct.pack("<I", scid)))

        # Build SwitchContainer (type 6): replace self ID and both child SFX IDs (kept sorted!)
        sc_bytes = tpl_sc
        sc_bytes = sc_bytes.replace(struct.pack("<I", tpl_scid), struct.pack("<I", scid))
        sc_bytes = sc_bytes.replace(struct.pack("<I", 0x067EE3FA), struct.pack("<I", sfx_n_id))
        sc_bytes = sc_bytes.replace(struct.pack("<I", 0x3E711EAB), struct.pack("<I", sfx_f_id))

        # Build Play Action (type 3) and Event (type 4)
        act = bytearray(tpl_act)
        struct.pack_into("<I", act, 0, aid)
        struct.pack_into("<I", act, 6, scid)

        ev = bytearray(tpl_ev)
        struct.pack_into("<I", ev, 0, eid)
        struct.pack_into("<I", ev, 5, aid)

        pre_mixer_objs.append([2, sfx_n])
        pre_mixer_objs.append([2, sfx_f])
        pre_mixer_objs.append([6, bytearray(sc_bytes)])
        post_events_objs.append([3, act])
        post_events_objs.append([4, ev])

    # Register the new SwitchContainers in ActorMixer 0x1b8b6d02's sorted children array
    # AND insert pre_mixer_objs immediately BEFORE ActorMixer 0x1b8b6d02!
    am_idx = None
    for idx_o, (ot, body) in enumerate(hirc_objs):
        if ot == 7 and struct.unpack_from("<I", body, 0)[0] == 0x1B8B6D02:
            old_cnt = struct.unpack_from("<I", body, 35)[0]
            assert 35 + 4 + old_cnt * 4 == len(body)
            children = list(struct.unpack_from(f"<{old_cnt}I", body, 39))
            children.extend(new_sc_ids)
            children.sort()
            new_body = bytearray(body[:35]) + struct.pack("<I", len(children)) + struct.pack(f"<{len(children)}I", *children)
            body[:] = new_body
            am_idx = idx_o
            break
    assert am_idx is not None, "ActorMixer 0x1b8b6d02 not found in PokemonVoice_Common.bnk"
    hirc_objs = hirc_objs[:am_idx] + pre_mixer_objs + hirc_objs[am_idx:] + post_events_objs

    # Re-serialize HIRC + BNK
    hirc_out = bytearray(struct.pack("<I", len(hirc_objs)))
    for ot, body in hirc_objs:
        hirc_out.append(ot)
        hirc_out.extend(struct.pack("<I", len(body)))
        hirc_out.extend(body)
    chunks[hirc_idx] = (b"HIRC", bytes(hirc_out))

    bnk_out = bytearray()
    for tag, body in chunks:
        bnk_out.extend(tag)
        bnk_out.extend(struct.pack("<I", len(body)))
        bnk_out.extend(body)

    # Round-trip verify PokemonVoice_Common.bnk
    vp = 0
    vch = {}
    while vp + 8 <= len(bnk_out):
        vt = bytes(bnk_out[vp : vp + 4])
        vsz = struct.unpack_from("<I", bnk_out, vp + 4)[0]
        vch[vt] = bytes(bnk_out[vp + 8 : vp + 8 + vsz])
        vp += 8 + vsz
    assert vp == len(bnk_out)
    vh = vch[b"HIRC"]
    vcnt = struct.unpack_from("<I", vh, 0)[0]
    assert vcnt == obj_cnt + len(cries) * 5
    vp = 4
    vmap = {}
    for _ in range(vcnt):
        vot = vh[vp]
        vosz = struct.unpack_from("<I", vh, vp + 1)[0]
        vbody = vh[vp + 5 : vp + 5 + vosz]
        vmap[(vot, struct.unpack_from("<I", vbody, 0)[0])] = vbody
        vp += 5 + vosz
    assert vp == len(vh)
    for ev_name, _, sid in cries:
        vev = vmap[(4, fnv1_32(ev_name))]
        vaid = struct.unpack_from("<I", vev, 5)[0]
        vscid = struct.unpack_from("<I", vmap[(3, vaid)], 6)[0]
        assert (6, vscid) in vmap and struct.pack("<I", vscid) in vmap[(7, 0x1B8B6D02)]

    bnk_dst = os.path.join(bank_dir, "PokemonVoice_Common.bnk")
    with open(bnk_dst, "wb") as f:
        f.write(bnk_out)
    sz0, d0 = wem_sizes[99044800]
    sz1, d1 = wem_sizes[99044801]
    print(f"[OK] Wrote em000_0.bseq (Mega SFX 041/042/043), PokemonVoice_Common.bnk ({len(bnk_out):,}B, {vcnt} HIRC objs), 99044800.wem ({sz0:,}B, {d0:.2f}s), 99044801.wem ({sz1:,}B, {d1:.2f}s)")

if __name__ == "__main__":
    print("=== Building Lucario (#448) + Mega Lucario (#448_51) Pilot Mod ===")
    build_lucario_gfpak()
    build_mega_lucario_gfpak()
    build_mega_evolution()
    build_catalog()
    build_appearance_list()
    build_poke_name_list()
    build_placement_gfpak()
    build_palma_files()
    build_waza_oboe()
    build_icons()
    build_encounters()
    build_lucarionite_and_shop()
    build_audio()
    print("=== DONE! ===")
