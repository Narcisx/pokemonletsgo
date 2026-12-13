import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.abspath("tools"))
from usum_to_lgpe import GARCReader, USUM_ROM_DEFAULT

ROOT = os.path.abspath(".")
SHIELD_DIR = os.path.join(ROOT, "CopiasJuegos", "Shield_Extracted")
LGPE_ROMFS = os.path.join(ROOT, "extracted", "romfs")
OUT_MANIFEST = os.path.join(ROOT, "tools", "natdex_manifest.json")

# ---------------------------------------------------------------------------
# 1. Exact 33 non-Kanto Megas (from LGPE mega_evolution/mega_XXX.bin)
# ---------------------------------------------------------------------------
def load_mega_info():
    mega_dir = os.path.join(LGPE_ROMFS, "bin", "pokelib", "mega_evolution")
    kanto_megas = []
    non_kanto_megas = []
    all_stones = []
    for sp in range(1, 810):
        p = os.path.join(mega_dir, f"mega_{sp:03d}.bin")
        if not os.path.exists(p):
            continue
        data = open(p, "rb").read()
        if len(data) < 16:
            continue
        vals = struct.unpack_from("<8H", data, 0)
        # Check up to 2 mega entries (Charizard/Mewtwo have 2: vals[0..3] and vals[4..7])
        # Actually layout: [form1, method1, param1, 0, form2, method2, param2, 0]
        for slot_i in range(2):
            form = vals[slot_i * 4 + 0]
            method = vals[slot_i * 4 + 1]
            param = vals[slot_i * 4 + 2]
            if form == 0 and method == 0:
                continue
            info = {"species": sp, "form": form, "method": method, "stone_id": param if method == 1 else 0}
            if sp <= 151:
                kanto_megas.append(info)
            else:
                non_kanto_megas.append(info)
            if method == 1 and param > 0:
                all_stones.append((sp, form, param))
    # 15 Kanto Mega Stones are already in stock LGPE field_pocket.dat == 5!
    fp_path = os.path.join(LGPE_ROMFS, "bin", "pokelib", "item", "field_pocket.dat")
    fp = open(fp_path, "rb").read()
    # Verified stock pocket-5 Mega Stones are item IDs 656..770 with pocket==5
    kanto_stones = [i for i in range(650, min(len(fp), 780)) if fp[i] == 5]
    return kanto_megas, non_kanto_megas, kanto_stones, [x["stone_id"] for x in non_kanto_megas if x["stone_id"] > 0]


# ---------------------------------------------------------------------------
# 2. LGPE monsname_hash_param.bin (u64 species hash for poke_name_list.bin)
# ---------------------------------------------------------------------------
def load_species_hashes():
    p = os.path.join(LGPE_ROMFS, "bin", "pokelib", "personal", "monsname_hash_param.bin")
    b = open(p, "rb").read()
    root = struct.unpack_from("<I", b, 0)[0]
    vt = root - struct.unpack_from("<i", b, root)[0]
    f0 = struct.unpack_from("<H", b, vt + 4)[0]
    vec = root + f0 + struct.unpack_from("<I", b, root + f0)[0]
    cnt = struct.unpack_from("<I", b, vec)[0]
    hashes = {}
    for i in range(cnt):
        ep = vec + 4 + i * 4
        t = ep + struct.unpack_from("<I", b, ep)[0]
        tvt = t - struct.unpack_from("<i", b, t)[0]
        vtsz = struct.unpack_from("<H", b, tvt)[0]
        o_hash = struct.unpack_from("<H", b, tvt + 4)[0] if vtsz > 4 else 0
        o_sp = struct.unpack_from("<H", b, tvt + 6)[0] if vtsz > 6 else 0
        h = struct.unpack_from("<Q", b, t + o_hash)[0] if o_hash else 0
        sp = struct.unpack_from("<I", b, t + o_sp)[0] if o_sp else 0
        if sp > 0:
            hashes[sp] = h
    return hashes


# ---------------------------------------------------------------------------
# 3. USUM /a/0/9/4 Model Slots & NatDex -> DevID map
# ---------------------------------------------------------------------------
def load_usum_model_map():
    usum_slots_path = r"C:\Users\Germán\.gemini\antigravity\brain\b0a44c8e-26f1-42f1-8e20-e39667ad7c62\scratch\usum_model_slots.json"
    j = json.load(open(usum_slots_path, "r", encoding="utf-8"))
    slot_to_tag = {int(k): v for k, v in j["slot_to_tag"].items()}

    gr = GARCReader(USUM_ROM_DEFAULT, 0x34fa29c0)
    m0 = gr.read_decomp(0)
    gr.close()

    base_slot = {}
    mega_slot = {}
    nat_to_dev = {}
    for sp in range(1, 808):
        st, cnt, fl = struct.unpack_from("<HBB", m0, (sp - 1) * 4)
        base_slot[sp] = st
        tag = slot_to_tag.get(st)
        if tag and isinstance(tag, list):
            nat_to_dev[sp] = tag[0]
        else:
            # Search within sp's slots
            for s in range(st, st + cnt):
                t = slot_to_tag.get(s)
                if t and isinstance(t, list):
                    nat_to_dev[sp] = t[0]
                    break
        # Find Mega slot (fc == 51)
        for s in range(st, st + cnt):
            t = slot_to_tag.get(s)
            if t and isinstance(t, list) and t[1] == 51:
                mega_slot[sp] = s
                break
    return base_slot, mega_slot, nat_to_dev


# ---------------------------------------------------------------------------
# 4. USUM .code Icon Index Table (0x4bdd50) -> exact /a/0/6/2 entry index!
# ---------------------------------------------------------------------------
def load_usum_icon_table():
    with open(USUM_ROM_DEFAULT, "rb") as f:
        f.seek(0x6e00 + 0x200)
        code = f.read(0x5a4000)

    base = 0x4bdd50
    base_icon = {}
    form_icons = {}
    for sp in range(1, 808):
        m_idx, f_idx, fm_ptr, ff_ptr, f_cnt, ff_cnt = struct.unpack_from("<HHIIHH", code, base + sp * 16)
        base_icon[sp] = m_idx
        if fm_ptr >= 0x00100000 and f_cnt > 0:
            off = fm_ptr - 0x00100000
            if 0 <= off <= len(code) - f_cnt * 2:
                form_icons[sp] = list(struct.unpack_from(f"<{f_cnt}H", code, off))
            else:
                form_icons[sp] = [m_idx]
        else:
            form_icons[sp] = [m_idx]
    return base_icon, form_icons


# ---------------------------------------------------------------------------
# 5. USUM /a/0/7/3 Exact 965-CWAR Cry Mapping (verified bijection!)
# ---------------------------------------------------------------------------
def load_usum_cry_map(nat_to_dev):
    gr = GARCReader(USUM_ROM_DEFAULT, 0x06038340)
    # Collect all labeled CSEQs (entries 0..4367)
    labeled = []
    for i in range(4368):
        d = gr.read_raw(i)
        pos = d.find(b"LABL")
        if pos < 0:
            continue
        # Parse LABL chunk: "LABL", size(u32), count(u32), refs...
        cnt = struct.unpack_from("<I", d, pos + 8)[0]
        if cnt == 0:
            continue
        # First label string
        ref_off = struct.unpack_from("<I", d, pos + 16)[0]
        lpos = pos + 8 + ref_off
        # label struct: ref(8), str_len(u32), str...
        slen = struct.unpack_from("<I", d, lpos + 8)[0]
        lbl = d[lpos + 12 : lpos + 12 + slen].split(b"\x00")[0].decode("ascii", "replace")
        if lbl.startswith("SMF_"):
            continue
        if re.match(r"^PVXY\d+_0[1-4]$", lbl):
            continue
        labeled.append((i, lbl))
    gr.close()

    # Exact verified 965-slot bijection rule:
    # Collapse consecutive 1-apart duplicate labels (except PV025* / PV_PIKA*)
    collapsed = []
    for idx, lbl in labeled:
        if collapsed:
            prev_idx, prev_lbl = collapsed[-1]
            if lbl == prev_lbl and idx == prev_idx + 1 and not lbl.startswith("PV025") and not lbl.startswith("PV_PIKA"):
                collapsed[-1] = (idx, lbl)
                continue
        collapsed.append((idx, lbl))

    # Replace PV025 block with exact 11 slots (indices 30..40)
    cwar_labels = []
    i = 0
    while i < len(collapsed):
        lbl = collapsed[i][1]
        if lbl.startswith("PV025"):
            while i < len(collapsed) and collapsed[i][1].startswith("PV025"):
                i += 1
            for k in range(11):
                cwar_labels.append(f"PV025_{k}")
            continue
        cwar_labels.append(lbl)
        i += 1

    assert len(cwar_labels) == 965, f"Expected 965 CWAR labels, got {len(cwar_labels)}"
    lbl_to_cwar = {}
    for cwar_idx, lbl in enumerate(cwar_labels):
        if lbl not in lbl_to_cwar:
            lbl_to_cwar[lbl] = cwar_idx

    # Sanity anchor assertions
    assert lbl_to_cwar["PV001"] == 0
    assert lbl_to_cwar["PV151"] == 175
    assert lbl_to_cwar["PV448"] == 502
    assert lbl_to_cwar["PV448_M01"] == 503
    assert lbl_to_cwar["PV649"] == 713
    assert lbl_to_cwar["PVXY772"] == 901
    assert lbl_to_cwar["PVXY772_M01"] == 902

    def resolve_cry(sp, is_mega):
        # Verified Game Freak USUM CSEQ label typo around dev 821/822/823:
        # CWAR 735 (14.7KB) = Pyukumuku (771, dev 821)
        # CWAR 736 (30.2KB) = Sandygast (769, dev 822)
        # CWAR 737 (37.7KB) = Palossand (770, dev 823)
        if not is_mega and sp in (771, 769, 770):
            m = {771: (735, "PVNJ_821"), 769: (736, "PVNJ_822"), 770: (737, "PVNJ_823")}
            return m[sp]
        dev = nat_to_dev[sp]
        cands = []
        if sp <= 649:
            if is_mega:
                cands = [f"PV{sp:03d}_M01", f"PV{sp:03d}_F01", f"PV{sp:03d}"]
            else:
                cands = [f"PV{sp:03d}"]
        elif sp <= 721:
            if is_mega:
                cands = [f"PVXY{dev:03d}_M01", f"PVXY{dev:03d}_F01", f"PVXY{dev:03d}"]
            else:
                cands = [f"PVXY{dev:03d}", f"PVXY{dev:03d}_00"]
        else:
            if is_mega:
                cands = [f"PVNJ_{dev:03d}_M01", f"PVNJ_{dev:03d}_F01", f"PVNJ_{dev:03d}"]
            else:
                cands = [f"PVNJ_{dev:03d}", f"PVNJ_{dev:03d}_00"]
        for c in cands:
            if c in lbl_to_cwar:
                return lbl_to_cwar[c], c
        raise KeyError(f"Cry not found for sp={sp} dev={dev} is_mega={is_mega} tried={cands}")

    return resolve_cry


# ---------------------------------------------------------------------------
# 6. Learnsets (USUM /a/0/1/3 + LGPE 230 native animated moves + STAB fallback)
# ---------------------------------------------------------------------------
# Type IDs in LGPE personal_total (0..17):
# 0:Normal, 1:Fighting, 2:Flying, 3:Poison, 4:Ground, 5:Rock, 6:Bug, 7:Ghost, 8:Steel,
# 9:Fire, 10:Water, 11:Grass, 12:Electric, 13:Psychic, 14:Ice, 15:Dragon, 16:Dark, 17:Fairy
TYPE_FALLBACK_MOVES = {
    0:  [(1, 33), (8, 98), (18, 34), (32, 38)],       # Tackle, Quick Attack, Body Slam, Double-Edge
    1:  [(1, 2),  (12, 67), (24, 280), (40, 276)],    # Karate Chop, Low Kick, Brick Break, Superpower
    2:  [(1, 64), (12, 17), (24, 403), (40, 143)],    # Peck, Wing Attack, Air Slash, Sky Attack
    3:  [(1, 40), (12, 124), (26, 188), (40, 398)],   # Poison Sting, Sludge, Sludge Bomb, Poison Jab
    4:  [(1, 28), (14, 91), (26, 529), (40, 89)],     # Sand Attack, Dig, Drill Run, Earthquake
    5:  [(1, 88), (14, 157), (28, 157), (40, 446)],   # Rock Throw, Rock Slide, Stealth Rock
    6:  [(1, 81), (12, 41), (24, 404), (40, 224)],    # String Shot, Twineedle, X-Scissor, Megahorn
    7:  [(1, 122), (14, 101), (28, 247), (40, 492)],  # Lick, Night Shade, Shadow Ball, Foul Play
    8:  [(1, 33), (14, 231), (28, 430), (40, 231)],   # Tackle, Iron Tail, Flash Cannon
    9:  [(1, 52), (14, 172), (28, 53), (42, 126)],    # Ember, Flame Wheel, Flamethrower, Fire Blast
    10: [(1, 55), (14, 61), (28, 57), (42, 56)],      # Water Gun, Bubble Beam, Surf, Hydro Pump
    11: [(1, 22), (14, 75), (28, 202), (42, 76)],     # Vine Whip, Razor Leaf, Giga Drain, Solar Beam
    12: [(1, 84), (14, 86), (28, 85), (42, 87)],      # Thunder Shock, Thunder Wave, Thunderbolt, Thunder
    13: [(1, 93), (14, 60), (28, 94), (42, 347)],     # Confusion, Psybeam, Psychic, Calm Mind
    14: [(1, 181), (14, 62), (28, 58), (42, 59)],     # Powder Snow, Aurora Beam, Ice Beam, Blizzard
    15: [(1, 82), (14, 225), (28, 406), (42, 200)],   # Dragon Rage, Dragon Breath, Dragon Pulse, Outrage
    16: [(1, 44), (14, 242), (28, 399), (42, 492)],   # Bite, Crunch, Dark Pulse, Foul Play
    17: [(1, 1),  (14, 577), (28, 605), (42, 583)],   # Pound, Draining Kiss, Dazzling Gleam, Play Rough
}

def load_valid_lgpe_moves():
    seq_dir = os.path.join(LGPE_ROMFS, "bin", "battle", "waza", "sequence")
    valid = set()
    for fn in os.listdir(seq_dir):
        m = re.match(r"^ew(\d{3})\.bseq$", fn)
        if m:
            mid = int(m.group(1))
            if mid > 0:
                valid.add(mid)
    return valid

def load_learnsets(valid_moves):
    # Read LGPE personal_total for types of each species
    pt = open(os.path.join(LGPE_ROMFS, "bin", "pokelib", "personal", "personal_total.bin"), "rb").read()
    # Read USUM /a/0/1/3 (976 entries)
    gr = GARCReader(USUM_ROM_DEFAULT, 0x010076e0)
    learnsets = {}
    low_cnt = 0
    for sp in range(152, 808):
        e = pt[sp * 0x54 : (sp + 1) * 0x54]
        t1, t2 = e[6], e[7]
        raw = gr.read_raw(sp)
        pairs = []
        seen = set()
        for off in range(0, len(raw) - 3, 4):
            mv, lv = struct.unpack_from("<HH", raw, off)
            if mv == 0xFFFF and lv == 0xFFFF:
                break
            if mv in valid_moves and (lv, mv) not in seen:
                seen.add((lv, mv))
                pairs.append((lv, mv))
        # Ensure at least one usable Lv 1 attack move and >= 4 total moves
        has_lv1 = any(lv <= 1 for lv, _ in pairs)
        if not has_lv1 or len(pairs) < 4:
            low_cnt += 1
            fb = list(TYPE_FALLBACK_MOVES.get(t1, TYPE_FALLBACK_MOVES[0]))
            if t2 != t1:
                fb += TYPE_FALLBACK_MOVES.get(t2, [])
            existing_mvs = {mv for _, mv in pairs}
            for lv, mv in fb:
                if mv in valid_moves and mv not in existing_mvs:
                    if not has_lv1 and lv > 1:
                        pairs.append((1, mv))
                        has_lv1 = True
                    else:
                        pairs.append((lv, mv))
                    existing_mvs.add(mv)
                    if has_lv1 and len(pairs) >= 6:
                        break
        # Sort by (level, move_id) and ensure Lv <= 100
        pairs = [(min(100, lv), mv) for lv, mv in pairs]
        pairs.sort(key=lambda x: (x[0], x[1]))
        # Guarantee at least 1 move at lv 1 (in case all moves had lv >= 2)
        if not pairs:
            pairs = [(1, 33)]
        elif pairs[0][0] > 1:
            pairs.insert(0, (1, 33)) # Tackle
        learnsets[sp] = pairs
    gr.close()
    print(f"Learnsets built for 656 species (valid LGPE moves={len(valid_moves)}, fallback-assisted={low_cnt})")
    return learnsets


# ---------------------------------------------------------------------------
# 7. Shield model & icon discovery (check ALL gender suffixes for icons!)
# ---------------------------------------------------------------------------
def find_shield_assets(nat_to_dev):
    mdl_dir = os.path.join(SHIELD_DIR, "bin", "archive", "pokemon")
    ico_dir = os.path.join(SHIELD_DIR, "bin", "appli", "icon_pokemon")
    # IMPORTANT: Sword/Shield names BOTH pmXXXX_00.gfpak and poke_icon_XXXX_00*.bntx by
    # Game Freak's internal dev_id, NOT National Dex species ID!
    # - For Gen 2-5 (sp <= 649), dev_id == sp, so Shield GFPAKs drop straight into LGPE.
    # - For Gen 6-7 (sp >= 650), dev_id != sp (e.g. Honedge sp=679 has dev_id=744, while
    #   Rockruff sp=744 has dev_id=828!). For dev_id != sp we use USUM models (exact
    #   pm{sp:04d}_00 internal hashes), and look up Shield icons by dev_id!
    shield_models = {}
    for sp in range(152, 808):
        dev = nat_to_dev.get(sp, sp)
        if dev != sp:
            continue
        p = os.path.join(mdl_dir, f"pm{sp:04d}_00.gfpak")
        if os.path.exists(p):
            shield_models[sp] = os.path.relpath(p, ROOT).replace("\\", "/")

    shield_icons = {}
    for sp in range(152, 808):
        dev = nat_to_dev.get(sp, sp)
        for g in ("s", "m", "n", "f"):
            p = os.path.join(ico_dir, f"poke_icon_{dev:04d}_00{g}_n.bntx")
            if os.path.exists(p):
                shield_icons[sp] = os.path.relpath(p, ROOT).replace("\\", "/")
                break
    return shield_models, shield_icons


def main():
    kanto_megas, non_kanto_megas, kanto_stones, non_kanto_stones = load_mega_info()
    hashes = load_species_hashes()
    base_slot, mega_slot, nat_to_dev = load_usum_model_map()
    base_icon, form_icons = load_usum_icon_table()
    resolve_cry = load_usum_cry_map(nat_to_dev)
    valid_moves = load_valid_lgpe_moves()
    learnsets = load_learnsets(valid_moves)
    shield_models, shield_icons = find_shield_assets(nat_to_dev)

    all_stones = sorted(set(kanto_stones) | set(non_kanto_stones))
    print(f"Kanto Megas: {len(kanto_megas)}, Non-Kanto Megas: {len(non_kanto_megas)}, Total Mega Stones: {len(all_stones)} (Kanto={len(kanto_stones)}, NonKanto={len(non_kanto_stones)})")
    print(f"Shield models (152..807): {len(shield_models)} / 656  (USUM Dexit needed: {656 - len(shield_models)})")
    print(f"Shield icons  (152..807): {len(shield_icons)} / 656  (USUM pixel icons needed: {656 - len(shield_icons)})")

    entries = []
    # 1. All 656 Gen 2-7 base species
    for sp in range(152, 808):
        cwar_idx, cry_lbl = resolve_cry(sp, is_mega=False)
        msrc = "shield" if sp in shield_models else "usum"
        isrc = "shield" if sp in shield_icons else "usum"
        entries.append({
            "species": sp,
            "form": 0,
            "form_code": 0,
            "prefix": f"pm{sp:04d}_00",
            "is_mega": False,
            "model_source": msrc,
            "shield_model": shield_models.get(sp),
            "usum_model_slot": base_slot[sp],
            "icon_source": isrc,
            "shield_icon": shield_icons.get(sp),
            "usum_icon_idx": base_icon[sp],
            "usum_cwar_idx": cwar_idx,
            "usum_cry_label": cry_lbl,
            "species_hash": hashes[sp],
            "dev_id": nat_to_dev[sp],
        })

    # 2. All 33 non-Kanto Megas
    print("\nVerifying all 33 non-Kanto Megas:")
    for m in non_kanto_megas:
        sp = m["species"]
        fm = m["form"]  # always 1 for non-Kanto Megas!
        assert fm == 1, f"Unexpected mega form {fm} for sp={sp}"
        assert sp in mega_slot, f"Missing USUM mega_slot for sp={sp}"
        f_ic = form_icons[sp]
        assert len(f_ic) > fm, f"Missing USUM mega icon for sp={sp}: {f_ic}"
        m_icon_idx = f_ic[fm]
        cwar_idx, cry_lbl = resolve_cry(sp, is_mega=True)
        print(f"  sp={sp:3d} fm=1 (pm{sp:04d}_51): mdl_slot={mega_slot[sp]:4d} icon_idx={m_icon_idx:4d} cwar={cwar_idx:3d} ({cry_lbl}) stone={m['stone_id']}")
        entries.append({
            "species": sp,
            "form": fm,
            "form_code": 51,
            "prefix": f"pm{sp:04d}_51",
            "is_mega": True,
            "stone_id": m["stone_id"],
            "model_source": "usum",
            "shield_model": None,
            "usum_model_slot": mega_slot[sp],
            "icon_source": "usum",
            "shield_icon": None,
            "usum_icon_idx": m_icon_idx,
            "usum_cwar_idx": cwar_idx,
            "usum_cry_label": cry_lbl,
            "species_hash": hashes[sp],
            "dev_id": nat_to_dev[sp],
        })

    manifest = {
        "total_entries": len(entries),
        "kanto_mega_stones": sorted(kanto_stones),
        "non_kanto_mega_stones": sorted(non_kanto_stones),
        "all_mega_stones": all_stones,
        "entries": entries,
        "learnsets": {str(sp): learnsets[sp] for sp in range(152, 808)},
    }
    assert len(manifest["kanto_mega_stones"]) == 15
    assert len(manifest["non_kanto_mega_stones"]) == 32
    assert len(manifest["all_mega_stones"]) == 47
    assert len(entries) == 689

    with open(OUT_MANIFEST, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
    print(f"\n[OK] Wrote {OUT_MANIFEST}: {len(entries)} entries, 47 Mega Stones, 656 learnsets!")


if __name__ == "__main__":
    main()
