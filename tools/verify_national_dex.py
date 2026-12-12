#!/usr/bin/env python3
"""
Exhaustive automated verifier for mods/national_dex/romfs/.
Checks every single GFPAK, table, icon, cry, Mega Stone, shop tier, and encounter zone!
"""
import concurrent.futures
import json
import os
import re
import struct
import sys
import time

sys.path.insert(0, os.path.abspath("tools"))
import build_pilot_lucario as bpl

ROOT = os.path.abspath(".")
LGPE = os.path.join(ROOT, "extracted", "romfs")
MOD = os.path.join(ROOT, "mods", "national_dex", "romfs")
MANIFEST_PATH = os.path.join(ROOT, "tools", "natdex_manifest.json")


def _verify_one_gfpak(entry):
    prefix = entry["prefix"]
    pak_path = os.path.join(MOD, "bin", "archive", "pokemon", f"{prefix}.gfpak")
    if not os.path.exists(pak_path):
        return f"{prefix}: missing GFPAK"
    try:
        fh, folders, ents = bpl.read_gfpak_raw(pak_path)
    except Exception as e:
        return f"{prefix}: GFPAK read/LZ4 failed: {e}"
    if len(folders) != 3:
        return f"{prefix}: expected 3 folders, got {len(folders)}"

    fh_set = set(fh)
    # Verify .gfbmdl version == 0x18020511
    mdl_h = bpl.fnv1a_64(f"bin/pokemon/{prefix}/mdl/{prefix}.gfbmdl")
    if mdl_h not in fh_set:
        return f"{prefix}: missing {prefix}.gfbmdl"
    mdl_raw = ents[fh.index(mdl_h)][5]
    rt = bpl.fb_root(mdl_raw); vt, _ = bpl.fb_vtable(mdl_raw, rt)
    ver = struct.unpack_from("<I", mdl_raw, rt + vt[0])[0]
    if ver != 0x18020511:
        return f"{prefix}: bad gfbmdl version {ver:#x}"

    # Verify .gfbpokecfg exists
    cfg_h = bpl.fnv1a_64(f"bin/pokemon/{prefix}/{prefix}.gfbpokecfg")
    if cfg_h not in fh_set:
        return f"{prefix}: missing {prefix}.gfbpokecfg"

    # Verify all 4 .gfbanmcfg exist AND every .gfbanm referenced exists in folder[0]!
    anm_eh_set = {eh for eh, _ in folders[0][1]}
    pat = re.compile(prefix.encode("ascii") + rb"_[A-Za-z0-9_]+\.gfbanm")
    for sfx in ("field01", "battle01", "capture01", "app01"):
        ac_h = bpl.fnv1a_64(f"bin/pokemon/{prefix}/anm/{prefix}_{sfx}.gfbanmcfg")
        if ac_h not in fh_set:
            return f"{prefix}: missing {sfx}.gfbanmcfg"
        ac_raw = ents[fh.index(ac_h)][5]
        for m in pat.finditer(ac_raw):
            ref = m.group(0).decode("ascii")
            if bpl.fnv1a_64(ref) not in anm_eh_set:
                return f"{prefix}: {sfx}.gfbanmcfg references missing clip {ref}"
    return None


def main():
    t0 = time.time()
    manifest = json.load(open(MANIFEST_PATH, "r", encoding="utf-8"))
    entries = manifest["entries"]
    print(f"=== Verifying National Dex Mod ({len(entries)} entries) ===")

    # 1. Verify all 689 GFPAKs in parallel
    errs = []
    with concurrent.futures.ProcessPoolExecutor(max_workers=min(12, os.cpu_count() or 4)) as ex:
        for res in ex.map(_verify_one_gfpak, entries, chunksize=8):
            if res:
                errs.append(res)
    assert not errs, f"GFPAK verification failed ({len(errs)} errors): {errs[:10]}"
    print(f"  [PASS 1/9] All {len(entries)} GFPAKs decompressed, v0x18020511, 4 gfbanmcfg, 0 missing clips! ({time.time() - t0:.1f}s)")

    # 2. Verify all 33 non-Kanto mega_XXX.bin
    mega_sps = [e["species"] for e in entries if e["is_mega"]]
    for sp in mega_sps:
        d = open(os.path.join(MOD, "bin", "pokelib", "mega_evolution", f"mega_{sp:03d}.bin"), "rb").read()
        assert struct.unpack_from("<8H", d, 0) == (1, 3, 0, 0, 0, 0, 0, 0), f"Bad mega_{sp:03d}.bin"
    print(f"  [PASS 2/9] All {len(mega_sps)} non-Kanto mega_XXX.bin verified (method=3)")

    # 3. Verify catalog, appearance_list, poke_name_list, placement.gfpak
    cat = open(os.path.join(MOD, "bin", "pokemon", "table", "poke_resource_table.gfbpmcatalog"), "rb").read()
    r = bpl.fb_root(cat); rf, _ = bpl.fb_vtable(cat, r); vs, vn = bpl.fb_vec(cat, r, rf[0])
    cat_keys = set()
    prev_k = None
    for i in range(vn):
        e = bpl.fb_tbl(cat, vs, i); ef, _ = bpl.fb_vtable(cat, e)
        sp = struct.unpack_from("<H", cat, e + ef[0])[0] if ef[0] else 0
        fm = struct.unpack_from("<H", cat, e + ef[1])[0] if ef[1] else 0
        fe = cat[e + ef[2]] if ef[2] else 0
        ra = cat[e + ef[3]] if ef[3] else 0
        k = (sp, fm, fe, ra)
        if prev_k is not None:
            assert prev_k <= k, f"Catalog not sorted at {i}: {prev_k} > {k}"
        prev_k = k
        cat_keys.add(k)
    for me in entries:
        for fe in (0, 1):
            for ra in (0, 1):
                assert (me["species"], me["form"], fe, ra) in cat_keys, f"Missing catalog key {me['prefix']}"

    app = open(os.path.join(MOD, "bin", "pokemon", "table", "poke_appearance_list.bin"), "rb").read()
    r = bpl.fb_root(app); rf, _ = bpl.fb_vtable(app, r); vs, vn = bpl.fb_vec(app, r, rf[0])
    app_keys = set()
    for i in range(vn):
        e = bpl.fb_tbl(app, vs, i); ef, _ = bpl.fb_vtable(app, e)
        sp = struct.unpack_from("<I", app, e + ef[0])[0] if ef[0] else 0
        fm = struct.unpack_from("<I", app, e + ef[1])[0] if ef[1] else 0
        app_keys.add((sp, fm))
    for me in entries:
        assert (me["species"], me["form"]) in app_keys

    nm = open(os.path.join(MOD, "bin", "pokemon", "table", "poke_name_list.bin"), "rb").read()
    r = bpl.fb_root(nm); rf, _ = bpl.fb_vtable(nm, r); vs, vn = bpl.fb_vec(nm, r, rf[0])
    nm_keys = set()
    for i in range(vn):
        e = bpl.fb_tbl(nm, vs, i); ef, _ = bpl.fb_vtable(nm, e)
        sp = struct.unpack_from("<I", nm, e + ef[2])[0] if ef[2] else 0
        fm = struct.unpack_from("<I", nm, e + ef[3])[0] if ef[3] else 0
        nm_keys.add((sp, fm))
    for me in entries:
        assert (me["species"], me["form"]) in nm_keys

    pl_fh, _, pl_ents = bpl.read_gfpak_raw(os.path.join(MOD, "bin", "archive", "field", "placement.gfpak"))
    td = pl_ents[pl_fh.index(bpl.fnv1a_64("bin/field/param/placement/template_data.bin"))][5]
    vr = bpl.fb_root(td); vrf, _ = bpl.fb_vtable(td, vr)
    for fi in (1, 5, 6):
        vvs, vvn = bpl.fb_vec(td, vr, vrf[fi])
        found_hashes = set()
        for i in range(vvn):
            ep = bpl.fb_tbl(td, vvs, i); ef, _ = bpl.fb_vtable(td, ep)
            t0 = ep + ef[0] + struct.unpack_from("<I", td, ep + ef[0])[0]; t0f, _ = bpl.fb_vtable(td, t0)
            t1 = t0 + t0f[0] + struct.unpack_from("<I", td, t0 + t0f[0])[0]; t1f, _ = bpl.fb_vtable(td, t1)
            found_hashes.add(struct.unpack_from("<Q", td, t1 + t1f[2])[0])
        for me in entries:
            if not me["is_mega"]:
                assert me["species_hash"] in found_hashes, f"Missing placement F{fi} for {me['prefix']}"
    print(f"  [PASS 3/9] Catalog ({len(cat_keys)}), Appearance ({len(app_keys)}), NameList ({len(nm_keys)}), Placement (F1/5/6 +656) verified!")

    # 4. Palma files
    for sp in range(152, 808):
        for rel in (
            f"bin/app/palma/rgbled/poke_c_{sp:04d}_000_N.bin",
            f"bin/app/palma/rgbled/poke_c_{sp:04d}_000_R.bin",
            f"bin/app/palma/rgbled/poke_f_{sp:04d}_000_N.bin",
            f"bin/app/palma/rgbled/poke_f_{sp:04d}_000_R.bin",
            f"bin/app/palma/wave/pv{sp:04d}_Common_adpcm.wav",
            f"bin/app/palma/wave/pv{sp:04d}_Happy_adpcm.wav",
        ):
            p = os.path.join(MOD, *rel.split("/"))
            assert os.path.exists(p) and os.path.getsize(p) > 0, f"Missing palma {rel}"
    print("  [PASS 4/9] All 3,936 palma RGB/wave files verified")

    # 5. WazaOboe learnsets (100% valid animated LGPE ew*.bseq moves!)
    valid_moves = {
        int(m.group(1))
        for fn in os.listdir(os.path.join(LGPE, "bin", "battle", "waza", "sequence"))
        for m in [re.match(r"^ew(\d{3})\.bseq$", fn)]
        if m and int(m.group(1)) > 0
    }
    for sp in range(152, 808):
        wb = open(os.path.join(MOD, "bin", "pokelib", "waza_oboe", f"wot_{sp:03d}.bin"), "rb").read()
        assert len(wb) >= 8 and len(wb) <= 0xDC
        cnt = 0
        for off in range(0, len(wb), 4):
            mv, lv = struct.unpack_from("<HH", wb, off)
            if mv == 0xFFFF and lv == 0xFFFF:
                break
            assert mv in valid_moves and 0 <= lv <= 100, f"Invalid move {mv} lv {lv} in wot_{sp:03d}.bin"
            cnt += 1
        assert cnt >= 1
    print("  [PASS 5/9] All 656 waza_oboe learnsets verified (100% native LGPE animated moves)")

    # 6. dummy.arc (BNTX + _RLT + ResDic) & pokecaplist.bin
    ad = open(os.path.join(MOD, "bin", "app", "icon_pokemon", "dummy.arc"), "rb").read()
    doff = struct.unpack_from("<I", ad, 12)[0]
    sfat_hl, ncnt = struct.unpack_from("<HH", ad, 0x18)
    bntx_st, bntx_en = struct.unpack_from("<II", ad, 0x14 + sfat_hl + 2 * 16 + 8)
    bntx = ad[doff + bntx_st : doff + bntx_en]
    icnt = struct.unpack_from("<I", bntx, 0x24)[0]
    reloc_off = struct.unpack_from("<I", bntx, 0x18)[0]
    assert icnt == 910, f"Expected 910 icons, got {icnt}"
    assert bntx[reloc_off : reloc_off + 4] == b"_RLT"
    # Verify _RLT entry 2 is (0x198, 910, 1, 0)
    rlt_e2 = struct.unpack_from("<IHBB", bntx, reloc_off + 16 + 2 * 24 + 2 * 8)
    assert rlt_e2 == (0x198, 910, 1, 0), f"Bad _RLT entry 2: {rlt_e2}"

    pcl = open(os.path.join(MOD, "bin", "app", "icon_pokemon", "pokecaplist.bin"), "rb").read()
    pcl_ents = [struct.unpack_from("<HHHH", pcl, i * 8) for i in range(len(pcl) // 8)]
    assert pcl_ents == sorted(pcl_ents) and len(pcl_ents) == 910
    pcl_set = {(a, b) for a, b, _, _ in pcl_ents}
    for me in entries:
        assert (me["species"], me["form"]) in pcl_set
    print(f"  [PASS 6/9] dummy.arc ({icnt} icons, _RLT entry2={rlt_e2}) & pokecaplist.bin ({len(pcl_ents)}) verified!")

    # 7. Audio: em000_0.bseq, PokemonVoice_Common.bnk HIRC order + 689 .wem files
    assert os.path.exists(os.path.join(MOD, "bin", "battle", "waza", "sequence", "em000_0.bseq"))
    bank_dir = os.path.join(MOD, "bin", "sound", "NX64", "wwise", "bank")
    bnk = open(os.path.join(bank_dir, "PokemonVoice_Common.bnk"), "rb").read()
    pos = 0; chunks = {}
    while pos + 8 <= len(bnk):
        tag = bnk[pos:pos + 4]; sz = struct.unpack_from("<I", bnk, pos + 4)[0]
        chunks[tag] = bnk[pos + 8:pos + 8 + sz]; pos += 8 + sz
    assert pos == len(bnk)
    hirc = chunks[b"HIRC"]
    ocnt = struct.unpack_from("<I", hirc, 0)[0]
    p = 4; obj_order = {}; vmap = {}
    for idx_o in range(ocnt):
        ot = hirc[p]; osz = struct.unpack_from("<I", hirc, p + 1)[0]
        body = hirc[p + 5 : p + 5 + osz]
        oid = struct.unpack_from("<I", body, 0)[0]
        obj_order[(ot, oid)] = idx_o
        vmap[(ot, oid)] = body
        p += 5 + osz
    assert p == len(hirc)
    am_pos = obj_order[(7, 0x1B8B6D02)]
    am_body = vmap[(7, 0x1B8B6D02)]
    am_cnt = struct.unpack_from("<I", am_body, 35)[0]
    am_children = list(struct.unpack_from(f"<{am_cnt}I", am_body, 39))
    assert am_children == sorted(am_children), "ActorMixer children not sorted!"
    am_set = set(am_children)
    for me in entries:
        sp, fm = me["species"], me["form"]
        ev_name = f"Play_pv{sp:04d}_{fm:02d}"
        sid = 99000000 + sp * 100 + fm
        wem_p = os.path.join(bank_dir, f"{sid}.wem")
        assert os.path.exists(wem_p) and os.path.getsize(wem_p) > 64, f"Missing {sid}.wem"
        eid = bpl.fnv1_32(ev_name)
        aid = struct.unpack_from("<I", vmap[(4, eid)], 5)[0]
        scid = struct.unpack_from("<I", vmap[(3, aid)], 6)[0]
        assert aid < 0x40000000 and scid < 0x40000000
        assert scid in am_set
        assert obj_order[(6, scid)] < am_pos, f"SwitchContainer {scid:#x} placed AFTER ActorMixer!"
    print(f"  [PASS 7/9] em000_0.bseq, 689 .wem files, PokemonVoice_Common.bnk ({ocnt} HIRC objs, strict bottom-up order) verified!")

    # 8. All 47 Mega Stones at 0₽ in items, field_pocket.dat, and all 9 Poké Mart tiers
    all_stones = manifest["all_mega_stones"]
    fp = open(os.path.join(MOD, "bin", "pokelib", "item", "field_pocket.dat"), "rb").read()
    for iid in all_stones:
        assert fp[iid] == 5, f"field_pocket[{iid}] != 5"
        ib = open(os.path.join(MOD, "bin", "pokelib", "item", f"item{iid:03d}.dat"), "rb").read()
        assert struct.unpack_from("<H", ib, 0)[0] == 0, f"item{iid}.dat price != 0"
    sd = open(os.path.join(MOD, "bin", "app", "shop", "shop_data.bin"), "rb").read()
    r = bpl.fb_root(sd); rf, _ = bpl.fb_vtable(sd, r)
    vs1, vn1 = bpl.fb_vec(sd, r, rf[1])
    for i in range(vn1):
        t = bpl.fb_tbl(sd, vs1, i); tf, _ = bpl.fb_vtable(sd, t)
        tvs, tvn = bpl.fb_vec(sd, t, tf[1])
        assert tvn == 9
        for ti in range(tvn):
            tt = bpl.fb_tbl(sd, tvs, ti); ttf, _ = bpl.fb_vtable(sd, tt)
            ivs, ivn = bpl.fb_vec(sd, tt, ttf[0])
            items = set(struct.unpack_from("<I", sd, ivs + j * 4)[0] for j in range(ivn))
            for iid in all_stones:
                assert iid in items, f"Mega Stone {iid} missing from shop tier {ti}"
    # Verify itemdummy.arc has all 47 Mega Stone icons + valid SARC/BNTX/bflyt!
    iad = open(os.path.join(MOD, "bin", "app", "icon_item", "itemdummy.arc"), "rb").read()
    ihdr_len, _, ifsz, idoff = struct.unpack_from("<HHII", iad, 4)
    assert ifsz == len(iad)
    _, isfat_hl, incnt, _ = struct.unpack_from("<4sHHI", iad, ihdr_len)
    assert incnt == 3
    in1s, in1e = struct.unpack_from("<II", iad, ihdr_len + isfat_hl + 1 * 16 + 8)
    in2s, in2e = struct.unpack_from("<II", iad, ihdr_len + isfat_hl + 2 * 16 + 8)
    ibntx = iad[idoff + in1s : idoff + in1e]
    ibflyt = iad[idoff + in2s : idoff + in2e]
    assert ibntx[:4] == b"BNTX" and ibflyt[:4] == b"FLYT"
    itex_cnt = struct.unpack_from("<I", ibntx, 0x24)[0]
    assert itex_cnt == 180 + 32, f"Expected 212 item icons, got {itex_cnt}"
    iinfo = struct.unpack_from("<Q", ibntx, 0x28)[0]
    inames = set()
    for ii in range(itex_cnt):
        bo = struct.unpack_from("<Q", ibntx, iinfo + ii * 8)[0]
        no = struct.unpack_from("<Q", ibntx, bo + 0x60)[0]
        nl = struct.unpack_from("<H", ibntx, no)[0]
        inames.add(ibntx[no + 2 : no + 2 + nl].decode("utf-8"))
    for iid in all_stones:
        assert f"item_{iid:04d}^j" in inames, f"Missing Mega Stone icon item_{iid:04d}^j in itemdummy.arc!"
    print(f"  [PASS 8/9] All 47 Mega Stones verified at 0₽, pocket 5, in all 9 Poké Mart badge tiers + itemdummy.arc ({itex_cnt} icons)!")

    # 9. Wild Encounters
    for fname in ("encount_data_p.bin", "encount_data_e.bin"):
        eb = open(os.path.join(MOD, "bin", "field", "param", "encount", fname), "rb").read()
        r = bpl.fb_root(eb); rf, _ = bpl.fb_vtable(eb, r)
        vs, vn = bpl.fb_vec(eb, r, rf[0])
        seen_sps = set()
        for zi in range(vn):
            z = bpl.fb_tbl(eb, vs, zi); zf, _ = bpl.fb_vtable(eb, z)
            if len(zf) <= 10 or not zf[10]: continue
            svs, svn = bpl.fb_vec(eb, z, zf[10])
            total_rt = 0
            for k in range(svn):
                st = bpl.fb_tbl(eb, svs, k); sf, _ = bpl.fb_vtable(eb, st)
                rt = struct.unpack_from("<H", eb, st + sf[0])[0] if sf[0] else 0
                sp = struct.unpack_from("<H", eb, st + sf[1])[0] if sf[1] else 0
                if rt > 0:
                    total_rt += rt
                    seen_sps.add(sp)
                    assert any((sp, 0, g, 0) in cat_keys for g in (0, 1, 2)), f"{fname} zone {zi} spawns uncatalogued species {sp}"
            if total_rt > 0:
                assert total_rt == 100, f"{fname} zone {zi} rate sum {total_rt} != 100"
        for msp in mega_sps:
            assert msp in seen_sps, f"{fname} missing Mega-capable species {msp}"
    print(f"  [PASS 9/9] encount_data_p.bin & encount_data_e.bin verified (100% rate sums, all 33/33 Megas catchable!)")
    print(f"\n=== ALL 9 VERIFICATION SUITES PASSED 100% in {time.time() - t0:.1f}s! ===")


if __name__ == "__main__":
    main()
