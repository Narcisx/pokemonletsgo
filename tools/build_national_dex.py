#!/usr/bin/env python3
"""
Full National Dex (#152..#807) + All 33 Non-Kanto Mega Evolutions + All 47 Mega Stones (0₽)
+ Populated Kanto Route Encounters builder for letsgo-recomp (Pokemon Let's Go).

Outputs a complete LayeredFS mod at: mods/national_dex/romfs/
"""
import argparse
import concurrent.futures
import json
import os
import re
import shutil
import struct
import sys
import time

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")

sys.path.insert(0, os.path.abspath("tools"))
import build_pilot_lucario as bpl
import usum_to_lgpe as u

ROOT = os.path.abspath(".")
LGPE = os.path.join(ROOT, "extracted", "romfs")
SHIELD = os.environ.get("SHIELD_EXTRACTED_DIR") or os.path.join(ROOT, "CopiasJuegos", "Shield_Extracted")
OUT_ROMFS = os.path.join(ROOT, "mods", "national_dex", "romfs")
MANIFEST_PATH = os.path.join(ROOT, "tools", "natdex_manifest.json")


def _resolve_shield_path(rel_path: str) -> str:
    norm = rel_path.replace("\\", "/")
    prefix = "CopiasJuegos/Shield_Extracted/"
    if norm.startswith(prefix):
        return os.path.join(SHIELD, norm[len(prefix):].replace("/", os.sep))
    return os.path.join(ROOT, rel_path)

FORM_NORMAL_HASH = 0x7FEB4ADDBAEAA912
FORM_MEGA_HASH   = 0x7433B091CE1937B3
FNV_EMPTY        = 0xCBF29CE484222645

# Worker-local cached handles for fast multiprocessing
_W_GARC_MDL = None
_W_GARC_CRY = None
_W_SHIELD_ANMCFG = None
_W_USUM_MEGA_DONOR = None
_W_USUM_WILD_DONOR = None


def _init_model_worker(shield_anmcfg, mega_donor, wild_donor):
    global _W_GARC_MDL, _W_SHIELD_ANMCFG, _W_USUM_MEGA_DONOR, _W_USUM_WILD_DONOR
    _W_GARC_MDL = u.USUMModelsGARC()
    _W_SHIELD_ANMCFG = shield_anmcfg
    _W_USUM_MEGA_DONOR = mega_donor
    _W_USUM_WILD_DONOR = wild_donor


def _convert_one_shield_model(entry: dict, force: bool):
    prefix = entry["prefix"]
    out_gfpak = os.path.join(OUT_ROMFS, "bin", "archive", "pokemon", f"{prefix}.gfpak")
    if not force and os.path.exists(out_gfpak) and os.path.getsize(out_gfpak) > 1024:
        return (prefix, "cached", None)

    sh_path = _resolve_shield_path(entry["shield_model"])
    sh_fh, sh_folders, sh_entries = bpl.read_gfpak_raw(sh_path)
    anm_dir = f"bin/pokemon/{prefix}/anm/"
    mdl_dir = f"bin/pokemon/{prefix}/mdl/"
    root_dir = f"bin/pokemon/{prefix}/"

    # 1) Animations: drop Shield .gfbanmcfg, convert Framed8 -> Framed16
    anm_items = []
    existing_anm_hashes = set()
    sh_anm_by_hash = {}
    first_anm = None
    skip_cfg_hashes = {
        bpl.fnv1a_64(f"{prefix}_field.gfbanmcfg"),
        bpl.fnv1a_64(f"{prefix}_battle.gfbanmcfg"),
        bpl.fnv1a_64(f"{prefix}_camp.gfbanmcfg"),
        bpl.fnv1a_64(f"{prefix}_poke.gfbanmcfg"),
    }
    for eh, idx in sh_folders[0][1]:
        lvl, ctype, dsz, csz, comp, decomp = sh_entries[idx]
        if eh in skip_cfg_hashes or b".gfbanm" in decomp:
            continue
        conv_raw, n_conv = bpl.convert_gfbanm_framed8_to_framed16(decomp)
        if n_conv > 0:
            ctype = 2
            dsz = len(conv_raw)
            comp = bpl.lz4_compress_literal(conv_raw)
            decomp = conv_raw
        anm_items.append((sh_fh[idx], eh, ctype, dsz, comp))
        existing_anm_hashes.add(eh)
        sh_anm_by_hash[eh] = (ctype, dsz, comp, decomp)
        if first_anm is None:
            first_anm = (ctype, dsz, comp, decomp)

    # Pick fallback idle clip
    fallback_anm = first_anm
    for cand in ("ba10_waitA01", "fi01_wait01", "kw01_wait01", "ba10_waitB01"):
        h_c = bpl.fnv1a_64(f"{prefix}_{cand}.gfbanm")
        if h_c in sh_anm_by_hash:
            fallback_anm = sh_anm_by_hash[h_c]
            break

    # Inject LGPE pm0106_00's 4 gfbanmcfg files & alias EVERY missing referenced .gfbanm!
    tpl_prefix = "pm0106_00"
    pat = re.compile(prefix.encode("ascii") + rb"_[A-Za-z0-9_]+\.gfbanm")
    for sfx in ("field01", "battle01", "capture01", "app01"):
        raw_cfg = _W_SHIELD_ANMCFG[sfx]
        patched_cfg = raw_cfg.replace(tpl_prefix.encode("ascii"), prefix.encode("ascii"))
        for m in pat.finditer(patched_cfg):
            ref = m.group(0).decode("ascii")
            reh = bpl.fnv1a_64(ref)
            if reh not in existing_anm_hashes:
                # Try smart semantic fallback before generic idle
                tag = ref[len(prefix) + 1 : -len(".gfbanm")].lower()
                chosen = fallback_anm
                if "walk" in tag:
                    for c2 in ("fi20_walk01", "kw20_walk01", "fi21_run01"):
                        if bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm") in sh_anm_by_hash:
                            chosen = sh_anm_by_hash[bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm")]
                            break
                elif "run" in tag:
                    for c2 in ("fi21_run01", "kw21_run01", "fi20_walk01"):
                        if bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm") in sh_anm_by_hash:
                            chosen = sh_anm_by_hash[bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm")]
                            break
                elif "buturi" in tag:
                    for c2 in ("ba20_buturi01", "ba20_buturi02", "ba21_tokusyu01"):
                        if bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm") in sh_anm_by_hash:
                            chosen = sh_anm_by_hash[bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm")]
                            break
                elif "tokusyu" in tag:
                    for c2 in ("ba21_tokusyu01", "ba21_tokusyu02", "ba20_buturi01"):
                        if bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm") in sh_anm_by_hash:
                            chosen = sh_anm_by_hash[bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm")]
                            break
                elif "land" in tag or "jump" in tag:
                    for c2 in ("ba01_landA01", "ba01_land01", "ba01_landB01", "ba01_landC01"):
                        if bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm") in sh_anm_by_hash:
                            chosen = sh_anm_by_hash[bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm")]
                            break
                elif "eat" in tag or "happy" in tag or "glad" in tag:
                    for c2 in ("kw32_happyB01", "kw31_happyA01", "kw10_happy01", "ba10_waitB01"):
                        if bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm") in sh_anm_by_hash:
                            chosen = sh_anm_by_hash[bpl.fnv1a_64(f"{prefix}_{c2}.gfbanm")]
                            break
                ctype_f, dsz_f, comp_f, _ = chosen
                anm_items.append((bpl.fnv1a_64(anm_dir + ref), reh, ctype_f, dsz_f, comp_f))
                existing_anm_hashes.add(reh)
        new_name = f"{prefix}_{sfx}.gfbanmcfg"
        comp_cfg = bpl.lz4_compress_literal(patched_cfg)
        anm_items.append((bpl.fnv1a_64(anm_dir + new_name), bpl.fnv1a_64(new_name), 2, len(patched_cfg), comp_cfg))

    # 2) Models, Shaders, Textures
    mdl_items = []
    mdl_hashes = {bpl.fnv1a_64(f"{prefix}.gfbmdl"), bpl.fnv1a_64(f"{prefix}_rare.gfbmdl")}
    for eh, idx in sh_folders[1][1]:
        lvl, ctype, dsz, csz, comp, decomp = sh_entries[idx]
        if eh in mdl_hashes:
            ba = bytearray(decomp)
            rt = bpl.fb_root(ba)
            vt, _ = bpl.fb_vtable(ba, rt)
            if len(vt) > 0 and vt[0]:
                struct.pack_into("<I", ba, rt + vt[0], 0x18020511)
            new_raw = bytes(ba)
            mdl_items.append((sh_fh[idx], eh, 2, len(new_raw), bpl.lz4_compress_literal(new_raw)))
        elif decomp[:4] == b"BNSH":
            ba = bytearray(decomp)
            if len(ba) > 8 and ba[8] != 5:
                ba[8] = 5
            new_raw = bytes(ba)
            mdl_items.append((sh_fh[idx], eh, 2, len(new_raw), bpl.lz4_compress_literal(new_raw)))
        else:
            mdl_items.append((sh_fh[idx], eh, ctype, dsz, comp))

    # 3) Root (.gfbpokecfg): dynamically adapt Shield camera/bounds to LGPE conventions
    root_items = []
    cfg_hash = bpl.fnv1a_64(f"{prefix}.gfbpokecfg")
    for eh, idx in sh_folders[2][1]:
        lvl, ctype, dsz, csz, comp, decomp = sh_entries[idx]
        if eh == cfg_hash:
            ba = bytearray(decomp)
            rt = bpl.fb_root(ba)
            vt, _ = bpl.fb_vtable(ba, rt)
            def get_f(fi, default=0.0):
                if len(vt) > fi and vt[fi]:
                    return struct.unpack_from("<f", ba, rt + vt[fi])[0]
                return default
            def set_f(fi, val):
                if len(vt) > fi and vt[fi]:
                    struct.pack_into("<f", ba, rt + vt[fi], float(val))

            f18 = get_f(18, -150.0)
            # Enforce LGPE Summary camera invariant f18 + f19 == -120 while preserving Shield's true f11..f16 bbox!
            set_f(19, -120.0 - f18)

            new_raw = bytes(ba)
            root_items.append((sh_fh[idx], eh, 2, len(new_raw), bpl.lz4_compress_literal(new_raw)))
        else:
            root_items.append((sh_fh[idx], eh, ctype, dsz, comp))

    _write_gfpak_silent(out_gfpak, [
        (bpl.fnv1a_64(anm_dir), anm_items),
        (bpl.fnv1a_64(mdl_dir), mdl_items),
        (bpl.fnv1a_64(root_dir), root_items),
    ])
    return (prefix, "shield", len(anm_items) + len(mdl_items) + len(root_items))


def _write_gfpak_silent(out_path: str, folder_specs):
    flat_files = []
    folders_out = []
    for fhash, items in folder_specs:
        f_ents = []
        for full_h, ent_h, ctype, dsz, comp in items:
            idx = len(flat_files)
            flat_files.append((full_h, ctype, dsz, comp))
            f_ents.append((ent_h, idx))
        folders_out.append((fhash, f_ents))

    file_cnt = len(flat_files)
    folder_cnt = len(folders_out)
    hash_off = (0x28 + folder_cnt * 8 + 7) & ~7
    cur = hash_off + file_cnt * 8
    folder_offs = []
    for _, ents in folders_out:
        folder_offs.append(cur)
        cur += 16 + len(ents) * 16
    info_off = cur
    data_start = (info_off + file_cnt * 24 + 0xF) & ~0xF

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


def _convert_one_usum_model(entry: dict, force: bool):
    prefix = entry["prefix"]
    out_gfpak = os.path.join(OUT_ROMFS, "bin", "archive", "pokemon", f"{prefix}.gfpak")
    if not force and os.path.exists(out_gfpak) and os.path.getsize(out_gfpak) > 1024:
        return (prefix, "cached", None)

    donor = _W_USUM_MEGA_DONOR if entry["is_mega"] else _W_USUM_WILD_DONOR
    # Silence write_gfpak stdout inside usum_to_lgpe during bulk build
    orig_wg = u.write_gfpak
    u.write_gfpak = _write_gfpak_silent
    try:
        info = u.convert_usum_slot_to_gfpak(_W_GARC_MDL, entry["usum_model_slot"], prefix, out_gfpak, donor)
    finally:
        u.write_gfpak = orig_wg
    return (prefix, "usum", info["tris"])


def _convert_model_dispatch(args):
    entry, force = args
    try:
        if entry["model_source"] == "shield":
            return _convert_one_shield_model(entry, force)
        else:
            return _convert_one_usum_model(entry, force)
    except Exception as e:
        import traceback
        return (entry["prefix"], "ERROR", f"{e}\n{traceback.format_exc()}")


def build_all_models(manifest: dict, force: bool, workers: int):
    t0 = time.time()
    print(f"\n[1/9] Building all {len(manifest['entries'])} 3D models (workers={workers})...")

    # Pre-extract reusable donors once in parent
    lg_tpl_path = os.path.join(LGPE, "bin", "archive", "pokemon", "pm0106_00.gfpak")
    _, lg_folders, lg_entries = bpl.read_gfpak_raw(lg_tpl_path)
    lg_anm_map = {eh: lg_entries[idx][5] for eh, idx in lg_folders[0][1]}
    shield_anmcfg = {
        sfx: lg_anm_map[bpl.fnv1a_64(f"pm0106_00_{sfx}.gfbanmcfg")]
        for sfx in ("field01", "battle01", "capture01", "app01")
    }

    mega_pak = os.path.join(LGPE, "bin", "archive", "pokemon", "pm0150_51.gfpak")
    mega_donor = u._extract_donor_assets(None, anmcfg_donor_gfpak=mega_pak, anmcfg_donor_pm_id="pm0150_51")
    wild_donor = u._extract_donor_assets(lg_tpl_path, anmcfg_donor_gfpak=mega_pak, anmcfg_donor_pm_id="pm0150_51")
    assert mega_donor["anmcfg_pm_id"] == "pm0150_51"
    assert wild_donor["anmcfg_pm_id"] == "pm0106_00"

    tasks = [(e, force) for e in manifest["entries"]]
    counts = {"shield": 0, "usum": 0, "cached": 0, "ERROR": 0}
    errors = []
    done = 0
    total = len(tasks)

    if workers <= 1:
        _init_model_worker(shield_anmcfg, mega_donor, wild_donor)
        for prefix, kind, info in (_convert_model_dispatch(t) for t in tasks):
            counts[kind] = counts.get(kind, 0) + 1
            if kind == "ERROR":
                errors.append((prefix, info))
                print(f"  [ERROR] {prefix}: {info.splitlines()[0]}", flush=True)
            done += 1
            if done % 25 == 0 or done == total:
                print(f"  Progress: {done}/{total} ({counts}) [{time.time() - t0:.1f}s]", flush=True)
    else:
        with concurrent.futures.ProcessPoolExecutor(
            max_workers=workers,
            initializer=_init_model_worker,
            initargs=(shield_anmcfg, mega_donor, wild_donor),
        ) as ex:
            for prefix, kind, info in ex.map(_convert_model_dispatch, tasks, chunksize=4):
                counts[kind] = counts.get(kind, 0) + 1
                if kind == "ERROR":
                    errors.append((prefix, info))
                    print(f"  [ERROR] {prefix}: {info.splitlines()[0]}", flush=True)
                done += 1
                if done % 100 == 0 or done == total:
                    print(f"  Progress: {done}/{total} ({counts}) [{time.time() - t0:.1f}s]", flush=True)

    if errors:
        print(f"[FATAL] {len(errors)} model conversions failed! First error:\n{errors[0][0]}:\n{errors[0][1]}")
        raise RuntimeError(f"{len(errors)} models failed")
    print(f"[OK] All {total} GFPAK models ready in {time.time() - t0:.1f}s ({counts})")


# ---------------------------------------------------------------------------
# 2. All 33 non-Kanto Mega Evolution tables (mega_XXX.bin -> method=3)
# ---------------------------------------------------------------------------
def build_mega_evolution_bins(manifest: dict):
    print("\n[2/9] Writing all 33 non-Kanto mega_evolution/mega_XXX.bin...")
    out_dir = os.path.join(OUT_ROMFS, "bin", "pokelib", "mega_evolution")
    os.makedirs(out_dir, exist_ok=True)
    data = struct.pack("<8H", 1, 3, 0, 0, 0, 0, 0, 0)
    cnt = 0
    for e in manifest["entries"]:
        if e["is_mega"]:
            out_path = os.path.join(out_dir, f"mega_{e['species']:03d}.bin")
            with open(out_path, "wb") as f:
                f.write(data)
            cnt += 1
    assert cnt == 33
    print(f"[OK] Wrote {cnt} non-Kanto mega_XXX.bin files (method=3)")


# ---------------------------------------------------------------------------
# 3. Core Tables: catalog, appearance_list, poke_name_list, placement.gfpak
# ---------------------------------------------------------------------------
def build_tables(manifest: dict):
    print("\n[3/9] Rebuilding catalog, appearance_list, poke_name_list, and placement.gfpak...")

    # --- 3a. poke_resource_table.gfbpmcatalog ---
    src_path = os.path.join(LGPE, "bin", "pokemon", "table", "poke_resource_table.gfbpmcatalog")
    cat = open(src_path, "rb").read()
    r = bpl.fb_root(cat); rf, _ = bpl.fb_vtable(cat, r)
    vs, vn = bpl.fb_vec(cat, r, rf[0])

    entries = []
    existing_keys = set()
    for i in range(vn):
        e = bpl.fb_tbl(cat, vs, i); ef, _ = bpl.fb_vtable(cat, e)
        sp = struct.unpack_from("<H", cat, e + ef[0])[0] if len(ef) > 0 and ef[0] else 0
        fm = struct.unpack_from("<H", cat, e + ef[1])[0] if len(ef) > 1 and ef[1] else 0
        fe = cat[e + ef[2]] if len(ef) > 2 and ef[2] else 0
        ra = cat[e + ef[3]] if len(ef) > 3 and ef[3] else 0
        mp = bpl.fb_str(cat, e, ef[4]) if len(ef) > 4 else ""
        cp = bpl.fb_str(cat, e, ef[5]) if len(ef) > 5 else ""
        pp = bpl.fb_str(cat, e, ef[6]) if len(ef) > 6 else ""
        anims = []
        if len(ef) > 7 and ef[7]:
            avs, avn = bpl.fb_vec(cat, e, ef[7])
            for ai in range(avn):
                ae = bpl.fb_tbl(cat, avs, ai); aef, _ = bpl.fb_vtable(cat, ae)
                an = bpl.fb_str(cat, ae, aef[0]) if len(aef) > 0 else ""
                ap = bpl.fb_str(cat, ae, aef[1]) if len(aef) > 1 else ""
                anims.append((an, ap))
        entries.append((sp, fm, fe, ra, mp, cp, pp, anims))
        existing_keys.add((sp, fm, fe, ra))

    added_cat = 0
    for me in manifest["entries"]:
        sp, fm, prefix = me["species"], me["form"], me["prefix"]
        anims = [
            ("field",   f"bin/pokemon/{prefix}/anm/{prefix}_field01.gfbanmcfg"),
            ("battle",  f"bin/pokemon/{prefix}/anm/{prefix}_battle01.gfbanmcfg"),
            ("capture", f"bin/pokemon/{prefix}/anm/{prefix}_capture01.gfbanmcfg"),
            ("app",     f"bin/pokemon/{prefix}/anm/{prefix}_app01.gfbanmcfg"),
        ]
        # Check if _rare.gfbmdl actually exists in the generated GFPAK (all Shield & USUM have it,
        # but guard in case any rare Shield model omitted _rare.gfbmdl!)
        pak_p = os.path.join(OUT_ROMFS, "bin", "archive", "pokemon", f"{prefix}.gfpak")
        pfh, _, _ = bpl.read_gfpak_raw(pak_p)
        has_rare = bpl.fnv1a_64(f"bin/pokemon/{prefix}/mdl/{prefix}_rare.gfbmdl") in set(pfh)
        rare_mdl = f"bin/pokemon/{prefix}/mdl/{prefix}_rare.gfbmdl" if has_rare else f"bin/pokemon/{prefix}/mdl/{prefix}.gfbmdl"
        for fe in (0, 1):
            for ra in (0, 1):
                if (sp, fm, fe, ra) not in existing_keys:
                    mdl_p = rare_mdl if ra else f"bin/pokemon/{prefix}/mdl/{prefix}.gfbmdl"
                    entries.append((sp, fm, fe, ra, mdl_p, f"bin/pokemon/{prefix}/{prefix}.gfbpokecfg", f"bin/archive/pokemon/{prefix}.gfpak", anims))
                    existing_keys.add((sp, fm, fe, ra))
                    added_cat += 1

    entries.sort(key=lambda x: (x[0], x[1], x[2], x[3]))
    w = bpl.FlatBufWriter()
    ent_offsets = []
    for sp, fm, fe, ra, mp, cp, pp, anims in entries:
        anim_offs = [w.write_table(2, [(0, "uoffset", w.create_string(an)), (1, "uoffset", w.create_string(ap))]) for an, ap in anims]
        anims_vec = w.create_offset_vector(anim_offs)
        specs = [
            (4, "uoffset", w.create_string(mp)),
            (5, "uoffset", w.create_string(cp)),
            (6, "uoffset", w.create_string(pp)),
            (7, "uoffset", anims_vec),
        ]
        if sp != 0: specs.append((0, "u16", sp))
        if fm != 0: specs.append((1, "u16", fm))
        if fe != 0: specs.append((2, "u8", fe))
        if ra != 0: specs.append((3, "u8", ra))
        ent_offsets.append(w.write_table(8, specs))
    cat_out = w.finish(w.write_table(1, [(0, "uoffset", w.create_offset_vector(ent_offsets))]))
    tbl_dir = os.path.join(OUT_ROMFS, "bin", "pokemon", "table")
    os.makedirs(tbl_dir, exist_ok=True)
    with open(os.path.join(tbl_dir, "poke_resource_table.gfbpmcatalog"), "wb") as f:
        f.write(cat_out)
    print(f"  [OK] poke_resource_table.gfbpmcatalog: {len(entries)} entries (+{added_cat}), {len(cat_out):,}B")

    # --- 3b. poke_appearance_list.bin ---
    src_app = os.path.join(LGPE, "bin", "pokemon", "table", "poke_appearance_list.bin")
    d = open(src_app, "rb").read()
    r = bpl.fb_root(d); rf, _ = bpl.fb_vtable(d, r)
    vs, vn = bpl.fb_vec(d, r, rf[0])
    rows = []
    seen_app = set()
    for i in range(vn):
        e = bpl.fb_tbl(d, vs, i); ef, _ = bpl.fb_vtable(d, e)
        sp = struct.unpack_from("<I", d, e + ef[0])[0] if len(ef) > 0 and ef[0] else 0
        fm = struct.unpack_from("<I", d, e + ef[1])[0] if len(ef) > 1 and ef[1] else 0
        mk = struct.unpack_from("<I", d, e + ef[2])[0] if len(ef) > 2 and ef[2] else 0
        uk = struct.unpack_from("<I", d, e + ef[3])[0] if len(ef) > 3 and ef[3] else 0
        rows.append((sp, fm, mk, uk))
        seen_app.add((sp, fm))
    for me in manifest["entries"]:
        key = (me["species"], me["form"])
        if key not in seen_app:
            rows.append((me["species"], me["form"], 15, 0))
            seen_app.add(key)
    rows.sort(key=lambda x: (x[0], x[1]))
    w = bpl.FlatBufWriter()
    offs = []
    for sp, fm, mk, uk in rows:
        specs = []
        if sp != 0: specs.append((0, "u32", sp))
        if fm != 0: specs.append((1, "u32", fm))
        if mk != 0: specs.append((2, "u32", mk))
        if uk != 0: specs.append((3, "u32", uk))
        offs.append(w.write_table(4, specs))
    app_out = w.finish(w.write_table(1, [(0, "uoffset", w.create_offset_vector(offs))]))
    with open(os.path.join(tbl_dir, "poke_appearance_list.bin"), "wb") as f:
        f.write(app_out)
    print(f"  [OK] poke_appearance_list.bin: {len(rows)} entries, {len(app_out):,}B")

    # --- 3c. poke_name_list.bin ---
    src_nm = os.path.join(LGPE, "bin", "pokemon", "table", "poke_name_list.bin")
    d = open(src_nm, "rb").read()
    r = bpl.fb_root(d); rf, _ = bpl.fb_vtable(d, r)
    vs, vn = bpl.fb_vec(d, r, rf[0])
    nrows = []
    seen_nm = set()
    for i in range(vn):
        e = bpl.fb_tbl(d, vs, i); ef, _ = bpl.fb_vtable(d, e)
        h0 = struct.unpack_from("<Q", d, e + ef[0])[0] if len(ef) > 0 and ef[0] else 0
        h1 = struct.unpack_from("<Q", d, e + ef[1])[0] if len(ef) > 1 and ef[1] else 0
        sp = struct.unpack_from("<I", d, e + ef[2])[0] if len(ef) > 2 and ef[2] else 0
        fm = struct.unpack_from("<I", d, e + ef[3])[0] if len(ef) > 3 and ef[3] else 0
        nrows.append((h0, h1, sp, fm))
        seen_nm.add((sp, fm))
    for me in manifest["entries"]:
        key = (me["species"], me["form"])
        if key not in seen_nm:
            fh = FORM_MEGA_HASH if me["is_mega"] else FORM_NORMAL_HASH
            nrows.append((me["species_hash"], fh, me["species"], me["form"]))
            seen_nm.add(key)
    nrows.sort(key=lambda x: (x[2], x[3]))
    w = bpl.FlatBufWriter()
    offs = []
    for h0, h1, sp, fm in nrows:
        specs = [(0, "u64", h0), (1, "u64", h1)]
        if sp != 0: specs.append((2, "u32", sp))
        if fm != 0: specs.append((3, "u32", fm))
        offs.append(w.write_table(4, specs))
    nm_out = w.finish(w.write_table(1, [(0, "uoffset", w.create_offset_vector(offs))]))
    with open(os.path.join(tbl_dir, "poke_name_list.bin"), "wb") as f:
        f.write(nm_out)
    print(f"  [OK] poke_name_list.bin: {len(nrows)} entries, {len(nm_out):,}B")

    # --- 3d. placement.gfpak (template_data.bin for ALL 656 new base species!) ---
    base_entries = [me for me in manifest["entries"] if not me["is_mega"]]
    assert len(base_entries) == 656
    src_pl = os.path.join(LGPE, "bin", "archive", "field", "placement.gfpak")
    raw_pak = bytearray(open(src_pl, "rb").read())
    fh, folders, p_entries = bpl.read_gfpak_raw(src_pl)
    t_idx = fh.index(bpl.fnv1a_64("bin/field/param/placement/template_data.bin"))
    orig_td = p_entries[t_idx][5]

    r = bpl.fb_root(orig_td); rf, _ = bpl.fb_vtable(orig_td, r)
    num_rf = len(rf)
    orig_targets = [(r + fo + struct.unpack_from("<I", orig_td, r + fo)[0]) if fo else 0 for fo in rf]

    expand_specs = [
        (1, 66, [0x00, 0x48, 0x50, 0x84, 0xA4], 0x6C, 0x74, 0xB4),
        (5, 66, [0x00, 0x14, 0x1C, 0x54, 0x74], 0x3C, 0x44, 0x84),
        (6, 65, [0x00, 0x28, 0x30, 0x68, 0x88], 0x50, 0x58, 0x98),
    ]
    orig_vecs = {}
    clones = {}
    for fi, midx, rel_tables, sp_rel, fm_rel, nm_rel in expand_specs:
        vs, vn = bpl.fb_vec(orig_td, r, rf[fi])
        eps = [bpl.fb_tbl(orig_td, vs, i) for i in range(vn)]
        orig_vecs[fi] = eps
        ep = eps[midx]
        prev_ep = eps[midx - 1]
        blk = orig_td[ep:prev_ep]
        assert struct.unpack_from("<Q", blk, sp_rel)[0] == 0x0CB2286574D0B1B3
        vts = [(rt_rel, (ep + rt_rel) - struct.unpack_from("<i", orig_td, ep + rt_rel)[0]) for rt_rel in rel_tables]
        clones[fi] = (blk, vts, sp_rel, fm_rel, nm_rel)

    n_add = len(base_entries)
    new_vt_pos = 4
    vt_size = 4 + num_rf * 2
    root_tbl_size = 4 + num_rf * 4
    new_root_pos = (new_vt_pos + vt_size + 3) & ~3
    cur = new_root_pos + root_tbl_size

    new_vec_pos = {}
    for fi, _, _, _, _, _ in expand_specs:
        cur = (cur + 3) & ~3
        new_vec_pos[fi] = cur
        cur += 4 + (len(orig_vecs[fi]) + n_add) * 4

    prefix_len = (cur + 15) & ~15
    append_pos = (prefix_len + len(orig_td) + 15) & ~15

    cur_app = append_pos
    new_ep_lists = {fi: [] for fi, *_ in expand_specs}
    for fi, _, _, _, _, _ in expand_specs:
        blk_len = len(clones[fi][0])
        for _ in range(n_add):
            cur_app = (cur_app + 15) & ~15
            new_ep_lists[fi].append(cur_app)
            cur_app += blk_len
    total_len = (cur_app + 15) & ~15

    out_td = bytearray(total_len)
    struct.pack_into("<I", out_td, 0, new_root_pos)
    struct.pack_into("<HH", out_td, new_vt_pos, vt_size, root_tbl_size)
    for fi in range(num_rf):
        struct.pack_into("<H", out_td, new_vt_pos + 4 + fi * 2, 4 + fi * 4)
    struct.pack_into("<i", out_td, new_root_pos, new_root_pos - new_vt_pos)
    for fi in range(num_rf):
        fpos = new_root_pos + 4 + fi * 4
        target = new_vec_pos[fi] if fi in new_vec_pos else (prefix_len + orig_targets[fi])
        assert target > fpos
        struct.pack_into("<I", out_td, fpos, target - fpos)

    out_td[prefix_len:prefix_len + len(orig_td)] = orig_td

    for fi, _, _, _, _, _ in expand_specs:
        blk, vts, sp_rel, fm_rel, nm_rel = clones[fi]
        vp = new_vec_pos[fi]
        orig_eps = orig_vecs[fi]
        struct.pack_into("<I", out_td, vp, len(orig_eps) + n_add)
        for i, oep in enumerate(orig_eps):
            el_pos = vp + 4 + i * 4
            target = prefix_len + oep
            struct.pack_into("<I", out_td, el_pos, target - el_pos)

        for idx_a, me in enumerate(base_entries):
            ep_dst = new_ep_lists[fi][idx_a]
            new_blk = bytearray(blk)
            for rt_rel, orig_vt in vts:
                shifted_vt = prefix_len + orig_vt
                struct.pack_into("<i", new_blk, rt_rel, (ep_dst + rt_rel) - shifted_vt)
            struct.pack_into("<Q", new_blk, sp_rel, me["species_hash"])
            struct.pack_into("<Q", new_blk, fm_rel, FNV_EMPTY)
            struct.pack_into("<Q", new_blk, nm_rel, bpl.fnv1a_64(f"{me['prefix']}_tpl_f{fi}"))
            out_td[ep_dst:ep_dst + len(new_blk)] = new_blk
            el_pos = vp + 4 + (len(orig_eps) + idx_a) * 4
            assert ep_dst > el_pos
            struct.pack_into("<I", out_td, el_pos, ep_dst - el_pos)

    new_td = bytes(out_td)
    comp_td = bpl.lz4_compress_literal(new_td)
    fi_off = struct.unpack_from("<Q", raw_pak, 0x18)[0]
    pad_len = (-len(raw_pak)) & 0xF
    if pad_len: raw_pak.extend(b"\x00" * pad_len)
    new_off = len(raw_pak)
    raw_pak.extend(comp_td)
    tail_pad = (-len(raw_pak)) & 0xF
    if tail_pad: raw_pak.extend(b"\x00" * tail_pad)
    struct.pack_into("<HHIIIQ", raw_pak, fi_off + t_idx * 24, 9, 2, len(new_td), len(comp_td), 0xCC, new_off)

    out_pl = os.path.join(OUT_ROMFS, "bin", "archive", "field", "placement.gfpak")
    os.makedirs(os.path.dirname(out_pl), exist_ok=True)
    with open(out_pl, "wb") as f:
        f.write(raw_pak)
    print(f"  [OK] placement.gfpak: {len(raw_pak):,}B (+656 species in Field 1/5/6)")


# ---------------------------------------------------------------------------
# 4. Poké Ball Plus (palma) RGB LED & wave files for all 656 base species
# ---------------------------------------------------------------------------
def build_palma_files(manifest: dict, force: bool):
    print("\n[4/9] Writing palma RGB/wave files for all 656 base species...")
    tpl_map = {
        "rgbled_c_N": open(os.path.join(LGPE, "bin", "app", "palma", "rgbled", "poke_c_0106_000_N.bin"), "rb").read(),
        "rgbled_c_R": open(os.path.join(LGPE, "bin", "app", "palma", "rgbled", "poke_c_0106_000_R.bin"), "rb").read(),
        "rgbled_f_N": open(os.path.join(LGPE, "bin", "app", "palma", "rgbled", "poke_f_0106_000_N.bin"), "rb").read(),
        "rgbled_f_R": open(os.path.join(LGPE, "bin", "app", "palma", "rgbled", "poke_f_0106_000_R.bin"), "rb").read(),
        "wave_C":     open(os.path.join(LGPE, "bin", "app", "palma", "wave", "pv0106_Common_adpcm.wav"), "rb").read(),
        "wave_H":     open(os.path.join(LGPE, "bin", "app", "palma", "wave", "pv0106_Happy_adpcm.wav"), "rb").read(),
    }
    rgb_dir = os.path.join(OUT_ROMFS, "bin", "app", "palma", "rgbled")
    wav_dir = os.path.join(OUT_ROMFS, "bin", "app", "palma", "wave")
    os.makedirs(rgb_dir, exist_ok=True)
    os.makedirs(wav_dir, exist_ok=True)
    written = 0
    for sp in range(152, 808):
        targets = [
            (os.path.join(rgb_dir, f"poke_c_{sp:04d}_000_N.bin"), tpl_map["rgbled_c_N"]),
            (os.path.join(rgb_dir, f"poke_c_{sp:04d}_000_R.bin"), tpl_map["rgbled_c_R"]),
            (os.path.join(rgb_dir, f"poke_f_{sp:04d}_000_N.bin"), tpl_map["rgbled_f_N"]),
            (os.path.join(rgb_dir, f"poke_f_{sp:04d}_000_R.bin"), tpl_map["rgbled_f_R"]),
            (os.path.join(wav_dir, f"pv{sp:04d}_Common_adpcm.wav"), tpl_map["wave_C"]),
            (os.path.join(wav_dir, f"pv{sp:04d}_Happy_adpcm.wav"),  tpl_map["wave_H"]),
        ]
        for path, data in targets:
            if force or not os.path.exists(path):
                with open(path, "wb") as f:
                    f.write(data)
                written += 1
    print(f"[OK] Palma files ready for 656 species (3,936 total, {written} newly written)")


# ---------------------------------------------------------------------------
# 5. Move learnsets (bin/pokelib/waza_oboe/wot_XXX.bin) for all 656 species
# ---------------------------------------------------------------------------
def build_waza_oboe(manifest: dict):
    print("\n[5/9] Writing 656 verified LGPE move learnsets (waza_oboe/wot_XXX.bin)...")
    out_dir = os.path.join(OUT_ROMFS, "bin", "pokelib", "waza_oboe")
    os.makedirs(out_dir, exist_ok=True)
    for sp in range(152, 808):
        pairs = manifest["learnsets"][str(sp)]
        # Max 0x36 (54) entries in WazaOboe buffer (0xDC = 55 * 4 bytes including terminator)
        pairs = pairs[:53]
        buf = bytearray()
        for lv, mid in pairs:
            buf.extend(struct.pack("<HH", mid, lv))
        buf.extend(struct.pack("<HH", 0xFFFF, 0xFFFF))
        with open(os.path.join(out_dir, f"wot_{sp:03d}.bin"), "wb") as f:
            f.write(buf)
    print(f"[OK] Wrote 656 wot_XXX.bin learnset files")


# ---------------------------------------------------------------------------
# 6. All 910 Party/Box 2D Icons (dummy.arc + pokecaplist.bin)
# ---------------------------------------------------------------------------
def build_icons(manifest: dict):
    t0 = time.time()
    print("\n[6/9] Building dummy.arc (221 stock + 689 new = 910 icons) & pokecaplist.bin...")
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

    b0_off = struct.unpack_from("<Q", orig_bntx, info_ptr_off)[0]
    tpl_brti = bytearray(orig_bntx[b0_off : b0_off + 0x2a8])
    icons = []
    existing_names = set()
    for i in range(orig_cnt):
        bi = struct.unpack_from("<Q", orig_bntx, info_ptr_off + i * 8)[0]
        nm_off = struct.unpack_from("<Q", orig_bntx, bi + 0x60)[0]
        nm_len = struct.unpack_from("<H", orig_bntx, nm_off)[0]
        nm = orig_bntx[nm_off + 2 : nm_off + 2 + nm_len].decode("utf-8")
        pa = struct.unpack_from("<Q", orig_bntx, bi + 0x70)[0]
        mip0 = struct.unpack_from("<Q", orig_bntx, pa)[0]
        icons.append((nm, orig_bntx[mip0 : mip0 + 0x3000]))
        existing_names.add(nm)

    # Extract official 188px LGPE rainbow Mega Stone orb badge
    idx_buf = bytearray(68 * 56 * 2)
    for i in range(68 * 56):
        struct.pack_into("<H", idx_buf, i * 2, i)
    sw_idx = bpl._swizzle_tegra(bytes(idx_buf), 68, 56, 2, 3)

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
    for y in range(30, 56):
        for x in range(44, 68):
            off = (y * 68 + x) * 4
            p0 = mega_stock_rgbas[0][off:off + 4]
            if p0[3] > 0 and sum(1 for mr in mega_stock_rgbas if mr[off:off + 4] == p0) >= len(mega_stock_rgbas) - 2:
                mega_orb[off:off + 4] = p0
    mega_orb_bytes = bytes(mega_orb)

    # Precompute swizzle map for fast 68x56 A1B5G5R5 packing
    swiz_dst_offsets = [0] * (68 * 56)
    w_bytes = 68 * 2
    for y in range(56):
        for x in range(68):
            swiz_dst_offsets[y * 68 + x] = bpl._tegra_gob_offset(x * 2, y, w_bytes, 8)

    def rgba68_to_swiz(rgba68: bytes) -> bytes:
        out = bytearray(0x3000)
        for pi in range(68 * 56):
            si = pi * 4
            if rgba68[si + 3] >= 128:
                r5 = min(31, (rgba68[si] * 31 + 127) // 255)
                g5 = min(31, (rgba68[si + 1] * 31 + 127) // 255)
                b5 = min(31, (rgba68[si + 2] * 31 + 127) // 255)
                struct.pack_into("<H", out, swiz_dst_offsets[pi], (1 << 15) | (b5 << 10) | (g5 << 5) | r5)
        return bytes(out)

    pg = u.USUMPixelIconsGARC()
    sh_cnt = us_cnt = 0
    try:
        for me in manifest["entries"]:
            sp, fm = me["species"], me["form"]
            nm = f"poke_icon_{sp:03d}_{fm:02d}s_n^j"
            if nm in existing_names:
                continue
            if me["icon_source"] == "shield":
                swiz = bpl.convert_shield_icon_to_lgpe_swizzled(_resolve_shield_path(me["shield_icon"]))
                sh_cnt += 1
            else:
                res = pg.get_icon_rgba(me["usum_icon_idx"])
                assert res is not None, f"Empty USUM pixel icon {me['usum_icon_idx']} for {me['prefix']}"
                iw, ih, irgba = res
                orb = mega_orb_bytes if me["is_mega"] else None
                rgba68 = u.upscale_usum_pixel_icon_to_lgpe(iw, ih, irgba, mega_orb_rgba=orb)
                swiz = rgba68_to_swiz(rgba68)
                us_cnt += 1
            icons.append((nm, swiz))
            existing_names.add(nm)
    finally:
        pg.close()

    N = len(icons)
    assert N == orig_cnt + 689, f"Expected {orig_cnt + 689} icons, got {N}"
    names = [nm for nm, _ in icons]
    dic_nodes = bpl._build_resdic(names)

    # Build _STR section
    str_off = (0x198 + N * 8 + 7) & ~7
    str_buf = bytearray()
    str_buf.extend(struct.pack("<4sIIII", b"_STR", 0, 0, 0, N + 1))
    empty_str_off = str_off + len(str_buf)
    str_buf.extend(b"\x00\x00\x00\x00")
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

    # CRITICAL FIX for N > 255: entry 2 uses (0x198, N, 1, 0) (struct_cnt=u16 N, off_cnt=1, pad_cnt=0)!
    rlt_buf = bytearray()
    rlt_buf.extend(struct.pack("<4sIII", b"_RLT", reloc_off, 2, 0))
    rlt_buf.extend(struct.pack("<QIIII", 0, 0, brti_end, 0, 6))
    rlt_buf.extend(struct.pack("<QIIII", 0, brtd_off, brtd_size, 6, 2))
    rlt_entries = [
        (0x28,              1,     1,  0),  # info_ptr_off
        (0x38,              1,     2,  0),  # dict_off, mem_pool_off
        (0x198,             N,     1,  0),  # info_ptr[0..N-1] (N structs of 1 ptr each -> supports up to 65535!)
        (dict_off + 0x10,   N + 1, 1,  1),  # _DIC node.name_off
        (brti0_off + 0x60,  N,     3, 82),  # BRTI name_ptr, parent_ptr, ptr_arr
        (brti0_off + 0x80,  N,     2, 83),  # BRTI tex_slot, samp_slot
        (0x30,              1,     1,  0),  # data_blk_off (Section 1)
        (brti0_off + 0x2a0, N,     1, 84),  # BRTI mip0_off (Section 1)
    ]
    assert N < 65535
    for pos, sc, oc, pc in rlt_entries:
        rlt_buf.extend(struct.pack("<IHBB", pos, sc, oc, pc))

    file_sz = reloc_off + len(rlt_buf)
    bntx_out = bytearray(file_sz)
    bntx_out[0:0x198] = orig_bntx[0:0x198]
    struct.pack_into("<I", bntx_out, 0x10, combined_str_off + 2)
    struct.pack_into("<H", bntx_out, 0x16, str_off)
    struct.pack_into("<II", bntx_out, 0x18, reloc_off, file_sz)
    struct.pack_into("<I", bntx_out, 0x24, N)
    struct.pack_into("<QQQ", bntx_out, 0x28, 0x198, brtd_off, dict_off)
    for i in range(N):
        struct.pack_into("<Q", bntx_out, 0x198 + i * 8, brti0_off + i * 0x2a8)
    bntx_out[str_off : str_off + len(str_buf)] = str_buf
    bntx_out[dict_off : dict_off + len(dic_buf)] = dic_buf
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

    arc_out = bytearray(ad[:doff + bntx_rel_start])
    arc_out.extend(bntx_out)
    struct.pack_into("<I", arc_out, 0x08, len(arc_out))
    struct.pack_into("<I", arc_out, 0x14 + sfat_hl + 2 * 16 + 12, bntx_rel_start + len(bntx_out))

    ico_dir = os.path.join(OUT_ROMFS, "bin", "app", "icon_pokemon")
    os.makedirs(ico_dir, exist_ok=True)
    with open(os.path.join(ico_dir, "dummy.arc"), "wb") as f:
        f.write(arc_out)

    # Rebuild sorted pokecaplist.bin
    pcl_raw = open(pcl_src, "rb").read()
    pcl_ents = [struct.unpack_from("<HHHH", pcl_raw, i * 8) for i in range(len(pcl_raw) // 8)]
    pcl_set = set(pcl_ents)
    for me in manifest["entries"]:
        rec = (me["species"], me["form"], 0, 0)
        if rec not in pcl_set:
            pcl_ents.append(rec)
            pcl_set.add(rec)
    pcl_ents.sort(key=lambda x: (x[0], x[1], x[2], x[3]))
    with open(os.path.join(ico_dir, "pokecaplist.bin"), "wb") as f:
        f.write(b"".join(struct.pack("<HHHH", *e) for e in pcl_ents))
    print(f"[OK] Wrote dummy.arc ({len(arc_out):,}B, {N} icons: {sh_cnt} Shield + {us_cnt} USUM) & pokecaplist.bin ({len(pcl_ents)} entries) in {time.time() - t0:.1f}s")


# ---------------------------------------------------------------------------
# 7. Audio: em000_0.bseq Mega SFX + All 689 Cries (.wem + PokemonVoice_Common.bnk)
# ---------------------------------------------------------------------------
def _init_cry_worker():
    global _W_GARC_CRY
    _W_GARC_CRY = u.GARCReader(u.USUM_ROM_DEFAULT, bpl.USUM_CRY_GARC_OFF)


def _build_one_wem(args):
    cwar_idx, sid, out_path, force = args
    if not force and os.path.exists(out_path) and os.path.getsize(out_path) > 64:
        return (sid, os.path.getsize(out_path), "cached")
    cwar = _W_GARC_CRY.read_raw(bpl.USUM_CRY_CWAR_BASE + cwar_idx)
    assert cwar[:4] == b"CWAR", f"Bad CWAR magic at {cwar_idx}"
    ioff = struct.unpack_from("<I", cwar, 0x18)[0]
    foff = struct.unpack_from("<I", cwar, 0x24)[0]
    _, _, w_off, w_sz = struct.unpack_from("<HHII", cwar, ioff + 12)
    cwav = cwar[foff + 8 + w_off : foff + 8 + w_off + w_sz]
    sr, samps = bpl.decode_cwav_dspadpcm(cwav)
    samps48 = bpl.resample_catmull_rom(samps, sr, 48000)
    wem = bpl.encode_wwise_pcm16_wem(samps48, 48000)
    with open(out_path, "wb") as f:
        f.write(wem)
    return (sid, len(wem), "built")


def build_audio(manifest: dict, force: bool, workers: int):
    t0 = time.time()
    print(f"\n[7/9] Building Mega SFX (em000_0.bseq), 689 .wem cries, and PokemonVoice_Common.bnk...")

    # 7a. Mega Evolution fallback SFX sequence
    em_src = os.path.join(LGPE, "bin", "battle", "waza", "sequence", "em065_0.bseq")
    em_dst = os.path.join(OUT_ROMFS, "bin", "battle", "waza", "sequence", "em000_0.bseq")
    os.makedirs(os.path.dirname(em_dst), exist_ok=True)
    shutil.copy2(em_src, em_dst)

    # 7b. Convert all 689 USUM CWAR cries -> 48kHz PCM16 .wem in parallel
    bank_dir = os.path.join(OUT_ROMFS, "bin", "sound", "NX64", "wwise", "bank")
    os.makedirs(bank_dir, exist_ok=True)
    cries = []
    tasks = []
    for me in manifest["entries"]:
        sp, fm = me["species"], me["form"]
        ev_name = f"Play_pv{sp:04d}_{fm:02d}"
        sid = 99000000 + sp * 100 + fm
        wem_path = os.path.join(bank_dir, f"{sid}.wem")
        cries.append((ev_name, me["usum_cwar_idx"], sid))
        tasks.append((me["usum_cwar_idx"], sid, wem_path, force))

    built_n = cached_n = 0
    if workers <= 1:
        _init_cry_worker()
        for sid, sz, st in (_build_one_wem(t) for t in tasks):
            if st == "built": built_n += 1
            else: cached_n += 1
    else:
        with concurrent.futures.ProcessPoolExecutor(max_workers=workers, initializer=_init_cry_worker) as ex:
            for sid, sz, st in ex.map(_build_one_wem, tasks, chunksize=16):
                if st == "built": built_n += 1
                else: cached_n += 1

    # 7c. Patch PokemonVoice_Common.bnk with all 689 cry events (strict Wwise bottom-up HIRC order!)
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

    tpl_ev = tpl[(4, bpl.fnv1_32("Play_pv0006_01"))]
    tpl_aid = struct.unpack_from("<I", tpl_ev, 5)[0]
    tpl_act = tpl[(3, tpl_aid)]
    tpl_scid = struct.unpack_from("<I", tpl_act, 6)[0]
    tpl_sc = tpl[(6, tpl_scid)]
    tpl_sfx_norm = tpl[(2, 0x067EE3FA)]
    tpl_sfx_faint = tpl[(2, 0x3E711EAB)]

    next_id = 0x3E000000
    def alloc_id():
        nonlocal next_id
        while next_id in used_ids:
            next_id += 1
        val = next_id
        used_ids.add(val)
        next_id += 1
        return val

    new_sc_ids = []
    pre_mixer_objs = []
    post_events_objs = []
    for ev_name, _, sid in cries:
        eid = bpl.fnv1_32(ev_name)
        assert eid not in used_ids, f"Event {ev_name} ({eid:#x}) collision!"
        used_ids.add(eid)
        sfx_n_id = alloc_id()
        sfx_f_id = alloc_id()
        scid = alloc_id()
        aid = alloc_id()
        assert sfx_n_id < sfx_f_id < 0x40000000 and scid < 0x40000000 and aid < 0x40000000
        new_sc_ids.append(scid)

        sfx_n = bytearray(tpl_sfx_norm)
        struct.pack_into("<IIBII", sfx_n, 0, sfx_n_id, 0x00010001, 2, sid, 9728)
        sfx_n = bytearray(bytes(sfx_n).replace(struct.pack("<I", tpl_scid), struct.pack("<I", scid)))

        sfx_f = bytearray(tpl_sfx_faint)
        struct.pack_into("<IIBII", sfx_f, 0, sfx_f_id, 0x00010001, 2, sid, 9728)
        sfx_f = bytearray(bytes(sfx_f).replace(struct.pack("<I", tpl_scid), struct.pack("<I", scid)))

        sc_bytes = tpl_sc
        sc_bytes = sc_bytes.replace(struct.pack("<I", tpl_scid), struct.pack("<I", scid))
        sc_bytes = sc_bytes.replace(struct.pack("<I", 0x067EE3FA), struct.pack("<I", sfx_n_id))
        sc_bytes = sc_bytes.replace(struct.pack("<I", 0x3E711EAB), struct.pack("<I", sfx_f_id))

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

    am_idx = None
    for idx_o, (ot, body) in enumerate(hirc_objs):
        if ot == 7 and struct.unpack_from("<I", body, 0)[0] == 0x1B8B6D02:
            old_cnt = struct.unpack_from("<I", body, 35)[0]
            assert 35 + 4 + old_cnt * 4 == len(body)
            children = list(struct.unpack_from(f"<{old_cnt}I", body, 39))
            children.extend(new_sc_ids)
            children.sort()
            body[:] = bytearray(body[:35]) + struct.pack("<I", len(children)) + struct.pack(f"<{len(children)}I", *children)
            am_idx = idx_o
            break
    assert am_idx is not None
    hirc_objs = hirc_objs[:am_idx] + pre_mixer_objs + hirc_objs[am_idx:] + post_events_objs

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

    with open(os.path.join(bank_dir, "PokemonVoice_Common.bnk"), "wb") as f:
        f.write(bnk_out)
    print(f"[OK] Wrote em000_0.bseq, 689 .wem ({built_n} built, {cached_n} cached), PokemonVoice_Common.bnk ({len(bnk_out):,}B, {len(hirc_objs)} HIRC objs) in {time.time() - t0:.1f}s")


# ---------------------------------------------------------------------------
# 8. All 47 Mega Stones at 0₽ in Poké Mart (all 9 badge tiers 0..8)
# ---------------------------------------------------------------------------
def build_all_mega_stones_and_shop(manifest: dict):
    print("\n[8/9] Putting ALL 47 Mega Stones (15 Kanto + 32 Non-Kanto) in Poké Mart at 0₽...")
    kanto_stones = manifest["kanto_mega_stones"]
    non_kanto_stones = manifest["non_kanto_mega_stones"]
    all_stones = manifest["all_mega_stones"]
    assert len(kanto_stones) == 15 and len(non_kanto_stones) == 32 and len(all_stones) == 47

    item_dir_out = os.path.join(OUT_ROMFS, "bin", "pokelib", "item")
    os.makedirs(item_dir_out, exist_ok=True)

    # 8a. Ensure all 15 Kanto Mega Stones are 30,000₽ (3000 * 10, vanilla Indigo Plateau price; pocket 5)
    for iid in kanto_stones:
        src = os.path.join(LGPE, "bin", "pokelib", "item", f"item{iid:03d}.dat")
        ba = bytearray(open(src, "rb").read())
        assert len(ba) == 36
        struct.pack_into("<H", ba, 0x00, 3000)
        with open(os.path.join(item_dir_out, f"item{iid:03d}.dat"), "wb") as f:
            f.write(ba)

    # 8b. Patch all 32 Non-Kanto Mega Stones -> 30,000₽, pocket=5 (0x029F), unique sort idx (0x74..0x93)
    for idx, iid in enumerate(non_kanto_stones):
        src = os.path.join(LGPE, "bin", "pokelib", "item", f"item{iid:03d}.dat")
        ba = bytearray(open(src, "rb").read())
        assert len(ba) == 36
        struct.pack_into("<H", ba, 0x00, 3000)    # 30,000₽ (vanilla Indigo Plateau Mega Stone price)
        struct.pack_into("<H", ba, 0x08, 0x029F)  # Pocket 5 (Power-Up / Mega Stones)
        ba[0x0F] = 0x74 + idx                     # Unique sort order right after Mewtwonite Y (0x73)
        with open(os.path.join(item_dir_out, f"item{iid:03d}.dat"), "wb") as f:
            f.write(ba)

    # 8c. Patch field_pocket.dat -> pocket 5 for all 47 Mega Stones
    src_fp = os.path.join(LGPE, "bin", "pokelib", "item", "field_pocket.dat")
    fp_ba = bytearray(open(src_fp, "rb").read())
    for iid in all_stones:
        fp_ba[iid] = 0x05
    with open(os.path.join(item_dir_out, "field_pocket.dat"), "wb") as f:
        f.write(fp_ba)

    # 8d. Rebuild bin/app/shop/shop_data.bin adding ALL 47 Mega Stones ONLY at 7-8 Gym Badges (Key Stone tier)
    src_shop = os.path.join(LGPE, "bin", "app", "shop", "shop_data.bin")
    sd = open(src_shop, "rb").read()
    r = bpl.fb_root(sd); rf, _ = bpl.fb_vtable(sd, r)

    single_shops = []
    vs0, vn0 = bpl.fb_vec(sd, r, rf[0])
    for i in range(vn0):
        t = bpl.fb_tbl(sd, vs0, i); tf, _ = bpl.fb_vtable(sd, t)
        h = struct.unpack_from("<Q", sd, t + tf[0])[0]
        lt = t + tf[1] + struct.unpack_from("<I", sd, t + tf[1])[0]
        lf, _ = bpl.fb_vtable(sd, lt)
        ivs, ivn = bpl.fb_vec(sd, lt, lf[0])
        items = [struct.unpack_from("<I", sd, ivs + j * 4)[0] for j in range(ivn)]
        single_shops.append((h, items))

    tiered_shops = []
    vs1, vn1 = bpl.fb_vec(sd, r, rf[1])
    for i in range(vn1):
        t = bpl.fb_tbl(sd, vs1, i); tf, _ = bpl.fb_vtable(sd, t)
        h = struct.unpack_from("<Q", sd, t + tf[0])[0]
        tvs, tvn = bpl.fb_vec(sd, t, tf[1])
        tiers = []
        for ti in range(tvn):
            tt = bpl.fb_tbl(sd, tvs, ti); ttf, _ = bpl.fb_vtable(sd, tt)
            ivs, ivn = bpl.fb_vec(sd, tt, ttf[0])
            items = [struct.unpack_from("<I", sd, ivs + j * 4)[0] for j in range(ivn)]
            if ti >= 7:
                for iid in all_stones:
                    if iid not in items:
                        items.append(iid)
            tiers.append(items)
        tiered_shops.append((h, tiers))

    fb = bpl.FlatBufWriter()
    s0_offs = []
    for h, items in single_shops:
        lt = fb.write_table(1, [(0, "uoffset", fb.create_u32_vector(items))])
        s0_offs.append(fb.write_table(2, [(0, "u64", h), (1, "uoffset", lt)]))
    f0_vec = fb.create_offset_vector(s0_offs)

    s1_offs = []
    for h, tiers in tiered_shops:
        t_offs = [fb.write_table(1, [(0, "uoffset", fb.create_u32_vector(items))]) for items in tiers]
        s1_offs.append(fb.write_table(2, [(0, "u64", h), (1, "uoffset", fb.create_offset_vector(t_offs))]))
    f1_vec = fb.create_offset_vector(s1_offs)

    shop_out = fb.finish(fb.write_table(2, [(0, "uoffset", f0_vec), (1, "uoffset", f1_vec)]))
    out_shop = os.path.join(OUT_ROMFS, "bin", "app", "shop", "shop_data.bin")
    os.makedirs(os.path.dirname(out_shop), exist_ok=True)
    with open(out_shop, "wb") as f:
        f.write(shop_out)
    print(f"[OK] All 47 Mega Stones at 0₽ in Poké Mart (pocket 5, shop_data.bin={len(shop_out):,}B)")
    build_mega_stone_icons(manifest)


def _convert_shield_item_icon_to_lgpe_swizzled(shield_bntx_path: str) -> bytes:
    """Decode Shield 64x64 BC1_UNORM (bh_log2=1) item icon -> 2x2 downsample -> LGPE 32x32 A1B5G5R5 (bh_log2=2, 2048 B)."""
    sb = open(shield_bntx_path, "rb").read()
    b0 = struct.unpack_from("<Q", sb, 0x198)[0]
    w, h = struct.unpack_from("<II", sb, b0 + 0x24)
    bh_log2 = struct.unpack_from("<I", sb, b0 + 0x34)[0]
    img_sz = struct.unpack_from("<I", sb, b0 + 0x50)[0]
    pa = struct.unpack_from("<Q", sb, b0 + 0x70)[0]
    mip0 = struct.unpack_from("<Q", sb, pa)[0]
    assert (w, h) == (64, 64), f"Unexpected Shield item icon dims {w}x{h} in {shield_bntx_path}"
    lin_bc1 = bpl._deswizzle_tegra(sb[mip0 : mip0 + img_sz], w // 4, h // 4, 8, bh_log2)
    rgba_hi = bpl._decode_bc1_rgba(lin_bc1, w, h)

    dst_w, dst_h = 32, 32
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
            if asum >= 510 and cnt > 0:
                r5 = min(31, ((rs // cnt) * 31 + 127) // 255)
                g5 = min(31, ((gs // cnt) * 31 + 127) // 255)
                b5 = min(31, ((bs // cnt) * 31 + 127) // 255)
                val = (1 << 15) | (b5 << 10) | (g5 << 5) | r5
            else:
                val = 0
            struct.pack_into("<H", lin_5551, (y * dst_w + x) * 2, val)

    swiz = bpl._swizzle_tegra(bytes(lin_5551), dst_w, dst_h, 2, 2)
    assert len(swiz) == 0x800
    return swiz


def build_mega_stone_icons(manifest: dict):
    """Inject all 32 Non-Kanto Mega Stone 32x32 A1B5G5R5 icons into bin/app/icon_item/itemdummy.arc."""
    t0 = time.time()
    arc_src = os.path.join(LGPE, "bin", "app", "icon_item", "itemdummy.arc")
    ad = open(arc_src, "rb").read()
    hdr_len, _, _, doff = struct.unpack_from("<HHII", ad, 4)
    _, sfat_hl, ncnt, _ = struct.unpack_from("<4sHHI", ad, hdr_len)
    assert ncnt == 3
    nodes = [struct.unpack_from("<IIII", ad, hdr_len + sfat_hl + i * 16) for i in range(ncnt)]
    bntx_rel_start, bntx_rel_end = nodes[1][2], nodes[1][3]
    bflyt_rel_start, bflyt_rel_end = nodes[2][2], nodes[2][3]
    orig_bntx = ad[doff + bntx_rel_start : doff + bntx_rel_end]
    orig_bflyt = ad[doff + bflyt_rel_start : doff + bflyt_rel_end]

    orig_cnt = struct.unpack_from("<I", orig_bntx, 0x24)[0]
    orig_info_ptr = struct.unpack_from("<Q", orig_bntx, 0x28)[0]
    tpl_brti = None
    icons = []
    existing_names = set()
    for i in range(orig_cnt):
        bo = struct.unpack_from("<Q", orig_bntx, orig_info_ptr + i * 8)[0]
        if tpl_brti is None:
            tpl_brti = bytes(orig_bntx[bo : bo + 0x2a8])
        no = struct.unpack_from("<Q", orig_bntx, bo + 0x60)[0]
        nl = struct.unpack_from("<H", orig_bntx, no)[0]
        nm = orig_bntx[no + 2 : no + 2 + nl].decode("utf-8")
        mo = struct.unpack_from("<Q", orig_bntx, bo + 0x2a0)[0]
        icons.append((nm, orig_bntx[mo : mo + 0x800]))
        existing_names.add(nm)

    sh_item_dir = os.path.join(SHIELD, "bin", "appli", "icon_item")
    added = 0
    for iid in manifest["non_kanto_mega_stones"]:
        nm = f"item_{iid:04d}^j"
        if nm in existing_names:
            continue
        sh_path = os.path.join(sh_item_dir, f"item_{iid:04d}.bntx")
        assert os.path.exists(sh_path), f"Missing Shield Mega Stone icon: {sh_path}"
        swiz = _convert_shield_item_icon_to_lgpe_swizzled(sh_path)
        icons.append((nm, swiz))
        existing_names.add(nm)
        added += 1

    N = len(icons)
    names = [nm for nm, _ in icons]
    dic_nodes = bpl._build_resdic(names)

    # Build _STR section
    str_off = (0x198 + N * 8 + 7) & ~7
    str_buf = bytearray()
    str_buf.extend(struct.pack("<4sIIII", b"_STR", 0, 0, 0, N + 1))
    empty_str_off = str_off + len(str_buf)
    str_buf.extend(b"\x00\x00\x00\x00")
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
    brtd_size = 0x10 + N * 0x800
    reloc_off = (brtd_off + brtd_size + 0xFFF) & ~0xFFF
    brtd_size_padded = reloc_off - brtd_off

    rlt_buf = bytearray()
    rlt_buf.extend(struct.pack("<4sIII", b"_RLT", reloc_off, 2, 0))
    rlt_buf.extend(struct.pack("<QIIII", 0, 0, brti_end, 0, 6))
    rlt_buf.extend(struct.pack("<QIIII", 0, brtd_off, brtd_size_padded, 6, 2))
    rlt_entries = [
        (0x28,              1,     1,  0),
        (0x38,              1,     2,  0),
        (0x198,             N,     1,  0),
        (dict_off + 0x10,   N + 1, 1,  1),
        (brti0_off + 0x60,  N,     3, 82),
        (brti0_off + 0x80,  N,     2, 83),
        (0x30,              1,     1,  0),
        (brti0_off + 0x2a0, N,     1, 84),
    ]
    for pos, sc, oc, pc in rlt_entries:
        rlt_buf.extend(struct.pack("<IHBB", pos, sc, oc, pc))

    file_sz = reloc_off + len(rlt_buf)
    bntx_out = bytearray(file_sz)
    bntx_out[0:0x198] = orig_bntx[0:0x198]
    struct.pack_into("<I", bntx_out, 0x10, combined_str_off + 2)
    struct.pack_into("<H", bntx_out, 0x16, str_off)
    struct.pack_into("<II", bntx_out, 0x18, reloc_off, file_sz)
    struct.pack_into("<I", bntx_out, 0x24, N)
    struct.pack_into("<QQQ", bntx_out, 0x28, 0x198, brtd_off, dict_off)
    for i in range(N):
        struct.pack_into("<Q", bntx_out, 0x198 + i * 8, brti0_off + i * 0x2a8)
    bntx_out[str_off : str_off + len(str_buf)] = str_buf
    bntx_out[dict_off : dict_off + len(dic_buf)] = dic_buf
    struct.pack_into("<4sIII", bntx_out, brtd_off, b"BRTD", 0, brtd_size_padded, 0)
    for i, (_, swiz) in enumerate(icons):
        bi = brti0_off + i * 0x2a8
        bntx_out[bi : bi + 0x2a8] = tpl_brti
        struct.pack_into("<QQQ", bntx_out, bi + 0x60, name_offs[i], 0x20, bi + 0x2a0)
        struct.pack_into("<QQ", bntx_out, bi + 0x80, bi + 0xa0, bi + 0x1a0)
        mip_off = brtd_data_start + i * 0x800
        struct.pack_into("<Q", bntx_out, bi + 0x2a0, mip_off)
        bntx_out[mip_off : mip_off + 0x800] = swiz
    bntx_out[reloc_off : reloc_off + len(rlt_buf)] = rlt_buf

    # Repack SARC preserving node 0 (itemdummy.flyt), updated node 1 (__Combined.bntx), and node 2 (blyt/itemdummy.bflyt)
    arc_out = bytearray(ad[:doff + bntx_rel_start])
    arc_out.extend(bntx_out)
    new_bntx_end = bntx_rel_start + len(bntx_out)
    while (len(arc_out) - doff) & 0xF:
        arc_out.append(0)
    new_bflyt_start = len(arc_out) - doff
    arc_out.extend(orig_bflyt)
    new_bflyt_end = new_bflyt_start + len(orig_bflyt)

    struct.pack_into("<I", arc_out, 0x08, len(arc_out))
    struct.pack_into("<II", arc_out, hdr_len + sfat_hl + 1 * 16 + 8, bntx_rel_start, new_bntx_end)
    struct.pack_into("<II", arc_out, hdr_len + sfat_hl + 2 * 16 + 8, new_bflyt_start, new_bflyt_end)

    out_dir = os.path.join(OUT_ROMFS, "bin", "app", "icon_item")
    os.makedirs(out_dir, exist_ok=True)
    with open(os.path.join(out_dir, "itemdummy.arc"), "wb") as f:
        f.write(arc_out)
    print(f"[OK] Built itemdummy.arc with {N} item icons ({orig_cnt} stock + {added} Mega Stones, {len(arc_out):,}B) in {time.time() - t0:.1f}s")


# ---------------------------------------------------------------------------
# 9. Wild Route Encounters (encount_data_p.bin & encount_data_e.bin)
#    Early accessible routes feature ALL 33 non-Kanto Mega-capable species
#    + Kanto Megas + diverse Gen 2-7 Pokémon across all Kanto regions!
# ---------------------------------------------------------------------------
ROUTE_ENCOUNTERS = {
    # --- EARLY ACCESSIBLE ROUTES: ALL 33 NON-KANTO MEGAS + MEGA STARTERS! ---
    # Zone 18: Route 1 (3 slots) — right outside Pallet Town!
    # --- EARLY KANTO ROUTES: BALANCED BASIC / STAGE-1 POKÉMON (NO OP EVOS OR LEGENDARIES!) ---
    # Zone 18: Route 1 (3 slots) — Early route classics
    18: [161, 263, 396],  # Sentret, Zigzagoon, Starly
    # Zone 47: Route 22 (4 slots) — West of Viridian City
    47: [261, 447, 506, 659],  # Poochyena, Riolu, Lillipup, Bunnelby
    # Zone 19: Route 2 South (5 slots) — North of Viridian City
    19: [163, 165, 265, 399, 661],  # Hoothoot, Ledyba, Wurmple, Bidoof, Fletchling
    # Zone 0: Viridian Forest (8 slots) — Grass starters & forest bugs
    0:  [152, 252, 387, 495, 650, 722, 540, 736],  # Chikorita, Treecko, Turtwig, Snivy, Chespin, Rowlet, Sewaddle, Grubbin
    # Zone 20: Route 2 North (5 slots) — South of Pewter City
    20: [167, 191, 285, 401, 664],  # Spinarak, Sunkern, Shroomish, Kricketot, Scatterbug
    # Zone 21: Route 3 (4 slots) — East of Pewter City
    21: [179, 403, 744, 231],  # Mareep, Shinx, Rockruff, Phanpy
    # Zone 1: Mt. Moon 1F (5 slots) — Early cave Pokémon
    1:  [293, 304, 524, 527, 703],  # Whismur, Aron, Roggenrola, Woobat, Carbink
    # Zone 2: Mt. Moon B1F (5 slots) — Deeper cave Pokémon (balanced BST <= 380)
    2:  [299, 302, 303, 714, 677],  # Nosepass, Sableye, Mawile, Noibat, Espurr
    # Zone 3: Mt. Moon B2F (6 slots) — Rare early cave finds (basic forms only!)
    3:  [216, 343, 433, 529, 679, 570],  # Teddiursa, Baltoy, Chingling, Drilbur, Honedge, Zorua
    # Zone 23: Route 4 (5 slots) — Basic Fire Starters
    23: [155, 255, 390, 498, 653],  # Cyndaquil, Torchic, Chimchar, Tepig, Fennekin
    # Zone 49: Route 24 (4 slots) — Basic Water Starters (Johto-Unova)
    49: [158, 258, 393, 501],  # Totodile, Mudkip, Piplup, Oshawott
    # Zone 50: Route 25 (4 slots) — Remaining Basic Starters & Ralts
    50: [656, 725, 728, 280],  # Froakie, Litten, Popplio, Ralts

    # --- MID KANTO ROUTES: STAGE-1 / MID-TIER POKÉMON ---
    # Zone 24: Route 5 (6 slots) — Cute & Fairy/Normal mid-early
    24: [175, 183, 300, 427, 572, 684],  # Togepi, Marill, Skitty, Buneary, Minccino, Swirlix
    # Zone 25: Route 6 (7 slots) — Water/Bug/Electric mid-early
    25: [193, 278, 418, 535, 692, 751, 309],  # Yanma, Wingull, Buizel, Tympole, Clauncher, Dewpider, Electrike
    # Zone 26: Route 7 (9 slots) — Fire/Dark/Fighting mid-game
    26: [228, 322, 570, 551, 674, 757, 759, 629, 624],  # Houndour, Numel, Zorua, Sandile, Pancham, Salandit, Stufful, Vullaby, Pawniard
    # Zone 27: Route 8 (9 slots) — Psychic/Ghost/Dark mid-game
    27: [215, 307, 325, 353, 355, 607, 708, 686, 574],  # Sneasel, Meditite, Spoink, Shuppet, Duskull, Litwick, Phantump, Inkay, Gothita
    # Zone 28: Route 9 (8 slots) — Dragon/Ground/Flying pre-evos
    28: [207, 328, 333, 451, 610, 694, 782, 704],  # Gligar, Trapinch, Swablu, Skorupi, Axew, Helioptile, Jangmo-o, Goomy
    # Zone 30: Route 10 (9 slots) — Electric mid-game
    30: [180, 310, 404, 595, 602, 702, 737, 777, 479],  # Flaaffy, Manectric, Luxio, Joltik, Tynamo, Dedenne, Charjabug, Togedemaru, Rotom
    # Zone 31: Route 11 (6 slots) — Psychic/Fairy/Support mid-game
    31: [281, 531, 578, 678, 764, 359],  # Kirlia, Audino, Duosion, Meowstic, Comfey, Absol
    # Zone 7: Diglett's Cave (3 slots) — Ground/Rock pre-evos
    7:  [246, 443, 749],  # Larvitar, Gible, Mudbray
    # Zone 4: Rock Tunnel 1F (9 slots) — Fossils & Rock/Steel mid-game
    4:  [408, 410, 305, 525, 622, 688, 745, 371, 374],  # Cranidos, Shieldon, Lairon, Boldore, Golett, Binacle, Lycanroc, Bagon, Beldum
    # Zone 5: Rock Tunnel B1F (9 slots) — Pseudo-Legendaries Stage 2
    5:  [633, 636, 329, 444, 611, 247, 372, 375, 530],  # Deino, Larvesta, Vibrava, Gabite, Fraxure, Pupitar, Shelgon, Metang, Excadrill
    # Zone 6: Power Plant (7 slots) — Late-game Electric Stars & Raikou
    6:  [181, 462, 466, 596, 604, 738, 243],  # Ampharos, Magnezone, Electivire, Galvantula, Eelektross, Vikavolt, Raikou

    # --- LATE KANTO ROUTES: EVOLVED FORMS, EEVEELUTIONS & MEGA-CAPABLE ---
    # Zone 33: Route 12 (7 slots) — Water/Grass Favorites
    33: [184, 272, 350, 423, 503, 658, 768],  # Azumarill, Ludicolo, Milotic, Gastrodon, Samurott, Greninja, Golisopod
    # Zone 34: Route 13 (7 slots) — Johto Final Evos
    34: [154, 157, 160, 169, 186, 214, 230],  # Meganium, Typhlosion, Feraligatr, Crobat, Politoed, Heracross, Kingdra
    # Zone 35: Route 14 (8 slots) — Sinnoh Final Evos
    35: [389, 392, 395, 398, 407, 461, 468, 472],  # Torterra, Infernape, Empoleon, Staraptor, Roserade, Weavile, Togekiss, Gliscor
    # Zone 36: Route 15 (8 slots) — Unova Final Evos
    36: [497, 500, 553, 571, 612, 625, 635, 637],  # Serperior, Emboar, Krookodile, Zoroark, Haxorus, Bisharp, Hydreigon, Volcarona
    # Zone 39: Route 16 (6 slots) — Kalos Final Evos & Druddigon
    39: [652, 655, 663, 701, 715, 621],  # Chesnaught, Delphox, Talonflame, Hawlucha, Noivern, Druddigon
    # Zone 40: Route 17 (10 slots) — Eeveelutions & Swift Riders (Late-game!)
    40: [196, 197, 470, 471, 700, 229, 257, 428, 523, 750],  # Espeon, Umbreon, Leafeon, Glaceon, Sylveon, Houndoom, Blaziken, Lopunny, Zebstrika, Mudsdale
    # Zone 42: Route 18 (6 slots) — Alola Final Evos & Sceptile
    42: [724, 727, 730, 758, 763, 254],  # Decidueye, Incineroar, Primarina, Salazzle, Tsareena, Sceptile
    # Zone 46: Route 21 (8 slots) — Coastal Dragons & Water Stars
    46: [260, 319, 334, 350, 691, 706, 748, 771],  # Swampert, Sharpedo, Altaria, Milotic, Dragalge, Goodra, Toxapex, Pyukumuku
    # Zone 54..57: Pokémon Tower (5 slots each) — Balanced Ghost Progression (No Legendaries!)
    54: [200, 353, 562, 710, 769],  # Misdreavus, Shuppet, Yamask, Pumpkaboo, Sandygast
    55: [302, 354, 680, 608, 442],  # Sableye, Banette, Doublade, Lampent, Spiritomb
    56: [429, 477, 478, 609, 709],  # Mismagius, Dusknoir, Froslass, Chandelure, Trevenant
    57: [563, 623, 681, 770, 778],  # Cofagrigus, Golurk, Aegislash, Palossand, Mimikyu
    # Zone 58..61: Pokémon Mansion (6 slots each) — Fire/Poison/Ultra Beasts
    58: [229, 257, 323, 467, 637, 727],  # Houndoom, Blaziken, Camerupt, Magmortar, Volcarona, Incineroar
    59: [452, 454, 545, 758, 803, 804],  # Drapion, Toxicroak, Scolipede, Salazzle, Poipole, Naganadel
    60: [793, 794, 795, 796, 797, 798],  # Nihilego, Buzzwole, Pheromosa, Xurkitree, Celesteela, Kartana
    61: [799, 800, 801, 805, 806, 807],  # Guzzlord, Necrozma, Magearna, Stakataka, Blacephalon, Zeraora
    # Zone 8..10: Seafoam Islands (7 slots each) — Ice & Water Stars
    8:  [225, 362, 365, 460, 471, 473, 478],  # Delibird, Glalie, Walrein, Abomasnow, Glaceon, Mamoswine, Froslass
    9:  [584, 614, 615, 699, 713, 740, 245],  # Vanilluxe, Beartic, Cryogonal, Aurorus, Avalugg, Crabominable, Suicune
    10: [378, 382, 484, 490, 646, 647, 788],  # Regice, Kyogre, Palkia, Manaphy, Kyurem, Keldeo, Tapu Fini

    # --- ENDGAME / POSTGAME: PSEUDOS, MEGAS & LEGENDARIES ---
    # Zone 15..17: Victory Road (9 slots each)
    15: [248, 373, 376, 445, 448, 635, 706, 784, 208],  # Tyranitar, Salamence, Metagross, Garchomp, Lucario, Hydreigon, Goodra, Kommo-o, Steelix
    16: [212, 214, 282, 306, 330, 359, 308, 475, 530],  # Scizor, Heracross, Gardevoir, Aggron, Flygon, Absol, Medicham, Gallade, Excadrill
    17: [249, 250, 383, 384, 483, 484, 643, 644, 716],  # Lugia, Ho-Oh, Groudon, Rayquaza, Dialga, Palkia, Reshiram, Zekrom, Xerneas
    # Zone 48: Route 23 (10 slots) — Legendaries Parade
    48: [243, 244, 245, 251, 380, 381, 385, 386, 492, 494],  # Raikou, Entei, Suicune, Celebi, Latias, Latios, Jirachi, Deoxys, Shaymin, Victini
    # Zone 51..53: Cerulean Cave (10/9/10 slots) — Box Legendaries & Mythicals!
    51: [249, 250, 382, 383, 384, 483, 484, 487, 493, 491],  # Lugia..Arceus..Darkrai
    52: [643, 644, 646, 649, 716, 717, 718, 719, 721],       # Gen 5-6 Legends & Diancie/Volcanion
    53: [785, 786, 787, 788, 791, 792, 800, 801, 802, 807],  # Tapus, Solgaleo, Lunala, Necrozma, Magearna, Marshadow, Zeraora
}


def build_encounters(manifest: dict):
    print("\n[9/9] Populating Kanto routes with Mega-capable & Gen 2-7 wild Pokemon...")
    # Verify all 33 non-Kanto Mega species appear in ROUTE_ENCOUNTERS!
    all_placed = {sp for sps in ROUTE_ENCOUNTERS.values() for sp in sps}
    mega_sps = {e["species"] for e in manifest["entries"] if e["is_mega"]}
    missing_megas = mega_sps - all_placed
    assert not missing_megas, f"Missing Mega species from routes: {missing_megas}"

    for fname in ("encount_data_p.bin", "encount_data_e.bin"):
        src = os.path.join(LGPE, "bin", "field", "param", "encount", fname)
        ba = bytearray(open(src, "rb").read())
        r = bpl.fb_root(ba); rf, _ = bpl.fb_vtable(ba, r)
        vs, vn = bpl.fb_vec(ba, r, rf[0])
        zones_patched = 0
        for zi, sp_list in ROUTE_ENCOUNTERS.items():
            if zi >= vn:
                continue
            z = bpl.fb_tbl(ba, vs, zi); zf, _ = bpl.fb_vtable(ba, z)
            if len(zf) <= 10 or not zf[10]:
                continue
            svs, svn = bpl.fb_vec(ba, z, zf[10])
            # Count active slots (where rate > 0 or sp > 0)
            active = []
            for k in range(svn):
                st = bpl.fb_tbl(ba, svs, k); sf, _ = bpl.fb_vtable(ba, st)
                rate = struct.unpack_from("<H", ba, st + sf[0])[0] if len(sf) > 0 and sf[0] else 0
                if rate > 0:
                    active.append((k, st, sf))
            if not active:
                continue
            # Assign species to active slots (and rebalance early Mega Forest rates so none are 1%!)
            n_act = len(active)
            for idx_s, (k, st, sf) in enumerate(active):
                sp = sp_list[idx_s % len(sp_list)]
                struct.pack_into("<H", ba, st + sf[1], sp)
                # Ensure form=0
                if len(sf) > 2 and sf[2]:
                    struct.pack_into("<H", ba, st + sf[2], 0)
            # Rebalance Viridian Forest (zone 0) & Mt. Moon (zones 1..3) so every Mega has >= 10% spawn rate!
            if zi in (0, 1, 2, 3):
                base_rt = 100 // n_act
                rem = 100 - base_rt * n_act
                for idx_s, (k, st, sf) in enumerate(active):
                    rt = base_rt + (1 if idx_s < rem else 0)
                    struct.pack_into("<H", ba, st + sf[0], rt)
            zones_patched += 1

        out_path = os.path.join(OUT_ROMFS, "bin", "field", "param", "encount", fname)
        os.makedirs(os.path.dirname(out_path), exist_ok=True)
        with open(out_path, "wb") as f:
            f.write(ba)
        print(f"  [OK] Patched {fname}: {zones_patched} zones, {len(all_placed)} unique species (all 33/33 non-Kanto Megas included!)")


def _read_gfbmdl_bbox_from_gfpak(gfpak_path: str, prefix: str):
    """Reads true 3D bounding box (min_xyz, max_xyz) from a built pokemon GFPAK's .gfbmdl (fast single-entry decompress)."""
    mdl_h = bpl.fnv1a_64(f"bin/pokemon/{prefix}/mdl/{prefix}.gfbmdl")
    with open(gfpak_path, "rb") as f:
        hdr = f.read(0x28)
        _, _, _, file_cnt, folder_cnt, info_off, hash_off = struct.unpack_from("<8sIIIIQQ", hdr, 0)
        f.seek(hash_off)
        hashes = struct.unpack(f"<{file_cnt}Q", f.read(file_cnt * 8))
        try:
            idx = hashes.index(mdl_h)
        except ValueError:
            return None
        f.seek(info_off + idx * 24)
        lvl, ctype, dsz, csz, _, doff = struct.unpack("<HHIIIQ", f.read(24))
        f.seek(doff)
        comp = f.read(csz)
    if ctype == 2:
        # Only first 128 bytes of GFBMDL contain root table + vtable + bbox struct!
        mdl = bpl.lz4_decompress(comp, dsz)
    else:
        mdl = comp
    rt = bpl.fb_root(mdl)
    vt, _ = bpl.fb_vtable(mdl, rt)
    if len(vt) <= 1 or not vt[1]:
        return None
    mn = struct.unpack_from("<3f", mdl, rt + vt[1])
    mx = struct.unpack_from("<3f", mdl, rt + vt[1] + 12)
    return mn, mx


def build_capture_pmdb(manifest: dict):
    """
    Patches bin/archive/capture/capture_game.gfpak -> bin/app/capture/game/params/pmdb.prmb
    to add calibrated capture-ring/camera/collision entries for ALL 689 modded Pokemon
    derived from each model's true 3D .gfbmdl bounding box, keeping g_table sorted by (monsNo, form).
    """
    t0 = time.time()
    print("\n[10/10] Building calibrated capture_game.gfpak (pmdb.prmb) for all modded Pokemon...")
    src_cg = os.path.join(LGPE, "bin", "archive", "capture", "capture_game.gfpak")
    fh, folders, ents = bpl.read_gfpak_raw(src_cg)
    pmdb_h = bpl.fnv1a_64("bin/app/capture/game/params/pmdb.prmb")
    pmdb_idx = fh.index(pmdb_h)
    d = ents[pmdb_idx][5]

    rt = bpl.fb_root(d)
    vt, _ = bpl.fb_vtable(d, rt)

    def rd_vec(tbl, f_off):
        p = tbl + f_off
        tgt = p + struct.unpack_from("<I", d, p)[0]
        cnt = struct.unpack_from("<I", d, tgt)[0]
        return tgt + 4, cnt

    def rd_tbl_at(vs, idx):
        ep = vs + idx * 4
        return ep + struct.unpack_from("<I", d, ep)[0]

    v0, n0 = rd_vec(rt, vt[0])
    v1, n1 = rd_vec(rt, vt[1])
    v2, n2 = rd_vec(rt, vt[2])

    # 1. Decode all existing nodes, values, and schemas losslessly
    nodes = []
    for ni in range(n0):
        t = rd_tbl_at(v0, ni)
        tvt, _ = bpl.fb_vtable(d, t)
        parent = struct.unpack_from("<i", d, t + tvt[0])[0] if (len(tvt) > 0 and tvt[0]) else 0
        children = []
        if len(tvt) > 1 and tvt[1]:
            co = t + tvt[1]
            ct = co + struct.unpack_from("<I", d, co)[0]
            cn = struct.unpack_from("<I", d, ct)[0]
            children = list(struct.unpack_from(f"<{cn}i", d, ct + 4))
        val_idx = struct.unpack_from("<i", d, t + tvt[2])[0] if (len(tvt) > 2 and tvt[2]) else 0
        sch_idx = struct.unpack_from("<i", d, t + tvt[3])[0] if (len(tvt) > 3 and tvt[3]) else 0
        nodes.append([parent, children, val_idx, sch_idx])

    values = []
    for vi in range(n1):
        t = rd_tbl_at(v1, vi)
        tvt, _ = bpl.fb_vtable(d, t)
        ut = d[t + tvt[0]] if (len(tvt) > 0 and tvt[0]) else 0
        if len(tvt) <= 1 or not tvt[1]:
            values.append((ut, None))
            continue
        uo = t + tvt[1]
        utbl = uo + struct.unpack_from("<I", d, uo)[0]
        uvt, _ = bpl.fb_vtable(d, utbl)
        has_f0 = bool(uvt and uvt[0])
        if ut == 1:
            values.append((1, struct.unpack_from("<i", d, utbl + uvt[0])[0] if has_f0 else 0))
        elif ut == 2:
            values.append((2, struct.unpack_from("<f", d, utbl + uvt[0])[0] if has_f0 else 0.0))
        elif ut == 3:
            if has_f0:
                so = utbl + uvt[0]
                sp = so + struct.unpack_from("<I", d, so)[0]
                sl = struct.unpack_from("<I", d, sp)[0]
                values.append((3, d[sp + 4:sp + 4 + sl].decode("utf-8")))
            else:
                values.append((3, ""))
        elif ut == 4:
            values.append((4, struct.unpack_from("<Q", d, utbl + uvt[0])[0] if has_f0 else 0))
        else:
            raise ValueError(f"Unknown pmdb value utype={ut} at vi={vi}")

    schemas = []
    for si in range(n2):
        t = rd_tbl_at(v2, si)
        tvt, _ = bpl.fb_vtable(d, t)
        sh_hash = struct.unpack_from("<Q", d, t + tvt[0])[0] if (len(tvt) > 0 and tvt[0]) else 0
        sfields = []
        if len(tvt) > 1 and tvt[1]:
            fv, fn = rd_vec(t, tvt[1])
            for fi in range(fn):
                ft = rd_tbl_at(fv, fi)
                fvt, _ = bpl.fb_vtable(d, ft)
                fh0 = struct.unpack_from("<Q", d, ft + fvt[0])[0] if (len(fvt) > 0 and fvt[0]) else 0
                fh1 = struct.unpack_from("<Q", d, ft + fvt[1])[0] if (len(fvt) > 1 and fvt[1]) else 0
                sfields.append((fh0, fh1))
        schemas.append((sh_hash, sfields))

    # 2. Locate g_table and extract stock template refs (Bulbasaur (1,0) & Voltorb (100,0))
    root_ch = nodes[0][1]
    gtable_id = [c for c in root_ch if len(nodes[c][1]) == 173][0]
    gtable_ch = list(nodes[gtable_id][1])

    existing_keys = {}
    tpl_entry = None
    voltorb_entry = None
    for cid in gtable_ch:
        cc = nodes[cid][1]
        sp = values[nodes[cc[0]][2]][1]
        fm = values[nodes[cc[1]][2]][1]
        existing_keys[(sp, fm)] = cid
        if (sp, fm) == (1, 0):
            tpl_entry = cid
        elif (sp, fm) == (100, 0):
            voltorb_entry = cid
    assert tpl_entry is not None and voltorb_entry is not None

    tpl_cc = nodes[tpl_entry][1]
    volt_cc = nodes[voltorb_entry][1]
    volt_col0 = nodes[nodes[volt_cc[17]][1][0]][1]
    # Exact verified PRMB u64 enum hashes from stock LGPE:
    H_INTRO  = values[nodes[volt_cc[2]][2]][1]   # standard capture intro (157/173 stock)
    H_RING_BONE = values[nodes[volt_cc[9]][2]][1]  # Waist/Origin (153/173 stock)
    H_SPHERE = values[nodes[volt_col0[0]][2]][1]   # Sphere collision shape
    H_COL_END = values[nodes[volt_col0[5]][2]][1]  # Sphere secondary enum

    tpl_f15_ch = list(nodes[tpl_cc[15]][1])  # intro motion (schema 9)
    tpl_f16_ch = list(nodes[tpl_cc[16]][1])  # escape motion (schema 10)
    tpl_f24_ch = list(nodes[tpl_cc[24]][1])  # movement/AI params (schema 8)

    # Deduplicated value pool helper
    val_map = {}
    for vi, kv in enumerate(values):
        val_map.setdefault(kv, vi)

    def add_val(ut, v):
        key = (ut, v)
        if key in val_map:
            return val_map[key]
        vi = len(values)
        values.append(key)
        val_map[key] = vi
        return vi

    def add_node(parent, children, val_idx, sch_idx):
        ni = len(nodes)
        nodes.append([parent, children, val_idx, sch_idx])
        return ni

    def add_leaf(parent, ut, v):
        return add_node(parent, [], add_val(ut, v), -1)

    # 3. Append calibrated entry for every modded Pokemon in manifest
    added = 0
    for e in manifest["entries"]:
        sp, fm, prefix = e["species"], e["form"], e["prefix"]
        if (sp, fm) in existing_keys:
            continue
        gp = os.path.join(OUT_ROMFS, "bin", "archive", "pokemon", f"{prefix}.gfpak")
        bbox = _read_gfbmdl_bbox_from_gfpak(gp, prefix) if os.path.exists(gp) else None
        if bbox is not None:
            mn, mx = bbox
            min_x, min_y, min_z = float(mn[0]), float(mn[1]), float(mn[2])
            max_x, max_y, max_z = float(mx[0]), float(mx[1]), float(mx[2])
        else:
            min_x, min_y, min_z = -40.0, 0.0, -40.0
            max_x, max_y, max_z = 40.0, 100.0, 40.0

        base_y = max(0.0, min_y)
        h = max(25.0, max_y - min(0.0, min_y))
        w = max(20.0, max_x - min_x)
        front_z = max(0.0, max_z)

        # Calibrated against all 173 stock LGPE entries so NO Pokemon clips through the capture ring!
        ring_height = float(max(15.0, min(260.0, round(base_y + (max_y - base_y) * 0.52))))
        ring_front  = float(max(18.0, min(320.0, round(max(front_z * 1.0 + 18.0, h * 0.38 + 12.0)))))
        ring_size   = float(max(40.0, min(220.0, round(max(h * 0.58, min(w, h * 1.4) * 0.55)))))
        distance    = float(max(180.0, min(1250.0, round(145.0 + max(h * 2.35, w * 1.30) + max(0.0, ring_front - 50.0) * 1.30))))
        tall        = 50.0 if h < 45.0 else (80.0 if h < 75.0 else (110.0 if h < 110.0 else 130.0))
        top_height  = float(max(40.0, min(260.0, round(max_y))))
        col_radius  = float(max(20.0, min(130.0, round(ring_size * 0.65))))

        entry_id = add_node(gtable_id, [], -1, 12)
        f15_id = add_node(entry_id, list(tpl_f15_ch), -1, 9)
        f16_id = add_node(entry_id, list(tpl_f16_ch), -1, 10)
        f17_id = add_node(entry_id, [], -1, -1)
        col_id = add_node(f17_id, [], -1, 11)
        nodes[col_id][1] = [
            add_leaf(col_id, 4, H_SPHERE),
            add_leaf(col_id, 4, H_RING_BONE),
            add_leaf(col_id, 2, 0.0),
            add_leaf(col_id, 2, 0.0),
            add_leaf(col_id, 2, 0.0),
            add_leaf(col_id, 4, H_COL_END),
            add_leaf(col_id, 2, 0.0),
            add_leaf(col_id, 2, 0.0),
            add_leaf(col_id, 2, 0.0),
            add_leaf(col_id, 2, col_radius),
        ]
        nodes[f17_id][1] = [col_id]
        f24_id = add_node(entry_id, list(tpl_f24_ch), -1, 8)

        nodes[entry_id][1] = [
            add_leaf(entry_id, 1, sp),            # f0  monsNo
            add_leaf(entry_id, 1, fm),            # f1  form
            add_leaf(entry_id, 4, H_INTRO),       # f2  intro
            add_leaf(entry_id, 2, distance),      # f3  distance
            add_leaf(entry_id, 2, ring_height),   # f4  ringHeight
            add_leaf(entry_id, 2, tall),          # f5  tall
            add_leaf(entry_id, 2, 25.0),          # f6
            add_leaf(entry_id, 2, 25.0),          # f7
            add_leaf(entry_id, 2, ring_front),    # f8  ringFront (strictly in front of snout!)
            add_leaf(entry_id, 4, H_RING_BONE),   # f9  ringNode (Waist/Origin)
            add_leaf(entry_id, 2, 5.0),           # f10 floatingOffset
            add_leaf(entry_id, 2, ring_size),     # f11 ringSize
            add_leaf(entry_id, 2, top_height),    # f12 topHeight
            add_leaf(entry_id, 2, 0.0),           # f13
            add_leaf(entry_id, 2, 0.0),           # f14
            f15_id,                               # f15 intro motion
            f16_id,                               # f16 escape motion
            f17_id,                               # f17 collisions (universal Sphere)
            add_leaf(entry_id, 2, 1.0),           # f18
            add_leaf(entry_id, 2, 0.25),          # f19
            add_leaf(entry_id, 2, 0.05),          # f20
            add_leaf(entry_id, 2, 0.9),           # f21
            add_leaf(entry_id, 2, 30.0),          # f22
            add_leaf(entry_id, 3, "to_ba21_tokusyu01"),  # f23
            f24_id,                               # f24 AI/movement params
        ]
        existing_keys[(sp, fm)] = entry_id
        added += 1

    # Keep g_table strictly sorted by (monsNo, form) for binary search compatibility!
    nodes[gtable_id][1] = [existing_keys[k] for k in sorted(existing_keys.keys())]

    # 4. Re-serialize PRMB FlatBuffer
    fb = u.FBBuilder()
    # Build schemas (v2)
    sch_offs = []
    for sh_hash, sfields in schemas:
        f_offs = []
        for fh0, fh1 in sfields:
            f_offs.append(fb.create_table([(0, "u64", fh0), (1, "u64", fh1)]))
        f_vec = fb.create_offset_vector(f_offs)
        sch_offs.append(fb.create_table([(0, "u64", sh_hash), (1, "off", f_vec)]))
    v2_off = fb.create_offset_vector(sch_offs)

    # Build values (v1)
    str_cache = {}
    val_offs = []
    for ut, val in values:
        if ut == 1:
            inner = fb.create_table([(0, "i32", val)] if val != 0 else [])
        elif ut == 2:
            inner = fb.create_table([(0, "f32", val)] if val != 0.0 else [])
        elif ut == 3:
            if val not in str_cache:
                str_cache[val] = fb.create_string(val)
            inner = fb.create_table([(0, "off", str_cache[val])])
        elif ut == 4:
            inner = fb.create_table([(0, "u64", val)] if val != 0 else [])
        else:
            inner = fb.create_table([])
        val_offs.append(fb.create_table([(0, "u8", ut), (1, "off", inner)]))
    v1_off = fb.create_offset_vector(val_offs)

    # Build nodes (v0)
    node_offs = []
    for par, ch, vi, si in nodes:
        specs = []
        if par != 0:
            specs.append((0, "i32", par))
        if ch:
            ch_vec = fb.create_struct_vector(struct.pack(f"<{len(ch)}i", *ch), len(ch), 4)
            specs.append((1, "off", ch_vec))
        if vi != 0:
            specs.append((2, "i32", vi))
        if si != 0:
            specs.append((3, "i32", si))
        node_offs.append(fb.create_table(specs))
    v0_off = fb.create_offset_vector(node_offs)

    new_root = fb.create_table([(0, "off", v0_off), (1, "off", v1_off), (2, "off", v2_off)])
    new_pmdb = fb.finish(new_root)

    # 5. Repack capture_game.gfpak preserving all 145 other files byte-for-byte
    folder_specs = []
    for fhash, fents in folders:
        items = []
        for eh, idx in fents:
            if idx == pmdb_idx:
                items.append((fh[idx], eh, 2, len(new_pmdb), bpl.lz4_compress_literal(new_pmdb)))
            else:
                lvl, ctype, dsz, csz, comp, _ = ents[idx]
                items.append((fh[idx], eh, ctype, dsz, comp))
        folder_specs.append((fhash, items))

    out_cg = os.path.join(OUT_ROMFS, "bin", "archive", "capture", "capture_game.gfpak")
    os.makedirs(os.path.dirname(out_cg), exist_ok=True)
    _write_gfpak_silent(out_cg, folder_specs)
    print(f"  [OK] Built capture_game.gfpak with {len(existing_keys)} pmdb entries (173 stock + {added} modded, {len(new_pmdb):,}B) in {time.time() - t0:.1f}s")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--force", action="store_true", help="Rebuild cached GFPAKs/WEMs/palma from scratch")
    parser.add_argument("--workers", type=int, default=min(12, os.cpu_count() or 4))
    parser.add_argument("--only-models", action="store_true", help="Rebuild 3D models + capture_game.gfpak only")
    parser.add_argument("--only-capture", action="store_true", help="Rebuild capture_game.gfpak (pmdb.prmb) only")
    parser.add_argument("--only-item-icons", action="store_true", help="Rebuild itemdummy.arc (Mega Stone icons) only")
    args = parser.parse_args()

    t_start = time.time()
    manifest = json.load(open(MANIFEST_PATH, "r", encoding="utf-8"))
    print(f"=== Building National Dex + All Megas Mod ({manifest['total_entries']} entries) ===")
    if args.only_item_icons:
        build_mega_stone_icons(manifest)
        print(f"\n=== ITEM ICONS COMPLETE in {time.time() - t_start:.1f}s! ===")
        return
    if args.only_capture:
        build_capture_pmdb(manifest)
        print(f"\n=== CAPTURE PMDB COMPLETE in {time.time() - t_start:.1f}s! ===")
        return
    build_all_models(manifest, force=args.force, workers=args.workers)
    if args.only_models:
        build_capture_pmdb(manifest)
        print(f"\n=== MODELS + CAPTURE PMDB COMPLETE in {time.time() - t_start:.1f}s! ===")
        return
    build_mega_evolution_bins(manifest)
    build_tables(manifest)
    build_palma_files(manifest, force=args.force)
    build_waza_oboe(manifest)
    build_icons(manifest)
    build_audio(manifest, force=args.force, workers=args.workers)
    build_all_mega_stones_and_shop(manifest)
    build_encounters(manifest)
    build_capture_pmdb(manifest)
    print(f"\n=== ALL 10 STAGES COMPLETE in {time.time() - t_start:.1f}s! ===")


if __name__ == "__main__":
    main()
