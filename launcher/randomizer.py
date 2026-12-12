"""
KantoLink Deterministic Randomizer Engine for Pokémon: Let's Go! (letsgo-recomp).
Generates an isolated RomFS mod per save slot from a shareable Seed Code so solo
and Co-op players can play Randomlockes with 100% identical worlds.
"""

from __future__ import annotations

import hashlib
import json
import os
import random
import shutil
import struct
import time
from pathlib import Path
from typing import Any

# Legendaries, Mythicals, and Ultra Beasts (filtered out when allow_legendaries=False)
LEGENDARY_SPECIES: set[int] = {
    144, 145, 146, 150, 151,                                # Gen 1
    243, 244, 245, 249, 250, 251,                           # Gen 2
    377, 378, 379, 380, 381, 382, 383, 384, 385, 386,       # Gen 3
    480, 481, 482, 483, 484, 485, 486, 487, 488, 489, 490, 491, 492, 493, 494,  # Gen 4 + Victini
    638, 639, 640, 641, 642, 643, 644, 645, 646, 647, 648, 649,                 # Gen 5
    716, 717, 718, 719, 720, 721,                           # Gen 6
    772, 773, 785, 786, 787, 788, 789, 790, 791, 792,       # Gen 7
    793, 794, 795, 796, 797, 798, 799, 800, 801, 802, 803, 804, 805, 806, 807,
    808, 809,                                               # Meltan / Melmetal
}

# Kanto species that have Alolan forms (form = 1) in LGPE
ALOLAN_FORM_SPECIES: set[int] = {
    19, 20, 26, 27, 28, 37, 38, 50, 51, 52, 53, 74, 75, 76, 88, 89, 103, 105,
}

# Partner personal_total.bin indices (verified from extracted/romfs/bin/pokelib/personal/personal_total.bin)
PARTNER_PIKACHU_PERSONAL_IDX = 966  # species 25, form 8
PARTNER_EEVEE_PERSONAL_IDX = 979    # species 133, form 1

# Moves that should never be randomly assigned (Struggle, Sketch, Z-Moves, special/glitch)
BANNED_MOVES: set[int] = {
    0, 165, 166, 448, 464, 557, 621,
    *range(622, 729),  # Z-Moves (622..728)
}

# Safe, buyable LGPE items for Shop randomization (verified against shop_data.bin & pokelib/item)
SAFE_SHOP_BALLS = [4, 3, 2, 8]  # Poké, Great, Ultra, Premier
SAFE_SHOP_HEALS = [17, 26, 25, 24, 23, 18, 19, 20, 21, 22, 27, 28, 29, 30, 31, 32, 33, 38, 39, 40, 41]
SAFE_SHOP_BATTLE = [55, 56, 57, 58, 59, 60, 61, 62]  # Guard Spec, Dire Hit, X-items
SAFE_SHOP_FIELD = [76, 77, 78, 79, 900, 901, 902]    # Super/Max Repel, Escape Rope, Repel, Lures
SAFE_SHOP_STONES = [80, 81, 82, 83, 84, 85, 849]     # Sun/Moon/Fire/Thunder/Water/Leaf/Ice Stone
SAFE_SHOP_BERRIES = [858, 859, 860, 861, 862, 863, 864, 865, 866]  # Razz/Nanab/Pinap berries (normal/silver/gold)
SAFE_SHOP_TMS = list(range(328, 388))  # TM01..TM60 in LGPE

DEFAULT_RANDO_OPTIONS: dict[str, Any] = {
    "pool": "kanto",               # "kanto" | "natdex"
    "allow_legendaries": False,
    "allow_alolan": True,
    "similar_bst": True,
    "wild": True,
    "wild_catch_boost": True,
    "route1_starter": True,
    "partner_random": False,
    "gifts_statics": True,
    "trainers": True,
    "trainer_level_mult": "1.0",   # "1.0" | "1.15" | "1.25"
    "learnsets": True,
    "prefer_stab": True,
    "random_types": False,
    "random_stats": False,
    "tm_compat": "keep",           # "keep" | "random" | "all"
    "evolutions": False,
    "fix_trade_evos": True,
    "shops": True,
}

# Bit layout for deterministic Seed Code encoding (KL1-<8HEX>-<FLAGS_BASE36>-<CHK2>)
_BOOL_KEYS = [
    "allow_legendaries",  # bit 0
    "allow_alolan",       # bit 1
    "similar_bst",        # bit 2
    "wild",               # bit 3
    "wild_catch_boost",   # bit 4
    "route1_starter",     # bit 5
    "partner_random",     # bit 6
    "gifts_statics",      # bit 7
    "trainers",           # bit 8
    "learnsets",          # bit 9
    "prefer_stab",        # bit 10
    "random_types",       # bit 11
    "random_stats",       # bit 12
    "evolutions",         # bit 13
    "fix_trade_evos",     # bit 14
    "shops",              # bit 15
]
_POOL_VALUES = ["kanto", "natdex"]
_LEVEL_MULTS = ["1.0", "1.15", "1.25"]
_TM_VALUES = ["keep", "random", "all"]


def _to_base36(n: int) -> str:
    chars = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    if n == 0:
        return "0"
    out = []
    while n > 0:
        n, r = divmod(n, 36)
        out.append(chars[r])
    return "".join(reversed(out))


def normalize_options(opts: dict[str, Any] | None) -> dict[str, Any]:
    out = dict(DEFAULT_RANDO_OPTIONS)
    if not opts:
        return out
    for k in _BOOL_KEYS:
        if k in opts:
            out[k] = bool(opts[k])
    if opts.get("pool") in _POOL_VALUES:
        out["pool"] = opts["pool"]
    if str(opts.get("trainer_level_mult", "")) in _LEVEL_MULTS:
        out["trainer_level_mult"] = str(opts["trainer_level_mult"])
    if opts.get("tm_compat") in _TM_VALUES:
        out["tm_compat"] = opts["tm_compat"]
    return out


def encode_seed_code(seed: int, options: dict[str, Any]) -> str:
    opts = normalize_options(options)
    seed_u32 = int(seed) & 0xFFFFFFFF
    bits = 0
    for i, k in enumerate(_BOOL_KEYS):
        if opts[k]:
            bits |= (1 << i)
    pool_i = _POOL_VALUES.index(opts["pool"])
    lvl_i = _LEVEL_MULTS.index(opts["trainer_level_mult"])
    tm_i = _TM_VALUES.index(opts["tm_compat"])
    packed = bits | (pool_i << 16) | (lvl_i << 18) | (tm_i << 20)
    core = f"KL1-{seed_u32:08X}-{_to_base36(packed)}"
    chk = hashlib.sha256(core.encode("ascii")).hexdigest()[:2].upper()
    return f"{core}-{chk}"


def decode_seed_code(code: str) -> tuple[int, dict[str, Any]]:
    raw = (code or "").strip().upper()
    parts = raw.split("-")
    if len(parts) != 4 or parts[0] != "KL1":
        raise ValueError("Formato de código inválido. Debe empezar por KL1-XXXXXXXX-...")
    core = "-".join(parts[:3])
    expected_chk = hashlib.sha256(core.encode("ascii")).hexdigest()[:2].upper()
    if parts[3] != expected_chk:
        raise ValueError("El código de semilla tiene un error de escritura (checksum incorrecto).")
    try:
        seed_u32 = int(parts[1], 16) & 0xFFFFFFFF
        packed = int(parts[2], 36)
    except ValueError as e:
        raise ValueError("El código de semilla contiene caracteres no válidos.") from e

    opts = dict(DEFAULT_RANDO_OPTIONS)
    for i, k in enumerate(_BOOL_KEYS):
        opts[k] = bool((packed >> i) & 1)
    pool_i = (packed >> 16) & 0x3
    lvl_i = (packed >> 18) & 0x3
    tm_i = (packed >> 20) & 0x3
    if pool_i >= len(_POOL_VALUES) or lvl_i >= len(_LEVEL_MULTS) or tm_i >= len(_TM_VALUES):
        raise ValueError("Opciones desconocidas en el código de semilla.")
    opts["pool"] = _POOL_VALUES[pool_i]
    opts["trainer_level_mult"] = _LEVEL_MULTS[lvl_i]
    opts["tm_compat"] = _TM_VALUES[tm_i]
    return seed_u32, opts


# ---------------------------------------------------------------------------
# FlatBuffer Helpers (in-place patching)
# ---------------------------------------------------------------------------

def _fb_root(buf: bytearray | bytes) -> int:
    return struct.unpack_from("<I", buf, 0)[0]


def _fb_vtable(buf: bytearray | bytes, tab: int) -> list[int]:
    voff = tab - struct.unpack_from("<i", buf, tab)[0]
    vlen = struct.unpack_from("<H", buf, voff)[0]
    n = (vlen - 4) // 2
    return [struct.unpack_from("<H", buf, voff + 4 + i * 2)[0] for i in range(n)]


def _fb_vec(buf: bytearray | bytes, tab: int, field_off: int) -> tuple[int, int]:
    p = tab + field_off
    voff = p + struct.unpack_from("<I", buf, p)[0]
    vlen = struct.unpack_from("<I", buf, voff)[0]
    return voff + 4, vlen


def _fb_tbl(buf: bytearray | bytes, vec_start: int, idx: int) -> int:
    p = vec_start + idx * 4
    return p + struct.unpack_from("<I", buf, p)[0]


# ---------------------------------------------------------------------------
# Game Data Loading Helpers
# ---------------------------------------------------------------------------

def _load_personal_stats_and_types(personal_bytes: bytes) -> tuple[dict[int, int], dict[int, tuple[int, int]]]:
    """Return ({species: bst}, {species: (type1, type2)}) for all 980 entries."""
    bsts: dict[int, int] = {}
    types: dict[int, tuple[int, int]] = {}
    count = len(personal_bytes) // 0x54
    for i in range(count):
        off = i * 0x54
        stats = struct.unpack_from("<6B", personal_bytes, off)
        bsts[i] = sum(stats)
        types[i] = (personal_bytes[off + 6], personal_bytes[off + 7])
    return bsts, types


def _load_valid_moves(waza_bytes: bytes) -> list[dict[str, int]]:
    """Parse waza_data.bin and return all usable LGPE moves (1..742, excluding Z-moves/banned)."""
    _, count = struct.unpack_from("<2sH", waza_bytes, 0)
    moves: list[dict[str, int]] = []
    for mid in range(1, count):
        if mid in BANNED_MOVES:
            continue
        off = struct.unpack_from("<I", waza_bytes, 4 + mid * 4)[0]
        if off + 8 > len(waza_bytes):
            continue
        tp, cat, pwr, acc, pp = waza_bytes[off + 0], waza_bytes[off + 2], waza_bytes[off + 3], waza_bytes[off + 4], waza_bytes[off + 5]
        if pp < 5 or tp >= 18 or cat not in (0, 1, 2):
            continue
        moves.append({"id": mid, "type": tp, "cat": cat, "power": pwr, "acc": acc, "pp": pp})
    return moves


def _build_species_pool(base_dir: Path, opts: dict[str, Any], bsts: dict[int, int]) -> list[int]:
    """Return sorted list of valid species IDs for the chosen pool."""
    use_natdex = (opts["pool"] == "natdex") and (base_dir / "mods" / "national_dex" / "romfs").is_dir()
    max_sp = 809 if use_natdex else 151
    allow_leg = bool(opts["allow_legendaries"])

    pool: list[int] = []
    for sp in range(1, max_sp + 1):
        if bsts.get(sp, 0) <= 0:
            continue
        if not allow_leg and sp in LEGENDARY_SPECIES:
            continue
        pool.append(sp)
    return pool


def _pick_species(
    rng: random.Random,
    orig_sp: int,
    pool: list[int],
    bsts: dict[int, int],
    similar_bst: bool,
    exclude: set[int] | None = None,
) -> int:
    if not pool:
        return orig_sp
    if not similar_bst or orig_sp not in bsts or bsts[orig_sp] <= 0:
        candidates = [s for s in pool if not exclude or s not in exclude]
        return rng.choice(candidates or pool)

    target = bsts[orig_sp]
    for tol in (0.16, 0.25, 0.40):
        lo = target * (1.0 - tol)
        hi = target * (1.0 + tol)
        cands = [s for s in pool if lo <= bsts.get(s, 0) <= hi and (not exclude or s not in exclude)]
        if len(cands) >= 3:
            return rng.choice(cands)
    cands = [s for s in pool if not exclude or s not in exclude]
    return rng.choice(cands or pool)


def _pick_form_for_species(rng: random.Random, sp: int, allow_alolan: bool) -> int:
    if allow_alolan and sp in ALOLAN_FORM_SPECIES and rng.random() < 0.25:
        return 1
    return 0


def _sub_rng(seed: int, salt: str) -> random.Random:
    h = hashlib.sha256(f"{seed}:{salt}".encode("utf-8")).digest()
    return random.Random(int.from_bytes(h[:8], "little"))


# ---------------------------------------------------------------------------
# Main Generator
# ---------------------------------------------------------------------------

def generate_randomized_mod(
    base_dir: Path,
    out_mod_dir: Path,
    seed: int,
    options: dict[str, Any],
) -> dict[str, Any]:
    t0 = time.perf_counter()
    opts = normalize_options(options)
    seed_u32 = int(seed) & 0xFFFFFFFF
    seed_code = encode_seed_code(seed_u32, opts)

    ex_bin = base_dir / "extracted" / "romfs" / "bin"
    if not ex_bin.is_dir():
        raise RuntimeError(f"No se encontró extracted/romfs/bin en {base_dir}")

    natdex_available = (base_dir / "mods" / "national_dex" / "romfs").is_dir()
    if opts["pool"] == "natdex" and not natdex_available:
        raise RuntimeError("Has seleccionado Pokédex Nacional (809), pero el mod mods/national_dex no está instalado.")

    # Load clean reference tables
    personal_src = (ex_bin / "pokelib" / "personal" / "personal_total.bin").read_bytes()
    personal_ba = bytearray(personal_src)
    bsts, orig_types = _load_personal_stats_and_types(personal_src)

    waza_src = (ex_bin / "pokelib" / "waza" / "waza_data.bin").read_bytes()
    valid_moves = _load_valid_moves(waza_src)
    damaging_moves = [m for m in valid_moves if m["cat"] in (1, 2) and m["power"] >= 25]
    early_damaging = [m for m in damaging_moves if 35 <= m["power"] <= 70]
    moves_by_type: dict[int, list[dict[str, int]]] = {}
    for m in valid_moves:
        moves_by_type.setdefault(m["type"], []).append(m)

    pool = _build_species_pool(base_dir, opts, bsts)
    max_sp = 809 if opts["pool"] == "natdex" else 151

    # Prepare clean output directory
    if out_mod_dir.exists():
        shutil.rmtree(out_mod_dir)
    out_romfs = out_mod_dir / "romfs" / "bin"
    out_romfs.mkdir(parents=True, exist_ok=True)

    stats_summary: dict[str, Any] = {
        "pool_size": len(pool),
        "wild_slots": 0,
        "trainers_patched": 0,
        "trainer_pokes": 0,
        "learnsets_written": 0,
        "evolutions_patched": 0,
        "shops_patched": 0,
        "gifts_statics_patched": 0,
        "route1_starter_id": 0,
        "files_written": 0,
    }

    # --- 1. Personal Data (Types, Base Stats, TMs, Catch Rate Boost, Partner Randomization) ---
    personal_dirty = False
    cur_types = dict(orig_types)
    p_rng = _sub_rng(seed_u32, "personal")

    target_personal_indices = list(range(1, max_sp + 1))
    # Include Alolan / regional form indices if present
    for sp in ALOLAN_FORM_SPECIES:
        if sp <= max_sp:
            fidx = struct.unpack_from("<H", personal_ba, sp * 0x54 + 0x1C)[0]
            if fidx > 0 and fidx * 0x54 + 0x54 <= len(personal_ba):
                target_personal_indices.append(fidx)
    if opts["partner_random"]:
        target_personal_indices.extend([PARTNER_PIKACHU_PERSONAL_IDX, PARTNER_EEVEE_PERSONAL_IDX])

    if opts["random_types"] or opts["random_stats"] or opts["tm_compat"] != "keep" or opts["wild_catch_boost"] or opts["partner_random"]:
        personal_dirty = True
        for idx in sorted(set(target_personal_indices)):
            off = idx * 0x54
            is_partner = idx in (PARTNER_PIKACHU_PERSONAL_IDX, PARTNER_EEVEE_PERSONAL_IDX)

            # Types
            if opts["random_types"] or (is_partner and opts["partner_random"]):
                t1 = p_rng.randint(0, 17)
                t2 = p_rng.randint(0, 17) if p_rng.random() < 0.50 else t1
                personal_ba[off + 6] = t1
                personal_ba[off + 7] = t2
                cur_types[idx] = (t1, t2)

            # Base stats (BST-preserving redistribution for fair gameplay)
            if opts["random_stats"] or (is_partner and opts["partner_random"]):
                orig_s = struct.unpack_from("<6B", personal_ba, off)
                total = sum(orig_s)
                if total >= 150:
                    weights = [p_rng.uniform(0.45, 1.85) for _ in range(6)]
                    wsum = sum(weights)
                    new_s = [max(25, min(200, int(round(total * w / wsum)))) for w in weights]
                    # Adjust delta gently to keep BST close
                    diff = total - sum(new_s)
                    for k in range(abs(diff)):
                        j = k % 6
                        step = 1 if diff > 0 else -1
                        if 25 <= new_s[j] + step <= 200:
                            new_s[j] += step
                    struct.pack_into("<6B", personal_ba, off, *new_s)

            # Catch rate boost so random early legendaries/evolutions are catchable
            if opts["wild_catch_boost"]:
                cr = personal_ba[off + 8]
                if 0 < cr < 45:
                    personal_ba[off + 8] = 45

            # TM compatibility (60 TMs across bytes 0x28..0x2F)
            if opts["tm_compat"] == "all":
                struct.pack_into("<II", personal_ba, off + 0x28, 0xFFFFFFFF, 0x0FFFFFFF)
            elif opts["tm_compat"] == "random":
                lo = 0
                hi = 0
                for b in range(32):
                    if p_rng.random() < 0.45:
                        lo |= (1 << b)
                for b in range(28):
                    if p_rng.random() < 0.45:
                        hi |= (1 << b)
                struct.pack_into("<II", personal_ba, off + 0x28, lo, hi)

    if personal_dirty:
        p_out = out_romfs / "pokelib" / "personal" / "personal_total.bin"
        p_out.parent.mkdir(parents=True, exist_ok=True)
        p_out.write_bytes(personal_ba)
        stats_summary["files_written"] += 1

    # --- 2. Move Learnsets (bin/pokelib/waza_oboe/wot_XXX.bin) ---
    # Loaded natively for ALL species 1..809 + forms by waza_oboe_load_hook in runtime/fnhook.c!
    if opts["learnsets"] or opts["partner_random"]:
        m_rng = _sub_rng(seed_u32, "learnsets")
        wot_dir = out_romfs / "pokelib" / "waza_oboe"
        wot_dir.mkdir(parents=True, exist_ok=True)

        learn_targets: list[int] = []
        if opts["learnsets"]:
            learn_targets.extend(range(1, max_sp + 1))
            for sp in ALOLAN_FORM_SPECIES:
                if sp <= max_sp:
                    fidx = struct.unpack_from("<H", personal_src, sp * 0x54 + 0x1C)[0]
                    if fidx > 0:
                        learn_targets.append(fidx)
        if opts["partner_random"] or opts["learnsets"]:
            learn_targets.extend([PARTNER_PIKACHU_PERSONAL_IDX, PARTNER_EEVEE_PERSONAL_IDX])

        levels_template = [1, 1, 1, 5, 9, 13, 17, 21, 25, 29, 33, 37, 42, 47, 52, 58, 64]
        for idx in sorted(set(learn_targets)):
            t1, t2 = cur_types.get(idx, (0, 0))
            stab_pool = moves_by_type.get(t1, []) + (moves_by_type.get(t2, []) if t2 != t1 else [])
            stab_dmg = [m for m in stab_pool if m["cat"] in (1, 2) and m["power"] >= 25]

            used: set[int] = set()
            pairs: list[tuple[int, int]] = []
            for pos, lv in enumerate(levels_template):
                # Guarantee first 2 Lv1 moves are solid early damaging moves (no softlocks!)
                if pos == 0:
                    cands = [m for m in (stab_dmg if opts["prefer_stab"] and stab_dmg else early_damaging) if m["id"] not in used and m["power"] <= 75]
                    if not cands:
                        cands = [m for m in early_damaging if m["id"] not in used]
                elif pos == 1:
                    cands = [m for m in early_damaging if m["id"] not in used]
                else:
                    want_stab = opts["prefer_stab"] and stab_pool and (m_rng.random() < 0.38)
                    src_pool = stab_pool if want_stab else valid_moves
                    cands = [m for m in src_pool if m["id"] not in used]
                    if not cands:
                        cands = [m for m in valid_moves if m["id"] not in used]
                chosen = m_rng.choice(cands)
                used.add(chosen["id"])
                pairs.append((chosen["id"], lv))

            buf = bytearray()
            for mid, lv in pairs:
                buf.extend(struct.pack("<HH", mid, lv))
            buf.extend(struct.pack("<HH", 0xFFFF, 0xFFFF))
            (wot_dir / f"wot_{idx:03d}.bin").write_bytes(buf)
            stats_summary["learnsets_written"] += 1
            stats_summary["files_written"] += 1

    # --- 3. Wild Encounters (encount_data_p.bin & encount_data_e.bin) + Route 1 Starter ---
    if opts["wild"] or opts["route1_starter"]:
        w_rng = _sub_rng(seed_u32, "wild")
        enc_out_dir = out_romfs / "field" / "param" / "encount"
        enc_out_dir.mkdir(parents=True, exist_ok=True)

        # Pick the guaranteed Route 1 Starter deterministically (prefer 280..420 BST if similar_bst)
        route1_starter_sp = 0
        if opts["route1_starter"]:
            starter_cands = [s for s in pool if 270 <= bsts.get(s, 0) <= 420] if opts["similar_bst"] else pool
            route1_starter_sp = w_rng.choice(starter_cands or pool)
            stats_summary["route1_starter_id"] = route1_starter_sp

        # Pre-generate zone replacements so Pikachu & Eevee tables stay 100% consistent
        enc_p_raw = (ex_bin / "field" / "param" / "encount" / "encount_data_p.bin").read_bytes()
        r0 = _fb_root(enc_p_raw)
        rf0 = _fb_vtable(enc_p_raw, r0)
        vs0, vn0 = _fb_vec(enc_p_raw, r0, rf0[0])

        # Build deterministic species map per (zone_idx, field_idx, slot_idx)
        table_fields = (10, 18, 23, 28, 33, 41)
        zone_plan: dict[tuple[int, int, int], tuple[int, int]] = {}
        if opts["wild"]:
            for zi in range(vn0):
                z = _fb_tbl(enc_p_raw, vs0, zi)
                zf = _fb_vtable(enc_p_raw, z)
                for fi in table_fields:
                    if len(zf) <= fi or not zf[fi]:
                        continue
                    svs, svn = _fb_vec(enc_p_raw, z, zf[fi])
                    used_in_table: set[int] = set()
                    for k in range(svn):
                        st = _fb_tbl(enc_p_raw, svs, k)
                        sf = _fb_vtable(enc_p_raw, st)
                        if len(sf) < 2 or not sf[0] or not sf[1]:
                            continue
                        rate = struct.unpack_from("<H", enc_p_raw, st + sf[0])[0]
                        orig_sp = struct.unpack_from("<H", enc_p_raw, st + sf[1])[0]
                        if rate == 0 or orig_sp == 0:
                            continue
                        new_sp = _pick_species(w_rng, orig_sp, pool, bsts, opts["similar_bst"], used_in_table)
                        used_in_table.add(new_sp)
                        new_fm = _pick_form_for_species(w_rng, new_sp, opts["allow_alolan"])
                        zone_plan[(zi, fi, k)] = (new_sp, new_fm)

        for fname in ("encount_data_p.bin", "encount_data_e.bin"):
            src_path = ex_bin / "field" / "param" / "encount" / fname
            if not src_path.exists():
                continue
            ba = bytearray(src_path.read_bytes())
            r = _fb_root(ba)
            rf = _fb_vtable(ba, r)
            vs, vn = _fb_vec(ba, r, rf[0])

            for zi in range(vn):
                z = _fb_tbl(ba, vs, zi)
                zf = _fb_vtable(ba, z)
                for fi in table_fields:
                    if len(zf) <= fi or not zf[fi]:
                        continue
                    svs, svn = _fb_vec(ba, z, zf[fi])
                    active_slots: list[tuple[int, int, list[int]]] = []
                    for k in range(svn):
                        st = _fb_tbl(ba, svs, k)
                        sf = _fb_vtable(ba, st)
                        if len(sf) < 2 or not sf[0] or not sf[1]:
                            continue
                        rate = struct.unpack_from("<H", ba, st + sf[0])[0]
                        orig_sp = struct.unpack_from("<H", ba, st + sf[1])[0]
                        if rate == 0 or orig_sp == 0:
                            continue
                        active_slots.append((k, st, sf))
                        if opts["wild"] and (zi, fi, k) in zone_plan:
                            new_sp, new_fm = zone_plan[(zi, fi, k)]
                            struct.pack_into("<H", ba, st + sf[1], new_sp)
                            if len(sf) > 2 and sf[2]:
                                struct.pack_into("<H", ba, st + sf[2], new_fm)
                            if fname == "encount_data_p.bin":
                                stats_summary["wild_slots"] += 1

                    # Guarantee Route 1 (Zone 18) Ground slot 0 is the chosen Random Starter!
                    if opts["route1_starter"] and route1_starter_sp > 0 and zi == 18 and fi == 10 and active_slots:
                        _, st0, sf0 = active_slots[0]
                        struct.pack_into("<H", ba, st0 + sf0[1], route1_starter_sp)
                        if len(sf0) > 2 and sf0[2]:
                            struct.pack_into("<H", ba, st0 + sf0[2], 0)
                        # Give slot 0 a generous 45% rate and split remaining 55% cleanly across other slots
                        if len(active_slots) >= 2:
                            struct.pack_into("<H", ba, st0 + sf0[0], 45)
                            rem_n = len(active_slots) - 1
                            base_r = 55 // rem_n
                            extra = 55 - base_r * rem_n
                            for idx_o, (_, sto, sfo) in enumerate(active_slots[1:]):
                                struct.pack_into("<H", ba, sto + sfo[0], base_r + (1 if idx_o < extra else 0))

            (enc_out_dir / fname).write_bytes(ba)
            stats_summary["files_written"] += 1

    # --- 4. Trainers (bin/trainer/trainer_poke/trainer_poke_XXX.bin) ---
    if opts["trainers"] or opts["trainer_level_mult"] != "1.0":
        t_rng = _sub_rng(seed_u32, "trainers")
        tp_src_dir = ex_bin / "trainer" / "trainer_poke"
        tp_out_dir = out_romfs / "trainer" / "trainer_poke"
        tp_out_dir.mkdir(parents=True, exist_ok=True)
        lvl_mult = float(opts["trainer_level_mult"])

        for p in sorted(tp_src_dir.glob("trainer_poke_*.bin")):
            ba = bytearray(p.read_bytes())
            cnt = len(ba) // 40
            if cnt == 0:
                continue
            changed = False
            for k in range(cnt):
                off = k * 40
                lv = struct.unpack_from("<H", ba, off + 0x16)[0]
                orig_sp = struct.unpack_from("<H", ba, off + 0x18)[0]
                if orig_sp == 0 or lv == 0:
                    continue

                if lvl_mult != 1.0:
                    new_lv = max(1, min(100, int(round(lv * lvl_mult))))
                    struct.pack_into("<H", ba, off + 0x16, new_lv)
                    changed = True

                if opts["trainers"]:
                    new_sp = _pick_species(t_rng, orig_sp, pool, bsts, opts["similar_bst"])
                    new_fm = _pick_form_for_species(t_rng, new_sp, opts["allow_alolan"])
                    struct.pack_into("<H", ba, off + 0x18, new_sp)
                    struct.pack_into("<H", ba, off + 0x1A, new_fm)
                    # Clear held Mega Stone so incompatible species doesn't glitch
                    struct.pack_into("<H", ba, off + 0x1C, 0)
                    # Assign 2..4 clean level-appropriate moves matching new species' types
                    t1, t2 = cur_types.get(new_sp, (0, 0))
                    stab_pool = [m for m in (moves_by_type.get(t1, []) + (moves_by_type.get(t2, []) if t2 != t1 else [])) if m["cat"] in (1, 2)]
                    max_pwr = 65 if lv < 16 else (95 if lv < 35 else 200)
                    n_mvs = 2 if lv < 12 else (3 if lv < 25 else 4)
                    picked: list[int] = []
                    for mi in range(n_mvs):
                        use_stab = stab_pool and (mi == 0 or t_rng.random() < 0.45)
                        src_m = stab_pool if use_stab else damaging_moves
                        cands = [m["id"] for m in src_m if m["id"] not in picked and m["power"] <= max_pwr]
                        if not cands:
                            cands = [m["id"] for m in damaging_moves if m["id"] not in picked]
                        picked.append(t_rng.choice(cands))
                    while len(picked) < 4:
                        picked.append(0)
                    struct.pack_into("<4H", ba, off + 0x20, *picked)
                    stats_summary["trainer_pokes"] += 1
                    changed = True

            if changed:
                (tp_out_dir / p.name).write_bytes(ba)
                stats_summary["trainers_patched"] += 1
                stats_summary["files_written"] += 1

    # --- 5. Gifts, Static Encounters & NPC Trades (script_event_data/) ---
    if opts["gifts_statics"]:
        g_rng = _sub_rng(seed_u32, "gifts_statics")
        sed_out = out_romfs / "script_event_data"
        sed_out.mkdir(parents=True, exist_ok=True)

        # 5a. add_poke.bin (skip [0] Partner Pikachu & [1] Partner Eevee!)
        ap_ba = bytearray((ex_bin / "script_event_data" / "add_poke.bin").read_bytes())
        for i in range(2, len(ap_ba) // 32):
            off = i * 32
            orig_sp = struct.unpack_from("<H", ap_ba, off + 8)[0]
            if orig_sp == 0:
                continue
            new_sp = _pick_species(g_rng, orig_sp, pool, bsts, opts["similar_bst"])
            new_fm = _pick_form_for_species(g_rng, new_sp, opts["allow_alolan"])
            struct.pack_into("<H", ap_ba, off + 8, new_sp)
            ap_ba[off + 10] = new_fm
            stats_summary["gifts_statics_patched"] += 1
        (sed_out / "add_poke.bin").write_bytes(ap_ba)
        stats_summary["files_written"] += 1

        # 5b. event_encount.bin (skip [0..1] intro Pikachu/Eevee; randomize Birds, Mewtwo, Snorlax, Voltorb, Electrode)
        ee_ba = bytearray((ex_bin / "script_event_data" / "event_encount.bin").read_bytes())
        for i in range(2, len(ee_ba) // 64):
            off = i * 64
            orig_sp = struct.unpack_from("<H", ee_ba, off + 8)[0]
            if orig_sp == 0:
                continue
            # Keep Legendaries as Legendaries if allow_legendaries is on, else match BST
            if orig_sp in LEGENDARY_SPECIES and opts["allow_legendaries"]:
                leg_pool = [s for s in pool if s in LEGENDARY_SPECIES]
                new_sp = g_rng.choice(leg_pool or pool)
            else:
                new_sp = _pick_species(g_rng, orig_sp, pool, bsts, opts["similar_bst"])
            new_fm = _pick_form_for_species(g_rng, new_sp, opts["allow_alolan"])
            struct.pack_into("<H", ee_ba, off + 8, new_sp)
            ee_ba[off + 10] = new_fm
            # Give 4 strong valid moves
            t1, t2 = cur_types.get(new_sp, (0, 0))
            stab_m = [m for m in (moves_by_type.get(t1, []) + (moves_by_type.get(t2, []) if t2 != t1 else [])) if m["cat"] in (1, 2)]
            picked = []
            for mi in range(4):
                cands = [m["id"] for m in (stab_m if mi < 2 and stab_m else damaging_moves) if m["id"] not in picked]
                picked.append(g_rng.choice(cands or [33]))
            struct.pack_into("<4H", ee_ba, off + 0x20, *picked)
            stats_summary["gifts_statics_patched"] += 1
        (sed_out / "event_encount.bin").write_bytes(ee_ba)
        stats_summary["files_written"] += 1

        # 5c. field_trade_data.bin (randomize offered Pokémon)
        ft_ba = bytearray((ex_bin / "script_event_data" / "field_trade_data.bin").read_bytes())
        for i in range(len(ft_ba) // 0x58):
            off = i * 0x58
            orig_sp = struct.unpack_from("<H", ft_ba, off + 8)[0]
            if orig_sp == 0:
                continue
            new_sp = _pick_species(g_rng, orig_sp, pool, bsts, opts["similar_bst"])
            new_fm = _pick_form_for_species(g_rng, new_sp, opts["allow_alolan"])
            struct.pack_into("<HH", ft_ba, off + 8, new_sp, new_fm)
            stats_summary["gifts_statics_patched"] += 1
        (sed_out / "field_trade_data.bin").write_bytes(ft_ba)
        stats_summary["files_written"] += 1

    # --- 6. Evolutions (bin/pokelib/evolution/evo_XXX.bin) ---
    if opts["evolutions"] or opts["fix_trade_evos"]:
        e_rng = _sub_rng(seed_u32, "evolutions")
        evo_src_dir = ex_bin / "pokelib" / "evolution"
        evo_out_dir = out_romfs / "pokelib" / "evolution"
        evo_out_dir.mkdir(parents=True, exist_ok=True)

        for sp in range(1, max_sp + 1):
            src_evo = evo_src_dir / f"evo_{sp:03d}.bin"
            if not src_evo.exists():
                continue
            ba = bytearray(src_evo.read_bytes())
            changed = False
            for k in range(len(ba) // 8):
                method, arg, target, form, lv = struct.unpack_from("<HHHBB", ba, k * 8)
                if method == 0 or target == 0:
                    continue
                if opts["fix_trade_evos"] and method in (5, 6, 7):
                    # Convert Trade evolution -> Level 36 evolution
                    method = 4
                    arg = 0
                    lv = 36
                    changed = True
                if opts["evolutions"]:
                    new_target = _pick_species(e_rng, target, pool, bsts, opts["similar_bst"], exclude={sp})
                    target = new_target
                    form = 0xFF
                    changed = True
                if changed:
                    struct.pack_into("<HHHBB", ba, k * 8, method, arg, target, form, lv)
            if changed:
                (evo_out_dir / src_evo.name).write_bytes(ba)
                stats_summary["evolutions_patched"] += 1
                stats_summary["files_written"] += 1

    # --- 7. Shops (bin/app/shop/shop_data.bin) ---
    if opts["shops"]:
        s_rng = _sub_rng(seed_u32, "shops")
        nd_shop = base_dir / "mods" / "national_dex" / "romfs" / "bin" / "app" / "shop" / "shop_data.bin"
        shop_src_path = nd_shop if (opts["pool"] == "natdex" and nd_shop.exists()) else (ex_bin / "app" / "shop" / "shop_data.bin")
        shop_ba = bytearray(shop_src_path.read_bytes())
        r = _fb_root(shop_ba)
        rf = _fb_vtable(shop_ba, r)

        all_shop_items = (
            SAFE_SHOP_BALLS + SAFE_SHOP_HEALS + SAFE_SHOP_BATTLE
            + SAFE_SHOP_FIELD + SAFE_SHOP_STONES + SAFE_SHOP_BERRIES + SAFE_SHOP_TMS
        )

        # Preserve Mega Stones (656..684, 752..770) in NatDex shops while randomizing regular slots
        def _is_mega_stone(it_id: int) -> bool:
            return (656 <= it_id <= 684) or (752 <= it_id <= 770)

        # Field 0: Single shops (e.g. Celadon TM/Special shop)
        if len(rf) > 0 and rf[0]:
            vs, vn = _fb_vec(shop_ba, r, rf[0])
            for i in range(vn):
                elem = _fb_tbl(shop_ba, vs, i)
                ef = _fb_vtable(shop_ba, elem)
                if len(ef) > 1 and ef[1]:
                    iv_pos, iv_len = _fb_vec(shop_ba, elem, ef[1])
                    if 0 < iv_len < 128 and iv_pos + iv_len * 4 <= len(shop_ba):
                        orig_items = [struct.unpack_from("<I", shop_ba, iv_pos + j * 4)[0] for j in range(iv_len)]
                        rand_indices = [j for j, it in enumerate(orig_items) if not _is_mega_stone(it)]
                        if rand_indices:
                            chosen = s_rng.sample(all_shop_items, k=min(len(rand_indices), len(all_shop_items)))
                            for j, it in zip(rand_indices, chosen):
                                struct.pack_into("<I", shop_ba, iv_pos + j * 4, it)
                            stats_summary["shops_patched"] += 1

        # Field 1: MultiShop (9 badge tiers of Poké Marts)
        if len(rf) > 1 and rf[1]:
            vs, vn = _fb_vec(shop_ba, r, rf[1])
            for i in range(vn):
                elem = _fb_tbl(shop_ba, vs, i)
                ef = _fb_vtable(shop_ba, elem)
                if len(ef) > 1 and ef[1]:
                    tvs, tvn = _fb_vec(shop_ba, elem, ef[1])
                    for t_idx in range(tvn):
                        tier_tbl = _fb_tbl(shop_ba, tvs, t_idx)
                        tf = _fb_vtable(shop_ba, tier_tbl)
                        if len(tf) > 0 and tf[0]:
                            iv_pos, iv_len = _fb_vec(shop_ba, tier_tbl, tf[0])
                            if 0 < iv_len < 128 and iv_pos + iv_len * 4 <= len(shop_ba):
                                orig_items = [struct.unpack_from("<I", shop_ba, iv_pos + j * 4)[0] for j in range(iv_len)]
                                rand_indices = [j for j, it in enumerate(orig_items) if not _is_mega_stone(it)]
                                if rand_indices:
                                    chosen: list[int] = []
                                    # Always keep Poké Ball (4) & Potion (17) in first slots so player never softlocks!
                                    if len(rand_indices) >= 1:
                                        chosen.append(4)
                                    if len(rand_indices) >= 2:
                                        chosen.append(17 if t_idx < 3 else 26)
                                    rem_pool = [x for x in all_shop_items if x not in chosen]
                                    need = len(rand_indices) - len(chosen)
                                    chosen.extend(s_rng.sample(rem_pool, k=min(need, len(rem_pool))))
                                    for j, it in zip(rand_indices, chosen):
                                        struct.pack_into("<I", shop_ba, iv_pos + j * 4, it)
                                    stats_summary["shops_patched"] += 1

        shop_out = out_romfs / "app" / "shop" / "shop_data.bin"
        shop_out.parent.mkdir(parents=True, exist_ok=True)
        shop_out.write_bytes(shop_ba)
        stats_summary["files_written"] += 1

    duration_s = round(time.perf_counter() - t0, 2)
    meta = {
        "seed": seed_u32,
        "seed_code": seed_code,
        "options": opts,
        "summary": stats_summary,
        "generated_at": time.strftime("%Y-%m-%d %H:%M:%S"),
        "duration_s": duration_s,
    }
    (out_mod_dir / "rando_meta.json").write_text(json.dumps(meta, indent=2, ensure_ascii=False), encoding="utf-8")
    return meta
