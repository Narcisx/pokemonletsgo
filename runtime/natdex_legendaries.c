// Post-Elite Four Static Legendary, Mythical & Ultra Beast Rotation (National Dex).
// When Articuno/Zapdos/Moltres/Mewtwo is already captured and the player beats the
// Elite Four again (FSYS_GOKIGEN_GAME_CLEAR), each cleared shrine respawns statically
// with the next uncaptured Legendary/Mythical/Ultra Beast from the 75-species pool.
#include "natdex_legendaries.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "mods.h"

extern const char *g_save_dir;
extern void rt_call_original(Cpu *c, uint64_t addr);

// Verified Pikachu 1.0.0 addresses
#define ADDR_FLAGWORK_GET_FLAG    0x70001c3f80ULL
#define ADDR_FLAGWORK_SET_FLAG    0x70001c41b0ULL
#define ADDR_FLAGWORK_RESET_FLAG  0x70001c4210ULL
#define ADDR_FIELD_LOAD_MODEL     0x7000211410ULL
#define ADDR_EVENT_ENCOUNT_LOOKUP 0x70002bacd0ULL

#define HASH_GAME_CLEAR           0x1064191fe5a2de12ULL  // FSYS_GOKIGEN_GAME_CLEAR (Hall of Fame)

typedef struct {
    const char *name;
    uint64_t encount_hash;
    uint64_t model_hash;
    uint64_t clear_flag;
    uint64_t vanish_flag;
    uint64_t vanish_flag_alt;
    uint8_t  level;
} ShrineDef;

static const ShrineDef k_shrines[4] = {
    { "Seafoam (Articuno)",  0xd5988032cb2591bbULL, 0x13a6cf50875dc70eULL, 0x50ae53ff20118b9bULL, 0x923fbf12893778bbULL, 0xb4f27d88f19ed020ULL, 60 },
    { "PowerPlant (Zapdos)", 0xbe25b669d640ebc0ULL, 0x02b5a42baf03f545ULL, 0x8ed754a0c6453904ULL, 0x19fe7f6108a56a67ULL, 0ULL,                  60 },
    { "VictoryRd (Moltres)", 0x42aa0a8a401f4cd5ULL, 0x93c88e4f0678d884ULL, 0xacaf28dc00cdef85ULL, 0x709b1a9896056ec1ULL, 0ULL,                  60 },
    { "Cerulean (Mewtwo)",   0xa758c2c2d910c17aULL, 0x4a71fb7aa6c6b3b5ULL, 0x0aebffacf1ce24f5ULL, 0xb52ff1a5cc60d017ULL, 0ULL,                  70 },
};

static const uint16_t k_pool_0[] = { 245, 249, 251, 378, 382, 480, 489, 490, 492, 638, 640, 646, 647, 716, 788, 795, 797, 805 };
static const uint16_t k_pool_1[] = { 243, 379, 385, 482, 483, 486, 493, 642, 644, 649, 719, 772, 773, 785, 796, 798, 801, 807 };
static const uint16_t k_pool_2[] = { 244, 250, 377, 380, 381, 383, 384, 485, 494, 639, 641, 643, 645, 718, 721, 787, 791, 794, 806 };
static const uint16_t k_pool_3[] = { 151, 386, 481, 484, 487, 488, 491, 648, 717, 720, 786, 789, 790, 792, 793, 799, 800, 802, 803, 804 };

static const uint16_t *k_pools[4] = { k_pool_0, k_pool_1, k_pool_2, k_pool_3 };
static const size_t k_pool_lens[4] = {
    sizeof(k_pool_0) / sizeof(k_pool_0[0]),
    sizeof(k_pool_1) / sizeof(k_pool_1[0]),
    sizeof(k_pool_2) / sizeof(k_pool_2[0]),
    sizeof(k_pool_3) / sizeof(k_pool_3[0]),
};

typedef struct {
    uint16_t species;
    uint64_t h0;
    uint64_t h1;
} ModelHashEntry;

static const ModelHashEntry k_model_hashes[] = {
    {151u, 0x7fe34c9143373aa5ULL, 0xcbf29ce484222645ULL},
    {243u, 0xbe136449936f63a4ULL, 0x7feb4addbaeaa912ULL},
    {244u, 0xb305f5b8d836744cULL, 0x7feb4addbaeaa912ULL},
    {245u, 0x23f9e9c8cc48e0f2ULL, 0x7feb4addbaeaa912ULL},
    {249u, 0x3071f0639bcd39ffULL, 0x7feb4addbaeaa912ULL},
    {250u, 0x40c8a374d960b697ULL, 0x7feb4addbaeaa912ULL},
    {251u, 0x860dd77ab9297249ULL, 0x7feb4addbaeaa912ULL},
    {377u, 0x8adfd189bf23a89bULL, 0x7feb4addbaeaa912ULL},
    {378u, 0xd787d70db5df9973ULL, 0x7feb4addbaeaa912ULL},
    {379u, 0xdb0bad7aad088bc3ULL, 0x7feb4addbaeaa912ULL},
    {380u, 0x95f7161f0b6236d6ULL, 0x7feb4addbaeaa912ULL},
    {381u, 0x5feb6c1eec2ec1f8ULL, 0x7feb4addbaeaa912ULL},
    {382u, 0x517331be049a88aeULL, 0x7feb4addbaeaa912ULL},
    {383u, 0xc3d9c6414f381880ULL, 0x7feb4addbaeaa912ULL},
    {384u, 0xd92c94561137f3b9ULL, 0x7feb4addbaeaa912ULL},
    {385u, 0x59a3290c6b14ee2fULL, 0x7feb4addbaeaa912ULL},
    {386u, 0x27878e96cf8212f3ULL, 0x7feb4addbaeaa912ULL},
    {480u, 0xbcbf2e19e8932252ULL, 0x7feb4addbaeaa912ULL},
    {481u, 0xf57dcb1b103a0b60ULL, 0x7feb4addbaeaa912ULL},
    {482u, 0x34414a541a899a05ULL, 0x7feb4addbaeaa912ULL},
    {483u, 0x5d436ef5922b52f2ULL, 0x7feb4addbaeaa912ULL},
    {484u, 0x07216564a78156a2ULL, 0x7feb4addbaeaa912ULL},
    {485u, 0xf6bc6b2c97e11e29ULL, 0x7feb4addbaeaa912ULL},
    {486u, 0xeea386e0033ea57dULL, 0x7feb4addbaeaa912ULL},
    {487u, 0xa45889629b28f4a2ULL, 0x7feb4addbaeaa912ULL},
    {488u, 0x35c1d017c58c0608ULL, 0x7feb4addbaeaa912ULL},
    {489u, 0xf94d5576049e3894ULL, 0x7feb4addbaeaa912ULL},
    {490u, 0xe15fbdab244858f7ULL, 0x7feb4addbaeaa912ULL},
    {491u, 0x3e093bde84a10fc7ULL, 0x7feb4addbaeaa912ULL},
    {492u, 0x1ac5214cfbed14f2ULL, 0x7feb4addbaeaa912ULL},
    {493u, 0xdbdecb57f771430cULL, 0x7feb4addbaeaa912ULL},
    {494u, 0x40b7f4000c008716ULL, 0x7feb4addbaeaa912ULL},
    {638u, 0x828c07e46d83ec2aULL, 0x7feb4addbaeaa912ULL},
    {639u, 0x65614d9867aa99aeULL, 0x7feb4addbaeaa912ULL},
    {640u, 0xfda86612397de371ULL, 0x7feb4addbaeaa912ULL},
    {641u, 0xf71a18ee98377fb3ULL, 0x7feb4addbaeaa912ULL},
    {642u, 0x9490a1f89295f9d9ULL, 0x7feb4addbaeaa912ULL},
    {643u, 0xdd2efae8017da417ULL, 0x7feb4addbaeaa912ULL},
    {644u, 0xc15488b98c4b5c51ULL, 0x7feb4addbaeaa912ULL},
    {645u, 0x073713cfef3cd5a8ULL, 0x7feb4addbaeaa912ULL},
    {646u, 0x549e71d3666852e7ULL, 0x7feb4addbaeaa912ULL},
    {647u, 0x8529e537d7f83958ULL, 0x7feb4addbaeaa912ULL},
    {648u, 0xdc19360f213226baULL, 0x7feb4addbaeaa912ULL},
    {649u, 0xc1db1efa96fbca7bULL, 0x7feb4addbaeaa912ULL},
    {716u, 0x66abdd71fcad96f7ULL, 0x7feb4addbaeaa912ULL},
    {717u, 0x48f5f94e2a3d735eULL, 0x7feb4addbaeaa912ULL},
    {718u, 0xe7dfd1cf75c2fd56ULL, 0x7feb4addbaeaa912ULL},
    {719u, 0xa76b89597ddf244aULL, 0x7feb4addbaeaa912ULL},
    {720u, 0x3a7206bd483c58aeULL, 0x7feb4addbaeaa912ULL},
    {721u, 0xf0ff7fc5d88c9ddfULL, 0x7feb4addbaeaa912ULL},
    {772u, 0x8c44e13ec30222beULL, 0x7feb4addbaeaa912ULL},
    {773u, 0x8c44e03ec302210bULL, 0x7feb4addbaeaa912ULL},
    {785u, 0xd2130b59ddb3b688ULL, 0x7feb4addbaeaa912ULL},
    {786u, 0x6facd95a37718e2fULL, 0x7feb4addbaeaa912ULL},
    {787u, 0x4ab344e783838f37ULL, 0x7feb4addbaeaa912ULL},
    {788u, 0x440ee00a5b488149ULL, 0x7feb4addbaeaa912ULL},
    {789u, 0x3c8fd515f6d1d05cULL, 0x7feb4addbaeaa912ULL},
    {790u, 0x51512491ba463209ULL, 0x7feb4addbaeaa912ULL},
    {791u, 0x31eb531ffbe463caULL, 0x7feb4addbaeaa912ULL},
    {792u, 0xd557705dab4631b7ULL, 0x7feb4addbaeaa912ULL},
    {793u, 0xc0514c814baa3c2cULL, 0x7feb4addbaeaa912ULL},
    {794u, 0xc05157814baa4eddULL, 0x7feb4addbaeaa912ULL},
    {795u, 0xc0515c814baa575cULL, 0x7feb4addbaeaa912ULL},
    {796u, 0xc05159814baa5243ULL, 0x7feb4addbaeaa912ULL},
    {797u, 0xc0514e814baa3f92ULL, 0x7feb4addbaeaa912ULL},
    {798u, 0xc05167814baa6a0dULL, 0x7feb4addbaeaa912ULL},
    {799u, 0xc05161814baa5fdbULL, 0x7feb4addbaeaa912ULL},
    {800u, 0x482e2e41e7d9addcULL, 0x7feb4addbaeaa912ULL},
    {801u, 0x5b8127797bbfb18cULL, 0x7feb4addbaeaa912ULL},
    {802u, 0x5b8128797bbfb33fULL, 0x7feb4addbaeaa912ULL},
    {803u, 0x749090b3926c5b25ULL, 0x7feb4addbaeaa912ULL},
    {804u, 0x74908db3926c560cULL, 0x7feb4addbaeaa912ULL},
    {805u, 0xc0514d814baa3ddfULL, 0x7feb4addbaeaa912ULL},
    {806u, 0xc05166814baa685aULL, 0x7feb4addbaeaa912ULL},
    {807u, 0x5b812d797bbfbbbeULL, 0x7feb4addbaeaa912ULL},
};

static bool     g_loaded = false;
static int      g_natdex_active_cache = -1;
static uint16_t g_active[4] = { 0, 0, 0, 0 };
static uint64_t g_captured[16] = { 0 };  // 1024-bit mask of captured replacement legendaries
static uint8_t  g_enc_buf[0x80];         // Patched EventEncount record (0x59 bytes)

RT_ON_RESET(natdex_legendaries_reset) {
    g_loaded = false;
    g_natdex_active_cache = -1;
}

static bool is_valid_guest_ptr(uint64_t p) {
    return p >= 0x7000000000ULL && p < 0x7800000000ULL;
}

static bool natdex_mod_active(void) {
    if (g_natdex_active_cache < 0) {
        char tmp[512];
        g_natdex_active_cache = mod_romfs_override("bin/pokemon/table/poke_name_list.bin", tmp, sizeof tmp) ? 1 : 0;
    }
    return g_natdex_active_cache != 0;
}

static void state_file_path(char *out, size_t cap) {
    const char *env = getenv("LARECOMP_SAVE_DIR");
    const char *base = (env && env[0]) ? env : ((g_save_dir && strcmp(g_save_dir, "save") != 0) ? g_save_dir : "save-pikachu");
    snprintf(out, cap, "%s/legendary_rotation.txt", base);
}

static bool bit_get(uint16_t sp) {
    if (sp >= 1024u) return true;
    return (g_captured[sp >> 6] & (1ULL << (sp & 63u))) != 0ULL;
}

static void bit_set(uint16_t sp) {
    if (sp < 1024u) g_captured[sp >> 6] |= (1ULL << (sp & 63u));
}

static void state_load(void) {
    if (g_loaded) return;
    g_loaded = true;
    char path[512];
    state_file_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        unsigned a0, a1, a2, a3, sp;
        if (sscanf(line, "active %u %u %u %u", &a0, &a1, &a2, &a3) == 4) {
            g_active[0] = (uint16_t)a0;
            g_active[1] = (uint16_t)a1;
            g_active[2] = (uint16_t)a2;
            g_active[3] = (uint16_t)a3;
        } else if (sscanf(line, "captured %u", &sp) == 1) {
            bit_set((uint16_t)sp);
        }
    }
    fclose(f);
    LOG("[natdex-leg] Loaded state (%s): active=[%u,%u,%u,%u]\n", path, g_active[0], g_active[1], g_active[2], g_active[3]);
}

static void state_save(void) {
    char path[512];
    state_file_path(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "# KantoLink Post-Elite Four Legendary Rotation State\n");
    fprintf(f, "active %u %u %u %u\n", g_active[0], g_active[1], g_active[2], g_active[3]);
    for (uint16_t sp = 1; sp <= 807; sp++) {
        if (bit_get(sp)) fprintf(f, "captured %u\n", (unsigned)sp);
    }
    fclose(f);
}

static bool species_currently_assigned(uint16_t sp) {
    for (int i = 0; i < 4; i++) {
        if (g_active[i] == sp) return true;
    }
    return false;
}

static uint16_t pick_next_for_shrine(int shrine_idx) {
    for (size_t i = 0; i < k_pool_lens[shrine_idx]; i++) {
        uint16_t sp = k_pools[shrine_idx][i];
        if (!bit_get(sp) && !species_currently_assigned(sp)) return sp;
    }
    for (int s = 0; s < 4; s++) {
        for (size_t i = 0; i < k_pool_lens[s]; i++) {
            uint16_t sp = k_pools[s][i];
            if (!bit_get(sp) && !species_currently_assigned(sp)) return sp;
        }
    }
    return 0;
}

static bool lookup_model_hashes(uint16_t sp, uint64_t *out_h0, uint64_t *out_h1) {
    size_t n = sizeof(k_model_hashes) / sizeof(k_model_hashes[0]);
    for (size_t i = 0; i < n; i++) {
        if (k_model_hashes[i].species == sp) {
            *out_h0 = k_model_hashes[i].h0;
            *out_h1 = k_model_hashes[i].h1;
            return true;
        }
    }
    return false;
}

static void load_species_moves(uint16_t sp, uint8_t level, uint32_t moves[4]) {
    moves[0] = moves[1] = moves[2] = moves[3] = 0;
    if (sp == 151u) {
        moves[0] = 94;   // Psychic
        moves[1] = 396;  // Aura Sphere
        moves[2] = 105;  // Recover
        moves[3] = 417;  // Nasty Plot
        return;
    }
    char rel[128], host[512];
    snprintf(rel, sizeof rel, "bin/pokelib/waza_oboe/wot_%03u.bin", (unsigned)sp);
    if (!mod_romfs_override(rel, host, sizeof host)) {
        moves[0] = 33;
        return;
    }
    FILE *f = fopen(host, "rb");
    if (!f) {
        moves[0] = 33;
        return;
    }
    uint16_t pair[2];
    uint32_t list[64];
    int count = 0;
    while (fread(pair, sizeof(uint16_t), 2, f) == 2) {
        uint16_t mv = pair[0];
        uint16_t lv = pair[1];
        if (mv == 0xFFFFu || lv == 0xFFFFu) break;
        if (mv > 0 && mv <= 742 && lv <= level) {
            bool dup = false;
            for (int j = 0; j < count; j++) {
                if (list[j] == mv) { dup = true; break; }
            }
            if (!dup && count < 64) list[count++] = mv;
        }
    }
    fclose(f);
    if (count == 0) {
        moves[0] = 33;
        return;
    }
    int start = count > 4 ? count - 4 : 0;
    for (int i = start; i < count; i++) {
        moves[i - start] = list[i];
    }
}

static bool call_flag_get(Cpu *c, uint64_t flagwork, uint64_t hash) {
    uint64_t sx0 = c->x[0], sx1 = c->x[1], slr = c->x[30];
    c->x[0] = flagwork;
    c->x[1] = hash;
    rt_call_original(c, ADDR_FLAGWORK_GET_FLAG);
    bool res = (c->x[0] & 1u) != 0;
    c->x[0] = sx0; c->x[1] = sx1; c->x[30] = slr;
    return res;
}

static void call_flag_reset(Cpu *c, uint64_t flagwork, uint64_t hash) {
    uint64_t sx0 = c->x[0], sx1 = c->x[1], slr = c->x[30];
    c->x[0] = flagwork;
    c->x[1] = hash;
    rt_call_original(c, ADDR_FLAGWORK_RESET_FLAG);
    c->x[0] = sx0; c->x[1] = sx1; c->x[30] = slr;
}

// Hook 1: FlagWork::SetFlag(flagwork, hash)
static int flagwork_set_flag_hook(Cpu *c, uint64_t addr) {
    uint64_t flagwork = c->x[0];
    uint64_t hash = c->x[1];
    uint64_t saved_lr = c->x[30];

    if (!natdex_mod_active()) return 0;
    state_load();

    // Case A: Hall of Fame / Elite Four cleared -> rotate & respawn cleared shrines
    if (hash == HASH_GAME_CLEAR) {
        rt_call_original(c, addr);
        bool changed = false;
        for (int s = 0; s < 4; s++) {
            bool kanto_captured = call_flag_get(c, flagwork, k_shrines[s].clear_flag);
            if (!kanto_captured) continue;
            if (g_active[s] == 0) {
                uint16_t next_sp = pick_next_for_shrine(s);
                if (next_sp != 0) {
                    g_active[s] = next_sp;
                    changed = true;
                }
            }
            if (g_active[s] != 0) {
                call_flag_reset(c, flagwork, k_shrines[s].vanish_flag);
                if (k_shrines[s].vanish_flag_alt != 0ULL) {
                    call_flag_reset(c, flagwork, k_shrines[s].vanish_flag_alt);
                }
                LOG("[natdex-leg] E4 Clear -> Shrine %d (%s) respawned with species #%u!\n",
                    s, k_shrines[s].name, (unsigned)g_active[s]);
            }
        }
        if (changed) state_save();
        c->x[30] = saved_lr;
        return 1;
    }

    // Case B: Replacement legendary captured at one of the 4 shrines
    for (int s = 0; s < 4; s++) {
        if (hash == k_shrines[s].clear_flag && g_active[s] != 0) {
            uint16_t cap_sp = g_active[s];
            bit_set(cap_sp);
            g_active[s] = 0;
            state_save();
            LOG("[natdex-leg] Captured replacement species #%u at Shrine %d (%s)! Beat E4 to spawn next.\n",
                (unsigned)cap_sp, s, k_shrines[s].name);
            break;
        }
    }

    return 0;
}

// Hook 2: FieldCharaObject::LoadModel(self, allocator, async)
static int load_model_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t self = c->x[0];
    if (!is_valid_guest_ptr(self) || !natdex_mod_active()) return 0;
    state_load();

    uint64_t cur_h0 = *(const uint64_t *)(uintptr_t)(self + 0x3e8ULL);
    for (int s = 0; s < 4; s++) {
        if (cur_h0 == k_shrines[s].model_hash && g_active[s] != 0) {
            uint64_t h0 = 0, h1 = 0;
            if (lookup_model_hashes(g_active[s], &h0, &h1)) {
                *(uint64_t *)(uintptr_t)(self + 0x3e8ULL) = h0;
                *(uint64_t *)(uintptr_t)(self + 0x3f0ULL) = h1;
                LOG("[natdex-leg] Overworld shrine %d (%s) model swapped -> species #%u (h0=%llx h1=%llx)\n",
                    s, k_shrines[s].name, (unsigned)g_active[s],
                    (unsigned long long)h0, (unsigned long long)h1);
            }
            break;
        }
    }
    return 0;
}

// Hook 3: EventEncount::Lookup(table, u64 *key_hash)
static int event_encount_lookup_hook(Cpu *c, uint64_t addr) {
    uint64_t key_ptr = c->x[1];
    if (!is_valid_guest_ptr(key_ptr) || !natdex_mod_active()) return 0;
    state_load();

    uint64_t key = *(const uint64_t *)(uintptr_t)key_ptr;
    int matched = -1;
    for (int s = 0; s < 4; s++) {
        if (key == k_shrines[s].encount_hash && g_active[s] != 0) {
            matched = s;
            break;
        }
    }
    if (matched < 0) return 0;

    uint64_t saved_lr = c->x[30];
    rt_call_original(c, addr);
    uint64_t orig_rec = c->x[0];
    if (!is_valid_guest_ptr(orig_rec)) {
        c->x[30] = saved_lr;
        return 1;
    }

    memcpy(g_enc_buf, (const void *)(uintptr_t)orig_rec, 0x59);
    uint16_t sp = g_active[matched];
    uint8_t lv = k_shrines[matched].level;
    uint32_t moves[4];
    load_species_moves(sp, lv, moves);

    *(uint32_t *)(g_enc_buf + 0x08) = (uint32_t)sp;
    *(uint8_t  *)(g_enc_buf + 0x0c) = 0;
    *(uint8_t  *)(g_enc_buf + 0x0d) = lv;
    *(uint32_t *)(g_enc_buf + 0x34) = moves[0];
    *(uint32_t *)(g_enc_buf + 0x38) = moves[1];
    *(uint32_t *)(g_enc_buf + 0x3c) = moves[2];
    *(uint32_t *)(g_enc_buf + 0x40) = moves[3];

    LOG("[natdex-leg] Static battle at Shrine %d (%s) -> species #%u Lv.%u moves=[%u,%u,%u,%u]\n",
        matched, k_shrines[matched].name, (unsigned)sp, (unsigned)lv,
        moves[0], moves[1], moves[2], moves[3]);

    c->x[0] = (uint64_t)(uintptr_t)g_enc_buf;
    c->x[30] = saved_lr;
    return 1;
}

void natdex_legendaries_register_pikachu_100(void (*add_hook)(uint64_t addr, NatDexLegHookFn fn)) {
    add_hook(ADDR_FLAGWORK_SET_FLAG, flagwork_set_flag_hook);
    add_hook(ADDR_FIELD_LOAD_MODEL, load_model_hook);
    add_hook(ADDR_EVENT_ENCOUNT_LOOKUP, event_encount_lookup_hook);
    LOG("[natdex-leg] Post-Elite Four Legendary Rotation active (75 Legendaries/Mythicals/UBs across 4 shrines)\n");
}
