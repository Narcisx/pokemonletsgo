#!/usr/bin/env python3
"""
Builds the lightweight overlay mod `mods/test_new_megas/` ("Test New Megas"):
  - All 47 Mega Stones (15 Kanto + 32 Non-Kanto) at 0₽ in EVERY Poké Mart
    (all 9 badge tiers 0..8, available immediately from Viridian/Pewter City).
  - All 33 new Mega Evolution Pokémon + Kanto Megas + new Gen 2-7 Pokémon
    spawning right on early/all Kanto routes for quick testing.

Designed to be layered ABOVE `national_dex` (so `national_dex` keeps normal
30,000₽ + 7-8 badge progression and balanced Kanto + NatDex routes).
"""
import json
import os
import struct
import sys

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")

ROOT = os.path.abspath(".")
sys.path.insert(0, os.path.join(ROOT, "tools"))

import build_pilot_lucario as bpl
import build_national_dex as bnd

LGPE = os.path.join(ROOT, "extracted", "romfs")
MANIFEST_PATH = os.path.join(ROOT, "tools", "natdex_manifest.json")
OUT_MOD = os.path.join(ROOT, "mods", "test_new_megas")
OUT_ROMFS = os.path.join(OUT_MOD, "romfs")


def write_mod_json():
    os.makedirs(OUT_MOD, exist_ok=True)
    meta = {
        "title": "Test New Megas",
        "description": (
            "Mod de pruebas para las nuevas Megaevoluciones y Pokémon de NatDex: "
            "todas las 47 Megapiedras gratis (0₽) en todas las Tiendas Pokémon desde el inicio "
            "y todos los Pokémon con nueva Mega + Pokémon nuevos (Gen 2-7) apareciendo en las primeras rutas."
        ),
        "version": "1.0.0",
        "author": "KantoLink",
    }
    with open(os.path.join(OUT_MOD, "mod.json"), "w", encoding="utf-8") as f:
        json.dump(meta, f, indent=2, ensure_ascii=False)
    print(f"[OK] Wrote {os.path.join(OUT_MOD, 'mod.json')}")


def build_free_mega_stones_and_shop(manifest: dict):
    kanto_stones = manifest["kanto_mega_stones"]
    non_kanto_stones = manifest["non_kanto_mega_stones"]
    all_stones = manifest["all_mega_stones"]
    assert len(kanto_stones) == 15 and len(non_kanto_stones) == 32 and len(all_stones) == 47

    item_dir_out = os.path.join(OUT_ROMFS, "bin", "pokelib", "item")
    os.makedirs(item_dir_out, exist_ok=True)

    # 1. All 15 Kanto Mega Stones -> 0₽
    for iid in kanto_stones:
        src = os.path.join(LGPE, "bin", "pokelib", "item", f"item{iid:03d}.dat")
        ba = bytearray(open(src, "rb").read())
        assert len(ba) == 36
        struct.pack_into("<H", ba, 0x00, 0)
        with open(os.path.join(item_dir_out, f"item{iid:03d}.dat"), "wb") as f:
            f.write(ba)

    # 2. All 32 Non-Kanto Mega Stones -> 0₽, pocket=5 (0x029F), sort idx 0x74..0x93
    for idx, iid in enumerate(non_kanto_stones):
        src = os.path.join(LGPE, "bin", "pokelib", "item", f"item{iid:03d}.dat")
        ba = bytearray(open(src, "rb").read())
        assert len(ba) == 36
        struct.pack_into("<H", ba, 0x00, 0)        # 0₽
        struct.pack_into("<H", ba, 0x08, 0x029F)   # Pocket 5 (Power-Up / Mega Stones)
        ba[0x0F] = 0x74 + idx
        with open(os.path.join(item_dir_out, f"item{iid:03d}.dat"), "wb") as f:
            f.write(ba)

    # 3. field_pocket.dat -> pocket 5 for all 47 Mega Stones
    src_fp = os.path.join(LGPE, "bin", "pokelib", "item", "field_pocket.dat")
    fp_ba = bytearray(open(src_fp, "rb").read())
    for iid in all_stones:
        fp_ba[iid] = 0x05
    with open(os.path.join(item_dir_out, "field_pocket.dat"), "wb") as f:
        f.write(fp_ba)

    # 4. shop_data.bin -> add ALL 47 Mega Stones to EVERY tier (0..8) of all Poké Marts
    src_shop = os.path.join(LGPE, "bin", "app", "shop", "shop_data.bin")
    sd = open(src_shop, "rb").read()
    r = bpl.fb_root(sd)
    rf, _ = bpl.fb_vtable(sd, r)

    single_shops = []
    vs0, vn0 = bpl.fb_vec(sd, r, rf[0])
    for i in range(vn0):
        t = bpl.fb_tbl(sd, vs0, i)
        tf, _ = bpl.fb_vtable(sd, t)
        h = struct.unpack_from("<Q", sd, t + tf[0])[0]
        lt = t + tf[1] + struct.unpack_from("<I", sd, t + tf[1])[0]
        lf, _ = bpl.fb_vtable(sd, lt)
        ivs, ivn = bpl.fb_vec(sd, lt, lf[0])
        items = [struct.unpack_from("<I", sd, ivs + j * 4)[0] for j in range(ivn)]
        single_shops.append((h, items))

    tiered_shops = []
    vs1, vn1 = bpl.fb_vec(sd, r, rf[1])
    for i in range(vn1):
        t = bpl.fb_tbl(sd, vs1, i)
        tf, _ = bpl.fb_vtable(sd, t)
        h = struct.unpack_from("<Q", sd, t + tf[0])[0]
        tvs, tvn = bpl.fb_vec(sd, t, tf[1])
        tiers = []
        for ti in range(tvn):
            tt = bpl.fb_tbl(sd, tvs, ti)
            ttf, _ = bpl.fb_vtable(sd, tt)
            ivs, ivn = bpl.fb_vec(sd, tt, ttf[0])
            items = [struct.unpack_from("<I", sd, ivs + j * 4)[0] for j in range(ivn)]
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
    print(f"[OK] All 47 Mega Stones at 0₽ in EVERY Poké Mart tier (shop_data.bin={len(shop_out):,}B)")


def build_test_encounters(manifest: dict):
    route_encounters = bnd.ROUTE_ENCOUNTERS
    all_placed = {sp for sps in route_encounters.values() for sp in sps}
    mega_sps = {e["species"] for e in manifest["entries"] if e["is_mega"]}
    missing_megas = mega_sps - all_placed
    assert not missing_megas, f"Missing Mega species from routes: {missing_megas}"

    for fname in ("encount_data_p.bin", "encount_data_e.bin"):
        src = os.path.join(LGPE, "bin", "field", "param", "encount", fname)
        ba = bytearray(open(src, "rb").read())
        r = bpl.fb_root(ba)
        rf, _ = bpl.fb_vtable(ba, r)
        vs, vn = bpl.fb_vec(ba, r, rf[0])
        zones_patched = 0
        for zi, sp_list in route_encounters.items():
            if zi >= vn:
                continue
            z = bpl.fb_tbl(ba, vs, zi)
            zf, _ = bpl.fb_vtable(ba, z)
            if len(zf) <= 10 or not zf[10]:
                continue
            svs, svn = bpl.fb_vec(ba, z, zf[10])
            active = []
            for k in range(svn):
                st = bpl.fb_tbl(ba, svs, k)
                sf, _ = bpl.fb_vtable(ba, st)
                rate = struct.unpack_from("<H", ba, st + sf[0])[0] if len(sf) > 0 and sf[0] else 0
                if rate > 0:
                    active.append((k, st, sf))
            if not active:
                continue
            n_act = len(active)
            for idx_s, (k, st, sf) in enumerate(active):
                sp = sp_list[idx_s % len(sp_list)]
                struct.pack_into("<H", ba, st + sf[1], sp)
                if len(sf) > 2 and sf[2]:
                    struct.pack_into("<H", ba, st + sf[2], 0)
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
        print(f"[OK] Patched {fname} ({zones_patched} zones with all Mega-capable & Gen 2-7 Pokémon)")


def main():
    with open(MANIFEST_PATH, "r", encoding="utf-8") as f:
        manifest = json.load(f)
    write_mod_json()
    build_free_mega_stones_and_shop(manifest)
    build_test_encounters(manifest)
    print(f"\n[DONE] Built Test New Megas mod at {OUT_MOD}")


if __name__ == "__main__":
    main()
