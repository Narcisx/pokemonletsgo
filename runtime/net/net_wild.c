// Host-authoritative overworld wild Pokemon (SymbolEncount) synchronization.
//
// When Host and Client are in the same world (area_id / map_id):
// - Host scans active EncountPokemon actors in ActorManager (+0x130 / +0x138), assigns each
//   a monotonic net_id, sends PKT_WILD_SPAWN (TCP) on appearance, streams positions/rotations
//   at 20 Hz over UDP (WILD_UDP_MAGIC), and sends PKT_WILD_DESPAWN (TCP) when one disappears
//   or is touched by Host.
// - Client suppresses local random wild spawners (ground/water + sky), clears pre-existing
//   local wilds upon joining Host's world, spawns exact copies of Host's wild Pokemon (same
//   species, form, gender, shiny, level, IVs, height/weight/aura, position), suppresses their
//   local wander AI, and smoothly interpolates their transform from Host's 20 Hz UDP stream.
// - When either player touches a wild Pokemon (WILD_BUILDER hook), the touching player enters
//   their local capture encounter while the peer immediately despawns that Pokemon from their
//   overworld via PKT_WILD_DESPAWN (Host->Client) or PKT_WILD_CLAIM (Client->Host).
//
// All addresses and struct offsets verified in generated/main/ (Pikachu 1.0.0) and documented
// in docs/NET_OFFSETS.md (Section 15).
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../hle.h"
#include "../rt.h"
#include "net_core.h"
#include "net_overworld.h"
#include "net_wild.h"

void rt_register_fnhook(uint64_t addr, int (*fn)(Cpu *c, uint64_t addr));                    // runtime/fnhook.c
void rt_register_fnhook_observer(uint64_t addr, void (*obs)(Cpu *c, uint64_t addr));       // runtime/fnhook.c
void rt_call_original(Cpu *c, uint64_t addr);                                               // runtime/fnhook.c
uint64_t rt_addr(uint64_t eevee);                                                           // runtime/fnhook.c

// Eevee 1.0.0 reference addresses (translated to Pikachu 1.0.0 by fnhook.c k_pikachu_100)
#define WILD_FIELD_UPDATE_REF  0x70002f8bb0ull  // Pikachu 1.0.0: 0x70002f8b80
#define WILD_BUILDER_REF       0x70003058f0ull  // Pikachu 1.0.0: 0x70003058c0
#define WILD_SPAWN_GROUND_REF  0x70002fe0f0ull  // Pikachu 1.0.0: 0x70002fe0c0 (main_069.c:42)
#define WILD_SPAWN_SKY_REF     0x7000300fa0ull  // Pikachu 1.0.0: 0x7000300f70 (main_070.c:317)
#define WILD_AI_ALERT_REF      0x7000237e50ull  // Pikachu 1.0.0: 0x7000237e20 (main_046.c:1376)
#define WILD_AI_PROXIMITY_REF  0x70002383f0ull  // Pikachu 1.0.0: 0x70002383c0 (main_046.c:1762)
#define WILD_AI_IDLE_MOVE_REF  0x7000238910ull  // Pikachu 1.0.0: 0x70002388e0 (main_046.c:2133)

// Pikachu 1.0.0 verified helper addresses (generated/main/main_037.c, main_042.c, main_069.c)
#define PK_WILD_CTOR           0x7000233600ull  // main_042.c:13819 (EncountPokemon::ctor)
#define PK_WILD_PUSH_PENDING   0x7000229940ull  // main_069.c:5371 (ActorManager pending-spawn push)
#define PK_WILD_SPECIES_HASH   0x7000245690ull  // main_069.c:4903 (species_id -> 64-bit hash)
#define PK_WILD_GET_SPECIES    0x70002185a0ull  // main_037.c:18042 (FieldPokemon::GetSpecies)
#define PK_WILD_GET_FORM       0x7000218670ull  // main_037.c:18100 (FieldPokemon::GetForm)
#define PK_WILD_TLS_GET        0x7000d2fb88ull  // main_069.c:5249 (GFL_NEW TLS heap stack getter)
#define PK_WILD_FORM_LOOKUP_A  0x70000a87a0ull  // main_069.c:5145
#define PK_WILD_FORM_LOOKUP_B  0x70000d4af0ull  // main_069.c:5191

// Verified globals (Pikachu 1.0.0)
#define GOT_ENCOUNT_VTBL       0x70015fe9d8ull  // *(GOT_ENCOUNT_VTBL) + 0x10 == EncountPokemon primary vtable
#define GOT_TLS_HEAP_KEY       0x70015fad18ull  // *(uint32_t *)(*(GOT_TLS_HEAP_KEY)) == TLS key for GFL_NEW
#define GOT_FIELD_SYS_PTR      0x70015fad08ull  // *(GOT_FIELD_SYS_PTR) -> field_sys
#define GOT_FORM_TABLE_TAG     0x70015fbf20ull  // main_069.c:5167-5171

// Verified struct offsets
#define OFF_FSYS_FMGR          0x98ull
#define OFF_FMGR_ENTMGR        0x90ull
#define OFF_FMGR_RESOBJ        0xD8ull
#define OFF_RESOBJ_FBBUF       0x170ull
#define OFF_ENTMGR_ALLOC       0x58ull
#define OFF_ENTMGR_CTX         0x68ull
#define OFF_ENTMGR_PENDING     0xF0ull
#define OFF_ENTMGR_ACTORS      0x130ull
#define OFF_ENTMGR_COUNT       0x138ull

#define ENCOUNT_POKE_SIZE      0x10D0ull
#define OFF_EP_QUAT            0xA0ull
#define OFF_EP_POS             0xB0ull
#define OFF_EP_DIRTY           0xC0ull
#define OFF_EP_GENDER          0x40Cull
#define OFF_EP_SHINY           0x410ull
#define OFF_EP_LEVEL           0xF0Cull
#define OFF_EP_WEIGHT          0xF10ull
#define OFF_EP_HEIGHT          0xF12ull
#define OFF_EP_AURA            0xF14ull
#define OFF_EP_IV0             0xF18ull
#define OFF_EP_SPAWN_TYPE      0xF30ull
#define OFF_EP_AREA_HASH       0xF38ull
#define OFF_EP_LIFE_TIMER      0xF44ull
#define OFF_EP_SPAWN_ORIGIN    0x10B0ull
#define OFF_EP_IDLE_CTR        0x10C4ull

#define WILD_MAX_SYNC          32
#define WILD_QUEUE_CAP         64
#define WILD_SEND_INTERVAL_NS  50000000ull  // 20 Hz UDP
#define WILD_SNAP_DIST_CM      400.0f
#define WILD_POS_LERP_ALPHA    0.30f
#define WILD_ROT_LERP_ALPHA    0.35f

typedef struct NetWildSpawnPkt {
    uint32_t net_id;
    uint16_t species;
    uint8_t  form;
    uint8_t  is_shiny;
    uint32_t gender;
    uint32_t level;
    uint16_t weight_scalar;
    uint16_t height_scalar;
    uint32_t aura_size_type;
    uint32_t iv[6];
    uint32_t spawn_type;
    uint32_t pad0;
    uint64_t area_hash;
    uint64_t map_id;
    uint64_t area_id;
    float    pos[3];
    float    quat[4];
    uint32_t pad1;
} NetWildSpawnPkt;

_Static_assert(sizeof(NetWildSpawnPkt) == 112, "NetWildSpawnPkt must be 112 bytes");

typedef struct NetWildIdPkt {
    uint32_t net_id;
} NetWildIdPkt;

_Static_assert(sizeof(NetWildIdPkt) == 4, "NetWildIdPkt must be 4 bytes");

typedef struct NetWildTransform {
    uint32_t net_id;
    float    pos[3];
    float    quat[4];
} NetWildTransform;

_Static_assert(sizeof(NetWildTransform) == 32, "NetWildTransform must be 32 bytes");

typedef struct NetWildMovePkt {
    uint32_t magic;
    uint32_t seq;
    uint64_t area_id;
    uint32_t count;
    uint32_t pad;
    NetWildTransform items[WILD_MAX_SYNC];
} NetWildMovePkt;

_Static_assert(sizeof(NetWildMovePkt) == 24 + WILD_MAX_SYNC * 32, "NetWildMovePkt size mismatch");

typedef struct HostWildEntry {
    bool     used;
    bool     seen_this_frame;
    uint32_t net_id;
    uint64_t ptr;
    NetWildSpawnPkt info;
} HostWildEntry;

typedef struct ClientWildEntry {
    bool     used;
    bool     has_target;
    bool     pending_despawn;
    int      spawn_grace;      // frames to wait for async commit into entity_mgr + 0x130
    uint32_t last_udp_seq;     // last Host UDP seq that included this net_id
    uint32_t net_id;
    uint64_t ptr;
    float    target_pos[3];
    float    target_quat[4];
} ClientWildEntry;

static pthread_mutex_t g_wild_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_next_wild_id;
static uint32_t g_wild_udp_tx_seq;
static uint32_t g_wild_udp_rx_seq;
static uint64_t g_last_wild_udp_ns;
static bool     g_was_same_world;
static uint64_t g_last_area_id;

// Host state
static HostWildEntry g_host_wilds[WILD_MAX_SYNC];
static bool          g_host_sync_req_pending;
static uint32_t      g_host_claim_q[WILD_QUEUE_CAP];
static int           g_host_claim_q_len;

// Client state
static ClientWildEntry g_client_wilds[WILD_MAX_SYNC];
static NetWildSpawnPkt g_client_spawn_q[WILD_QUEUE_CAP];
static int             g_client_spawn_q_len;
static uint32_t        g_client_despawn_q[WILD_QUEUE_CAP];
static int             g_client_despawn_q_len;

RT_ON_RESET(net_wild_reset) {
    pthread_mutex_lock(&g_wild_lock);
    g_next_wild_id = 0;
    g_wild_udp_tx_seq = 0;
    g_wild_udp_rx_seq = 0;
    g_last_wild_udp_ns = 0;
    g_was_same_world = false;
    g_last_area_id = 0;
    memset(g_host_wilds, 0, sizeof(g_host_wilds));
    g_host_sync_req_pending = false;
    g_host_claim_q_len = 0;
    memset(g_client_wilds, 0, sizeof(g_client_wilds));
    g_client_spawn_q_len = 0;
    g_client_despawn_q_len = 0;
    pthread_mutex_unlock(&g_wild_lock);
}

static bool valid_guest_ptr(uint64_t p) {
    return p >= GUEST_LO && p < GUEST_HI && (p & 3ull) == 0;
}

static bool valid_guest_ptr2(uint64_t p) {
    return p >= GUEST_LO && p < GUEST_HI && (p & 1ull) == 0;
}

static bool is_pikachu_100(void) {
    return rt_addr(WILD_FIELD_UPDATE_REF) == 0x70002f8b80ull;
}

static uint64_t get_encount_vtable(void) {
    uint64_t got = *(const uint64_t *)(uintptr_t)GOT_ENCOUNT_VTBL;
    if (!valid_guest_ptr(got)) return 0;
    return got + 0x10ull;
}

static bool is_encount_actor(uint64_t actor, uint64_t encount_vtbl) {
    if (!encount_vtbl || !valid_guest_ptr(actor)) return false;
    return *(const uint64_t *)(uintptr_t)actor == encount_vtbl;
}

// Call actor->vtable[+0x78](actor): returns 1 if pending removal / dead.
static bool is_actor_pending_remove(Cpu *c, uint64_t actor) {
    uint64_t vtbl = *(const uint64_t *)(uintptr_t)actor;
    if (!valid_guest_ptr(vtbl)) return true;
    uint64_t fn = *(const uint64_t *)(uintptr_t)(vtbl + 0x78ull);
    if (!valid_guest_ptr(fn)) return false;
    c->x[0] = actor;
    rt_call_original(c, fn);
    return (c->x[0] & 1ull) != 0;
}

// Call actor->vtable[+0x68](actor): requests clean scene removal / despawn.
static void request_actor_despawn(Cpu *c, uint64_t actor) {
    if (!valid_guest_ptr(actor)) return;
    uint64_t vtbl = *(const uint64_t *)(uintptr_t)actor;
    if (!valid_guest_ptr(vtbl)) return;
    uint64_t fn = *(const uint64_t *)(uintptr_t)(vtbl + 0x68ull);
    if (!valid_guest_ptr(fn)) return;
    c->x[0] = actor;
    rt_call_original(c, fn);
}

static void ref_add_guest(Cpu *c, uint64_t obj) {
    if (!valid_guest_ptr(obj)) return;
    uint64_t ref_obj = obj + 72ull;
    uint64_t vtbl = *(const uint64_t *)(uintptr_t)ref_obj;
    if (!valid_guest_ptr(vtbl)) return;
    uint64_t fn = *(const uint64_t *)(uintptr_t)(vtbl + 0x10ull);
    if (valid_guest_ptr(fn)) {
        c->x[0] = ref_obj;
        rt_call_original(c, fn);
    }
}

static void ref_release_guest(Cpu *c, uint64_t obj) {
    if (!valid_guest_ptr(obj)) return;
    uint64_t ref_obj = obj + 72ull;
    uint64_t vtbl = *(const uint64_t *)(uintptr_t)ref_obj;
    if (!valid_guest_ptr(vtbl)) return;
    uint64_t fn = *(const uint64_t *)(uintptr_t)(vtbl + 0x18ull);
    if (valid_guest_ptr(fn)) {
        c->x[0] = ref_obj;
        rt_call_original(c, fn);
    }
}

static bool actor_in_list(uint64_t actor, const uint64_t *actors, uint64_t count) {
    for (uint64_t i = 0; i < count; i++) {
        if (actors[i] == actor) return true;
    }
    return false;
}

// FlatBuffer table field helpers matching main_069.c:4967-5120
// Note: FlatBuffer vtables are 2-byte aligned (uint16_t), NOT 4-byte aligned!
static uint64_t fb_read_table(uint64_t tbl, uint16_t voff) {
    if (!valid_guest_ptr(tbl)) return 0;
    int32_t soff = *(const int32_t *)(uintptr_t)tbl;
    uint64_t vt = tbl - (int64_t)soff;
    if (!valid_guest_ptr2(vt)) return 0;
    uint16_t vlen = *(const uint16_t *)(uintptr_t)vt;
    if (vlen <= voff) return 0;
    uint16_t foff = *(const uint16_t *)(uintptr_t)(vt + voff);
    if (!foff) return 0;
    uint64_t fptr = tbl + foff;
    uint32_t rel = *(const uint32_t *)(uintptr_t)fptr;
    return fptr + rel;
}

static uint64_t fb_read_u64(uint64_t tbl, uint16_t voff) {
    if (!valid_guest_ptr(tbl)) return 0;
    int32_t soff = *(const int32_t *)(uintptr_t)tbl;
    uint64_t vt = tbl - (int64_t)soff;
    if (!valid_guest_ptr2(vt)) return 0;
    uint16_t vlen = *(const uint16_t *)(uintptr_t)vt;
    if (vlen <= voff) return 0;
    uint16_t foff = *(const uint16_t *)(uintptr_t)(vt + voff);
    if (!foff) return 0;
    return *(const uint64_t *)(uintptr_t)(tbl + foff);
}

// Query form number of a FlatBuffer placement entry (exact mirror of main_069.c:5123-5195).
static bool fb_entry_matches_form(Cpu *c, uint64_t sub2, uint8_t target_form) {
    uint64_t sp_hash = fb_read_u64(sub2, 0x8);
    uint64_t form_hash = fb_read_u64(sub2, 0xA);

    uint64_t fsys_slot = *(const uint64_t *)(uintptr_t)GOT_FIELD_SYS_PTR;
    uint64_t res_mgr = 0;
    if (valid_guest_ptr(fsys_slot)) {
        uint64_t fsys = *(const uint64_t *)(uintptr_t)fsys_slot;
        if (valid_guest_ptr(fsys)) {
            res_mgr = *(const uint64_t *)(uintptr_t)(fsys + 0x78ull);
        }
    }

    uint64_t db_ptr = 0;
    if (valid_guest_ptr(res_mgr)) {
        ref_add_guest(c, res_mgr);
        c->x[0] = res_mgr;
        rt_call_original(c, PK_WILD_FORM_LOOKUP_A);
        db_ptr = c->x[0];
        ref_release_guest(c, res_mgr);
    } else {
        c->x[0] = 0;
        rt_call_original(c, PK_WILD_FORM_LOOKUP_A);
        db_ptr = c->x[0];
    }

    uint64_t tag_slot = *(const uint64_t *)(uintptr_t)GOT_FORM_TABLE_TAG;
    uint64_t tag_val = valid_guest_ptr(tag_slot) ? *(const uint64_t *)(uintptr_t)tag_slot : 0;

    uint64_t save_sp = c->sp;
    c->sp = (c->sp - 0x80ull) & ~15ull;
    uint64_t key_buf = c->sp + 0x20ull;  // 32 bytes (matches x29-0x90)
    uint64_t out_buf = c->sp + 0x00ull;  // 24 bytes (matches x29-0xa8)
    memset((void *)(uintptr_t)out_buf, 0, 24);
    *(uint64_t *)(uintptr_t)(key_buf + 0x00ull) = 0xfb0600093042adfcull;  // main_069.c:5005-5011
    *(uint64_t *)(uintptr_t)(key_buf + 0x08ull) = sp_hash;
    *(uint64_t *)(uintptr_t)(key_buf + 0x10ull) = form_hash;
    *(uint64_t *)(uintptr_t)(key_buf + 0x18ull) = tag_val;

    c->x[0] = db_ptr;
    c->x[1] = key_buf;
    c->x[2] = out_buf;
    rt_call_original(c, PK_WILD_FORM_LOOKUP_B);
    uint8_t got_form = *(const uint8_t *)(uintptr_t)(out_buf + 0x04ull);
    c->sp = save_sp;
    return got_form == target_form;
}

// Locate FlatBuffer placement template for (species, form) in the current zone (main_069.c:4911-5241).
static uint64_t find_encount_fb_entry(Cpu *c, uint64_t field_mgr, uint16_t species, uint8_t form) {
    uint64_t res_obj = *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FMGR_RESOBJ);
    if (!valid_guest_ptr(res_obj)) return 0;
    uint64_t fb_buf = *(const uint64_t *)(uintptr_t)(res_obj + OFF_RESOBJ_FBBUF);
    if (!valid_guest_ptr(fb_buf)) return 0;

    uint64_t fb_root = fb_buf + *(const uint32_t *)(uintptr_t)fb_buf;
    uint64_t vec_ptr = fb_read_table(fb_root, 0xE);
    if (!valid_guest_ptr(vec_ptr)) return 0;

    uint32_t count = *(const uint32_t *)(uintptr_t)vec_ptr;
    if (count == 0 || count > 4096) return 0;
    uint64_t elems = vec_ptr + 4ull;

    c->x[0] = (uint64_t)species;
    rt_call_original(c, PK_WILD_SPECIES_HASH);
    uint64_t target_hash = c->x[0];

    uint64_t first_match = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t elem_addr = elems + (uint64_t)i * 4ull;
        uint64_t entry = elem_addr + *(const uint32_t *)(uintptr_t)elem_addr;
        uint64_t sub1 = fb_read_table(entry, 0x4);
        uint64_t sub2 = fb_read_table(sub1, 0x4);
        if (!sub2) continue;
        uint64_t sp_hash = fb_read_u64(sub2, 0x8);
        if (sp_hash != target_hash) continue;

        if (!first_match) first_match = entry;
        if (fb_entry_matches_form(c, sub2, form)) {
            return entry;
        }
    }
    return first_match;
}

// Spawn a mirrored EncountPokemon on Client (exact mirror of main_069.c:5235-5716).
static uint64_t spawn_client_wild(Cpu *c, uint64_t field_mgr, uint64_t entity_mgr, const NetWildSpawnPkt *pkt) {
    uint64_t fb_entry = find_encount_fb_entry(c, field_mgr, pkt->species, pkt->form);
    if (!valid_guest_ptr(fb_entry)) {
        LOG("[net/wild] no FlatBuffer template for species=%u form=%u in current zone\n",
            (unsigned)pkt->species, (unsigned)pkt->form);
        return 0;
    }

    uint64_t alloc = *(const uint64_t *)(uintptr_t)(entity_mgr + OFF_ENTMGR_ALLOC);
    if (!valid_guest_ptr(alloc)) return 0;
    uint64_t alloc_vtbl = *(const uint64_t *)(uintptr_t)alloc;
    if (!valid_guest_ptr(alloc_vtbl)) return 0;
    uint64_t fn_alloc = *(const uint64_t *)(uintptr_t)(alloc_vtbl + 0x10ull);
    if (!valid_guest_ptr(fn_alloc)) return 0;

    // Push alloc onto GFL_NEW TLS heap stack (main_069.c:5243-5265)
    uint64_t tls_blk = 0;
    bool tls_pushed = false;
    uint64_t tls_key_ptr = *(const uint64_t *)(uintptr_t)GOT_TLS_HEAP_KEY;
    if (valid_guest_ptr(tls_key_ptr)) {
        uint32_t tls_key = *(const uint32_t *)(uintptr_t)tls_key_ptr;
        c->x[0] = (uint64_t)tls_key;
        rt_call_original(c, PK_WILD_TLS_GET);
        tls_blk = c->x[0];
        if (valid_guest_ptr(tls_blk)) {
            uint64_t depth = *(const uint64_t *)(uintptr_t)(tls_blk + 0x80ull);
            if (depth < 0x10ull) {
                *(uint64_t *)(uintptr_t)(tls_blk + (depth << 3)) = alloc;
                *(uint64_t *)(uintptr_t)(tls_blk + 0x80ull) = depth + 1ull;
                tls_pushed = true;
            }
        }
    }

    // Allocate 0x10D0 bytes (16-byte aligned)
    c->x[0] = alloc;
    c->x[1] = ENCOUNT_POKE_SIZE;
    c->x[2] = 0x10ull;
    rt_call_original(c, fn_alloc);
    uint64_t poke = c->x[0];
    if (!valid_guest_ptr(poke)) {
        if (tls_pushed) {
            uint64_t depth = *(const uint64_t *)(uintptr_t)(tls_blk + 0x80ull);
            if (depth > 0) *(uint64_t *)(uintptr_t)(tls_blk + 0x80ull) = depth - 1ull;
        }
        return 0;
    }

    // Construct EncountPokemon(poke, alloc, entity_mgr + 0x68, fb_entry)
    c->x[0] = poke;
    c->x[1] = alloc;
    c->x[2] = entity_mgr + OFF_ENTMGR_CTX;
    c->x[3] = fb_entry;
    rt_call_original(c, PK_WILD_CTOR);

    // GFL_NEW allocator metadata required for operator delete on despawn (main_069.c:5305-5309)
    *(uint64_t *)(uintptr_t)(poke + 8ull) = alloc;
    *(uint64_t *)(uintptr_t)(poke + 16ull) = poke;
    *(uint64_t *)(uintptr_t)(poke + 24ull) = ENCOUNT_POKE_SIZE;
    *(uint64_t *)(uintptr_t)(poke + 32ull) = 0x10ull;

    if (tls_pushed) {
        uint64_t depth = *(const uint64_t *)(uintptr_t)(tls_blk + 0x80ull);
        if (depth > 0) *(uint64_t *)(uintptr_t)(tls_blk + 0x80ull) = depth - 1ull;
    }

    // Register in entity_mgr + 0xF0 pending vector (main_069.c:5319-5383).
    // IMPORTANT: PK_WILD_PUSH_PENDING (f_7000229940) MOVES ownership from *sp_tmp into the vector
    // and zeroes *sp_tmp (main_042.c:2429-2431). Only release *sp_tmp if it remained non-null!
    ref_add_guest(c, poke);
    uint64_t save_sp = c->sp;
    c->sp = (c->sp - 0x20ull) & ~15ull;
    uint64_t sp_tmp = c->sp;
    *(uint64_t *)(uintptr_t)sp_tmp = poke;
    c->x[0] = entity_mgr + OFF_ENTMGR_PENDING;
    c->x[1] = sp_tmp;
    rt_call_original(c, PK_WILD_PUSH_PENDING);
    uint64_t leftover = *(const uint64_t *)(uintptr_t)sp_tmp;
    c->sp = save_sp;
    if (valid_guest_ptr(leftover)) {
        ref_release_guest(c, leftover);
    }

    // Populate exact Host attributes & transform
    float *quat = (float *)(uintptr_t)(poke + OFF_EP_QUAT);
    float *pos  = (float *)(uintptr_t)(poke + OFF_EP_POS);
    float *orig = (float *)(uintptr_t)(poke + OFF_EP_SPAWN_ORIGIN);
    quat[0] = pkt->quat[0]; quat[1] = pkt->quat[1]; quat[2] = pkt->quat[2]; quat[3] = pkt->quat[3];
    pos[0]  = pkt->pos[0];  pos[1]  = pkt->pos[1];  pos[2]  = pkt->pos[2];  pos[3]  = 0.0f;
    orig[0] = pkt->pos[0];  orig[1] = pkt->pos[1];  orig[2] = pkt->pos[2];  orig[3] = 0.0f;
    *(uint8_t  *)(uintptr_t)(poke + OFF_EP_DIRTY)      = 1u;
    *(uint32_t *)(uintptr_t)(poke + OFF_EP_GENDER)     = pkt->gender;
    *(uint8_t  *)(uintptr_t)(poke + OFF_EP_SHINY)      = pkt->is_shiny ? 1u : 0u;
    *(uint32_t *)(uintptr_t)(poke + OFF_EP_LEVEL)      = pkt->level;
    *(uint16_t *)(uintptr_t)(poke + OFF_EP_WEIGHT)     = pkt->weight_scalar;
    *(uint16_t *)(uintptr_t)(poke + OFF_EP_HEIGHT)     = pkt->height_scalar;
    *(uint32_t *)(uintptr_t)(poke + OFF_EP_AURA)       = pkt->aura_size_type;
    for (int k = 0; k < 6; k++) {
        *(uint32_t *)(uintptr_t)(poke + OFF_EP_IV0 + (uint64_t)k * 4ull) = pkt->iv[k];
    }
    *(uint32_t *)(uintptr_t)(poke + OFF_EP_SPAWN_TYPE) = pkt->spawn_type;
    *(uint64_t *)(uintptr_t)(poke + OFF_EP_AREA_HASH)  = pkt->area_hash;

    // Trigger model + aura/shiny particle loading (poke->vtable[+0x108])
    uint64_t poke_vtbl = *(const uint64_t *)(uintptr_t)poke;
    if (valid_guest_ptr(poke_vtbl)) {
        uint64_t fn_load = *(const uint64_t *)(uintptr_t)(poke_vtbl + 0x108ull);
        if (valid_guest_ptr(fn_load)) {
            c->x[0] = poke;
            rt_call_original(c, fn_load);
        }
    }

    // Flush pending actor into active list entity_mgr + 0x130 (entity_mgr->vtable[+0x50](entity_mgr, 1))
    uint64_t em_vtbl = *(const uint64_t *)(uintptr_t)entity_mgr;
    if (valid_guest_ptr(em_vtbl)) {
        uint64_t fn_commit = *(const uint64_t *)(uintptr_t)(em_vtbl + 0x50ull);
        if (valid_guest_ptr(fn_commit)) {
            c->x[0] = entity_mgr;
            c->x[1] = 1ull;
            rt_call_original(c, fn_commit);
        }
    }

    return poke;
}

// ============================================================================
// Network packet handlers (called from net_core background thread)
// ============================================================================

static void on_pkt_wild_spawn(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (net_is_host() || len != sizeof(NetWildSpawnPkt)) return;
    NetWildSpawnPkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));

    pthread_mutex_lock(&g_wild_lock);
    if (g_client_spawn_q_len < WILD_QUEUE_CAP) {
        g_client_spawn_q[g_client_spawn_q_len++] = pkt;
    }
    pthread_mutex_unlock(&g_wild_lock);
}

static void on_pkt_wild_despawn(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (net_is_host() || len != sizeof(NetWildIdPkt)) return;
    NetWildIdPkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));

    pthread_mutex_lock(&g_wild_lock);
    if (g_client_despawn_q_len < WILD_QUEUE_CAP) {
        g_client_despawn_q[g_client_despawn_q_len++] = pkt.net_id;
    }
    pthread_mutex_unlock(&g_wild_lock);
}

static void on_pkt_wild_claim(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (!net_is_host() || len != sizeof(NetWildIdPkt)) return;
    NetWildIdPkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));

    pthread_mutex_lock(&g_wild_lock);
    if (g_host_claim_q_len < WILD_QUEUE_CAP) {
        g_host_claim_q[g_host_claim_q_len++] = pkt.net_id;
    }
    pthread_mutex_unlock(&g_wild_lock);
}

static void on_pkt_wild_sync_req(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type; (void)payload; (void)len;
    if (!net_is_host()) return;
    pthread_mutex_lock(&g_wild_lock);
    g_host_sync_req_pending = true;
    pthread_mutex_unlock(&g_wild_lock);
}

void net_wild_on_udp(const uint8_t *data, uint32_t len) {
    if (net_is_host() || len < 24u) return;
    uint32_t magic, seq, count;
    uint64_t area_id;
    memcpy(&magic,   data + 0,  4);
    memcpy(&seq,     data + 4,  4);
    memcpy(&area_id, data + 8,  8);
    memcpy(&count,   data + 16, 4);
    if (magic != WILD_UDP_MAGIC || count > WILD_MAX_SYNC) return;
    if (len < 24u + count * (uint32_t)sizeof(NetWildTransform)) return;

    pthread_mutex_lock(&g_wild_lock);
    bool newer = (g_wild_udp_rx_seq == 0) || (seq > g_wild_udp_rx_seq) || (g_wild_udp_rx_seq - seq > 100u);
    if (newer) {
        g_wild_udp_rx_seq = seq;
        for (uint32_t i = 0; i < count; i++) {
            NetWildTransform tr;
            memcpy(&tr, data + 24u + i * sizeof(NetWildTransform), sizeof(tr));
            for (int j = 0; j < WILD_MAX_SYNC; j++) {
                if (g_client_wilds[j].used && g_client_wilds[j].net_id == tr.net_id) {
                    memcpy(g_client_wilds[j].target_pos,  tr.pos,  sizeof(tr.pos));
                    memcpy(g_client_wilds[j].target_quat, tr.quat, sizeof(tr.quat));
                    g_client_wilds[j].has_target = true;
                    g_client_wilds[j].last_udp_seq = seq;
                    break;
                }
            }
        }
    }
    pthread_mutex_unlock(&g_wild_lock);
}

// ============================================================================
// Guest function hooks
// ============================================================================

// Suppress local random wild Pokemon spawning on Client when in Host's world.
static int on_wild_spawner(Cpu *c, uint64_t addr) {
    (void)addr;
    if (!net_is_enabled() || net_is_host() || !net_is_connected() || !is_pikachu_100()) return 0;
    if (!net_overworld_same_map()) return 0;
    c->x[0] = 0ull;
    return 1;
}

// Suppress local wander/alert/proximity AI on Client-mirrored wild Pokemon.
static int on_wild_ai_helper(Cpu *c, uint64_t addr) {
    (void)addr;
    if (!net_is_enabled() || net_is_host() || !net_is_connected() || !is_pikachu_100()) return 0;
    uint64_t poke = c->x[0];
    if (!valid_guest_ptr(poke)) return 0;

    bool is_mirrored = false;
    pthread_mutex_lock(&g_wild_lock);
    for (int i = 0; i < WILD_MAX_SYNC; i++) {
        if (g_client_wilds[i].used && g_client_wilds[i].ptr == poke) {
            is_mirrored = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_wild_lock);
    return is_mirrored ? 1 : 0;
}

// Observer on WILD_BUILDER (f_70003058c0): fires the instant P1 touches a wild Pokemon.
// Immediately notifies the peer so the touched Pokemon disappears from their overworld.
static void on_wild_builder(Cpu *c, uint64_t addr) {
    (void)addr;
    if (!net_is_enabled() || !net_is_connected() || !is_pikachu_100()) return;
    uint64_t holder = c->x[1];
    if (!valid_guest_ptr(holder)) return;
    uint64_t touched = *(const uint64_t *)(uintptr_t)holder;
    if (!valid_guest_ptr(touched)) return;

    uint32_t found_id = 0;
    bool host = net_is_host();

    pthread_mutex_lock(&g_wild_lock);
    if (host) {
        for (int i = 0; i < WILD_MAX_SYNC; i++) {
            if (g_host_wilds[i].used && g_host_wilds[i].ptr == touched) {
                found_id = g_host_wilds[i].net_id;
                g_host_wilds[i].used = false;
                break;
            }
        }
    } else {
        for (int i = 0; i < WILD_MAX_SYNC; i++) {
            if (g_client_wilds[i].used && g_client_wilds[i].ptr == touched) {
                found_id = g_client_wilds[i].net_id;
                g_client_wilds[i].used = false;
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_wild_lock);

    if (found_id != 0) {
        NetWildIdPkt pkt = { found_id };
        if (host) {
            net_send_reliable(PKT_WILD_DESPAWN, &pkt, (uint32_t)sizeof(pkt));
            LOG("[net/wild] Host touched wild id=%u -> sent PKT_WILD_DESPAWN\n", found_id);
        } else {
            net_send_reliable(PKT_WILD_CLAIM, &pkt, (uint32_t)sizeof(pkt));
            LOG("[net/wild] Client touched wild id=%u -> sent PKT_WILD_CLAIM\n", found_id);
        }
    }
}

// ============================================================================
// Per-frame synchronization (game thread, called from net_overworld on_field_update)
// ============================================================================

static void host_tick_wilds(Cpu *c, uint64_t entity_mgr, const uint64_t *actors, uint64_t count,
                            uint64_t encount_vtbl, bool same_world, const NetOverworldState *loc, uint64_t now) {
    // 1. Process Client claims (Client touched a wild Pokemon -> despawn it on Host!)
    uint32_t claims[WILD_QUEUE_CAP];
    int n_claims = 0;
    bool need_full_sync = false;
    pthread_mutex_lock(&g_wild_lock);
    if (g_host_claim_q_len > 0) {
        n_claims = g_host_claim_q_len;
        memcpy(claims, g_host_claim_q, (size_t)n_claims * sizeof(uint32_t));
        g_host_claim_q_len = 0;
    }
    if (g_host_sync_req_pending) {
        need_full_sync = true;
        g_host_sync_req_pending = false;
    }
    if (same_world && !g_was_same_world) {
        need_full_sync = true;
    }
    g_was_same_world = same_world;
    for (int i = 0; i < WILD_MAX_SYNC; i++) g_host_wilds[i].seen_this_frame = false;
    pthread_mutex_unlock(&g_wild_lock);

    for (int k = 0; k < n_claims; k++) {
        uint64_t victim = 0;
        pthread_mutex_lock(&g_wild_lock);
        for (int i = 0; i < WILD_MAX_SYNC; i++) {
            if (g_host_wilds[i].used && g_host_wilds[i].net_id == claims[k]) {
                victim = g_host_wilds[i].ptr;
                g_host_wilds[i].used = false;
                break;
            }
        }
        pthread_mutex_unlock(&g_wild_lock);
        if (victim && actor_in_list(victim, actors, count) && is_encount_actor(victim, encount_vtbl)) {
            request_actor_despawn(c, victim);
            LOG("[net/wild] Client claimed wild id=%u -> despawned on Host\n", claims[k]);
        }
    }

    // 2. Scan active EncountPokemon on Host
    for (uint64_t a = 0; a < count; a++) {
        uint64_t poke = actors[a];
        if (!is_encount_actor(poke, encount_vtbl)) continue;
        if (is_actor_pending_remove(c, poke)) continue;

        int slot = -1;
        int free_slot = -1;
        pthread_mutex_lock(&g_wild_lock);
        for (int i = 0; i < WILD_MAX_SYNC; i++) {
            if (g_host_wilds[i].used && g_host_wilds[i].ptr == poke) {
                slot = i;
                g_host_wilds[i].seen_this_frame = true;
                break;
            }
            if (!g_host_wilds[i].used && free_slot < 0) free_slot = i;
        }
        pthread_mutex_unlock(&g_wild_lock);

        if (slot < 0 && free_slot >= 0) {
            c->x[0] = poke; rt_call_original(c, PK_WILD_GET_SPECIES);
            uint16_t sp = (uint16_t)(c->x[0] & 0xFFFFu);
            c->x[0] = poke; rt_call_original(c, PK_WILD_GET_FORM);
            uint8_t fm = (uint8_t)(c->x[0] & 0xFFu);
            if (sp == 0) continue;  // not yet initialized

            NetWildSpawnPkt pkt;
            memset(&pkt, 0, sizeof(pkt));
            pkt.species        = sp;
            pkt.form           = fm;
            pkt.is_shiny       = *(const uint8_t  *)(uintptr_t)(poke + OFF_EP_SHINY) ? 1u : 0u;
            pkt.gender         = *(const uint32_t *)(uintptr_t)(poke + OFF_EP_GENDER);
            pkt.level          = *(const uint32_t *)(uintptr_t)(poke + OFF_EP_LEVEL);
            pkt.weight_scalar  = *(const uint16_t *)(uintptr_t)(poke + OFF_EP_WEIGHT);
            pkt.height_scalar  = *(const uint16_t *)(uintptr_t)(poke + OFF_EP_HEIGHT);
            pkt.aura_size_type = *(const uint32_t *)(uintptr_t)(poke + OFF_EP_AURA);
            for (int k = 0; k < 6; k++) {
                pkt.iv[k] = *(const uint32_t *)(uintptr_t)(poke + OFF_EP_IV0 + (uint64_t)k * 4ull);
            }
            pkt.spawn_type = *(const uint32_t *)(uintptr_t)(poke + OFF_EP_SPAWN_TYPE);
            pkt.area_hash  = *(const uint64_t *)(uintptr_t)(poke + OFF_EP_AREA_HASH);
            pkt.map_id     = loc->map_id;
            pkt.area_id    = loc->area_id;
            memcpy(pkt.pos,  (const void *)(uintptr_t)(poke + OFF_EP_POS),  sizeof(pkt.pos));
            memcpy(pkt.quat, (const void *)(uintptr_t)(poke + OFF_EP_QUAT), sizeof(pkt.quat));

            pthread_mutex_lock(&g_wild_lock);
            pkt.net_id = ++g_next_wild_id;
            g_host_wilds[free_slot].used = true;
            g_host_wilds[free_slot].seen_this_frame = true;
            g_host_wilds[free_slot].net_id = pkt.net_id;
            g_host_wilds[free_slot].ptr = poke;
            g_host_wilds[free_slot].info = pkt;
            pthread_mutex_unlock(&g_wild_lock);

            if (same_world && !need_full_sync) {
                net_send_reliable(PKT_WILD_SPAWN, &pkt, (uint32_t)sizeof(pkt));
                LOG("[net/wild] Host spawned wild id=%u sp=%u form=%u lv=%u shiny=%u -> sent\n",
                    pkt.net_id, (unsigned)pkt.species, (unsigned)pkt.form, pkt.level, (unsigned)pkt.is_shiny);
            }
        }
    }

    // 3. Detect disappeared wild Pokemon and notify Client
    uint32_t despawns[WILD_MAX_SYNC];
    int n_despawns = 0;
    pthread_mutex_lock(&g_wild_lock);
    for (int i = 0; i < WILD_MAX_SYNC; i++) {
        if (g_host_wilds[i].used && !g_host_wilds[i].seen_this_frame) {
            despawns[n_despawns++] = g_host_wilds[i].net_id;
            g_host_wilds[i].used = false;
        }
    }
    pthread_mutex_unlock(&g_wild_lock);

    for (int i = 0; i < n_despawns; i++) {
        if (same_world) {
            NetWildIdPkt pkt = { despawns[i] };
            net_send_reliable(PKT_WILD_DESPAWN, &pkt, (uint32_t)sizeof(pkt));
        }
    }

    // 4. Full snapshot resend if Client just joined our world
    if (need_full_sync && same_world) {
        NetWildSpawnPkt snaps[WILD_MAX_SYNC];
        int n_snaps = 0;
        pthread_mutex_lock(&g_wild_lock);
        for (int i = 0; i < WILD_MAX_SYNC; i++) {
            if (!g_host_wilds[i].used) continue;
            uint64_t poke = g_host_wilds[i].ptr;
            if (!actor_in_list(poke, actors, count)) continue;
            g_host_wilds[i].info.map_id  = loc->map_id;
            g_host_wilds[i].info.area_id = loc->area_id;
            memcpy(g_host_wilds[i].info.pos,  (const void *)(uintptr_t)(poke + OFF_EP_POS),  sizeof(float) * 3);
            memcpy(g_host_wilds[i].info.quat, (const void *)(uintptr_t)(poke + OFF_EP_QUAT), sizeof(float) * 4);
            snaps[n_snaps++] = g_host_wilds[i].info;
        }
        pthread_mutex_unlock(&g_wild_lock);
        for (int i = 0; i < n_snaps; i++) {
            net_send_reliable(PKT_WILD_SPAWN, &snaps[i], (uint32_t)sizeof(snaps[i]));
        }
        if (n_snaps > 0) {
            LOG("[net/wild] sent full wild snapshot (%d Pokemon) to Client\n", n_snaps);
        }
    }

    // 5. Stream positions/rotations at 20 Hz over UDP while Client is in the same world
    (void)entity_mgr;
    if (same_world && (now - g_last_wild_udp_ns >= WILD_SEND_INTERVAL_NS)) {
        g_last_wild_udp_ns = now;
        NetWildMovePkt mpkt;
        memset(&mpkt, 0, sizeof(mpkt));
        mpkt.magic   = WILD_UDP_MAGIC;
        mpkt.seq     = ++g_wild_udp_tx_seq;
        mpkt.area_id = loc->area_id;

        pthread_mutex_lock(&g_wild_lock);
        for (int i = 0; i < WILD_MAX_SYNC && mpkt.count < WILD_MAX_SYNC; i++) {
            if (!g_host_wilds[i].used) continue;
            uint64_t poke = g_host_wilds[i].ptr;
            if (!actor_in_list(poke, actors, count)) continue;
            NetWildTransform *tr = &mpkt.items[mpkt.count++];
            tr->net_id = g_host_wilds[i].net_id;
            memcpy(tr->pos,  (const void *)(uintptr_t)(poke + OFF_EP_POS),  sizeof(tr->pos));
            memcpy(tr->quat, (const void *)(uintptr_t)(poke + OFF_EP_QUAT), sizeof(tr->quat));
        }
        pthread_mutex_unlock(&g_wild_lock);

        // Send even when mpkt.count == 0 (24 bytes) so Client can reconcile stale wilds against Host's live set
        uint32_t bytes = 24u + mpkt.count * (uint32_t)sizeof(NetWildTransform);
        net_send_udp(&mpkt, bytes);
    }
}

static void client_tick_wilds(Cpu *c, uint64_t field_mgr, uint64_t entity_mgr, const uint64_t *actors,
                              uint64_t count, uint64_t encount_vtbl, bool same_world, const NetOverworldState *loc) {
    bool joined_world = false;
    bool left_world = false;

    pthread_mutex_lock(&g_wild_lock);
    bool area_changed = (loc->area_id != 0 && loc->area_id != g_last_area_id);
    if (loc->area_id != 0) g_last_area_id = loc->area_id;

    if (same_world && (!g_was_same_world || area_changed)) {
        joined_world = true;
        memset(g_client_wilds, 0, sizeof(g_client_wilds));
        g_client_spawn_q_len = 0;
        g_client_despawn_q_len = 0;
        g_wild_udp_rx_seq = 0;
    } else if (!same_world && g_was_same_world) {
        left_world = true;
        memset(g_client_wilds, 0, sizeof(g_client_wilds));
        g_client_spawn_q_len = 0;
        g_client_despawn_q_len = 0;
    }
    g_was_same_world = same_world;
    pthread_mutex_unlock(&g_wild_lock);

    if (joined_world) {
        // Clear any pre-existing local random wild Pokemon so the world matches Host 1:1
        int cleared = 0;
        for (uint64_t a = 0; a < count; a++) {
            uint64_t poke = actors[a];
            if (is_encount_actor(poke, encount_vtbl) && !is_actor_pending_remove(c, poke)) {
                request_actor_despawn(c, poke);
                cleared++;
            }
        }
        uint8_t dummy = 1;
        net_send_reliable(PKT_WILD_SYNC_REQ, &dummy, 1);
        LOG("[net/wild] Client joined Host world (cleared %d local wilds) -> requested full wild sync\n", cleared);
    }
    if (left_world || !same_world) return;

    // 1. Drain spawn & despawn queues
    NetWildSpawnPkt spawns[WILD_QUEUE_CAP];
    uint32_t despawns[WILD_QUEUE_CAP];
    int n_spawns = 0, n_despawns = 0;
    pthread_mutex_lock(&g_wild_lock);
    if (g_client_spawn_q_len > 0) {
        n_spawns = g_client_spawn_q_len;
        memcpy(spawns, g_client_spawn_q, (size_t)n_spawns * sizeof(NetWildSpawnPkt));
        g_client_spawn_q_len = 0;
    }
    if (g_client_despawn_q_len > 0) {
        n_despawns = g_client_despawn_q_len;
        memcpy(despawns, g_client_despawn_q, (size_t)n_despawns * sizeof(uint32_t));
        g_client_despawn_q_len = 0;
    }
    pthread_mutex_unlock(&g_wild_lock);

    // 2. Process despawns (mark pending_despawn if actor hasn't finished committing yet)
    for (int k = 0; k < n_despawns; k++) {
        uint64_t victim = 0;
        pthread_mutex_lock(&g_wild_lock);
        for (int i = 0; i < WILD_MAX_SYNC; i++) {
            if (g_client_wilds[i].used && g_client_wilds[i].net_id == despawns[k]) {
                victim = g_client_wilds[i].ptr;
                if (victim && actor_in_list(victim, actors, count) && is_encount_actor(victim, encount_vtbl)) {
                    g_client_wilds[i].used = false;
                } else {
                    g_client_wilds[i].pending_despawn = true;
                    victim = 0;  // will be despawned as soon as it commits into entity_mgr + 0x130
                }
                break;
            }
        }
        pthread_mutex_unlock(&g_wild_lock);
        if (victim) {
            request_actor_despawn(c, victim);
        }
    }

    // 3. Process spawns (skip any net_id already cancelled by a despawn in this same batch)
    for (int k = 0; k < n_spawns; k++) {
        if (spawns[k].area_id != 0 && loc->area_id != 0 && spawns[k].area_id != loc->area_id) continue;

        bool cancelled = false;
        for (int d = 0; d < n_despawns; d++) {
            if (despawns[d] == spawns[k].net_id) { cancelled = true; break; }
        }
        if (cancelled) continue;

        bool already = false;
        int free_slot = -1;
        pthread_mutex_lock(&g_wild_lock);
        for (int i = 0; i < WILD_MAX_SYNC; i++) {
            if (g_client_wilds[i].used && g_client_wilds[i].net_id == spawns[k].net_id) {
                already = true;
                break;
            }
            if (!g_client_wilds[i].used && free_slot < 0) free_slot = i;
        }
        pthread_mutex_unlock(&g_wild_lock);
        if (already || free_slot < 0) continue;

        uint64_t poke = spawn_client_wild(c, field_mgr, entity_mgr, &spawns[k]);
        if (poke) {
            pthread_mutex_lock(&g_wild_lock);
            g_client_wilds[free_slot].used = true;
            g_client_wilds[free_slot].has_target = true;
            g_client_wilds[free_slot].pending_despawn = false;
            g_client_wilds[free_slot].spawn_grace = 90;
            g_client_wilds[free_slot].last_udp_seq = g_wild_udp_rx_seq;
            g_client_wilds[free_slot].net_id = spawns[k].net_id;
            g_client_wilds[free_slot].ptr = poke;
            memcpy(g_client_wilds[free_slot].target_pos,  spawns[k].pos,  sizeof(float) * 3);
            memcpy(g_client_wilds[free_slot].target_quat, spawns[k].quat, sizeof(float) * 4);
            pthread_mutex_unlock(&g_wild_lock);
            LOG("[net/wild] Client mirrored wild id=%u sp=%u form=%u lv=%u shiny=%u\n",
                spawns[k].net_id, (unsigned)spawns[k].species, (unsigned)spawns[k].form,
                spawns[k].level, (unsigned)spawns[k].is_shiny);
        }
    }

    // Re-read actor list in case spawn_client_wild committed new actors
    const uint64_t *cur_actors = *(const uint64_t *const *)(uintptr_t)(entity_mgr + OFF_ENTMGR_ACTORS);
    uint64_t cur_count = *(const uint64_t *)(uintptr_t)(entity_mgr + OFF_ENTMGR_COUNT);
    if (!valid_guest_ptr((uint64_t)(uintptr_t)cur_actors) || cur_count > 1024) return;

    // 4. Reconcile tracked wilds (handle delayed despawns, UDP staleness, and smooth interpolation)
    uint64_t to_despawn[WILD_MAX_SYNC];
    int n_to_despawn = 0;

    pthread_mutex_lock(&g_wild_lock);
    uint32_t cur_udp_seq = g_wild_udp_rx_seq;
    for (int i = 0; i < WILD_MAX_SYNC; i++) {
        if (!g_client_wilds[i].used) continue;
        uint64_t poke = g_client_wilds[i].ptr;
        bool in_list = actor_in_list(poke, cur_actors, cur_count) && is_encount_actor(poke, encount_vtbl);

        if (!in_list) {
            if (g_client_wilds[i].spawn_grace > 0) {
                g_client_wilds[i].spawn_grace--;
            } else {
                g_client_wilds[i].used = false;
            }
            continue;
        }
        g_client_wilds[i].spawn_grace = 0;

        // Despawn if marked pending_despawn OR absent from Host's authoritative UDP stream for >= 25 ticks (~1.25s)
        bool stale = (cur_udp_seq > g_client_wilds[i].last_udp_seq) &&
                     (cur_udp_seq - g_client_wilds[i].last_udp_seq >= 25u);
        if (g_client_wilds[i].pending_despawn || stale) {
            if (n_to_despawn < WILD_MAX_SYNC) to_despawn[n_to_despawn++] = poke;
            g_client_wilds[i].used = false;
            continue;
        }

        // Keep life_timer and idle counter pinned so Client never self-despawns or triggers wander AI
        *(uint32_t *)(uintptr_t)(poke + OFF_EP_LIFE_TIMER) = 0u;
        *(uint32_t *)(uintptr_t)(poke + OFF_EP_IDLE_CTR)   = 0u;

        if (!g_client_wilds[i].has_target) continue;
        float *pos  = (float *)(uintptr_t)(poke + OFF_EP_POS);
        float *quat = (float *)(uintptr_t)(poke + OFF_EP_QUAT);
        const float *tp = g_client_wilds[i].target_pos;
        const float *tq = g_client_wilds[i].target_quat;

        float dx = tp[0] - pos[0];
        float dy = tp[1] - pos[1];
        float dz = tp[2] - pos[2];
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);

        if (dist > WILD_SNAP_DIST_CM) {
            pos[0] = tp[0]; pos[1] = tp[1]; pos[2] = tp[2];
            quat[0] = tq[0]; quat[1] = tq[1]; quat[2] = tq[2]; quat[3] = tq[3];
        } else {
            pos[0] += dx * WILD_POS_LERP_ALPHA;
            pos[1] += dy * WILD_POS_LERP_ALPHA;
            pos[2] += dz * WILD_POS_LERP_ALPHA;

            float qx = tq[0], qy = tq[1], qz = tq[2], qw = tq[3];
            float dot = quat[0] * qx + quat[1] * qy + quat[2] * qz + quat[3] * qw;
            if (dot < 0.0f) { qx = -qx; qy = -qy; qz = -qz; qw = -qw; }
            float rx = quat[0] + (qx - quat[0]) * WILD_ROT_LERP_ALPHA;
            float ry = quat[1] + (qy - quat[1]) * WILD_ROT_LERP_ALPHA;
            float rz = quat[2] + (qz - quat[2]) * WILD_ROT_LERP_ALPHA;
            float rw = quat[3] + (qw - quat[3]) * WILD_ROT_LERP_ALPHA;
            float len = sqrtf(rx * rx + ry * ry + rz * rz + rw * rw);
            if (len > 1e-5f) {
                quat[0] = rx / len; quat[1] = ry / len; quat[2] = rz / len; quat[3] = rw / len;
            }
        }
        *(uint8_t *)(uintptr_t)(poke + OFF_EP_DIRTY) = 1u;
    }

    // 5. Strict 1:1 authority: purge any untracked EncountPokemon on Client (e.g. restored by f_700030dd40)
    uint64_t untracked[WILD_MAX_SYNC];
    int n_untracked = 0;
    for (uint64_t a = 0; a < cur_count && n_untracked < WILD_MAX_SYNC; a++) {
        uint64_t poke = cur_actors[a];
        if (!is_encount_actor(poke, encount_vtbl)) continue;
        bool tracked = false;
        for (int i = 0; i < WILD_MAX_SYNC; i++) {
            if (g_client_wilds[i].used && g_client_wilds[i].ptr == poke) {
                tracked = true;
                break;
            }
        }
        if (!tracked) untracked[n_untracked++] = poke;
    }
    pthread_mutex_unlock(&g_wild_lock);

    for (int i = 0; i < n_to_despawn; i++) {
        if (!is_actor_pending_remove(c, to_despawn[i])) {
            request_actor_despawn(c, to_despawn[i]);
        }
    }
    for (int i = 0; i < n_untracked; i++) {
        if (!is_actor_pending_remove(c, untracked[i])) {
            request_actor_despawn(c, untracked[i]);
        }
    }
}

void net_wild_on_field_update(Cpu *c, uint64_t field_sys) {
    if (!net_is_enabled() || !is_pikachu_100()) return;
    if (!valid_guest_ptr(field_sys)) return;

    uint64_t field_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FSYS_FMGR);
    if (!valid_guest_ptr(field_mgr)) return;
    uint64_t entity_mgr = *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FMGR_ENTMGR);
    if (!valid_guest_ptr(entity_mgr)) return;

    uint64_t actors_addr = *(const uint64_t *)(uintptr_t)(entity_mgr + OFF_ENTMGR_ACTORS);
    uint64_t count       = *(const uint64_t *)(uintptr_t)(entity_mgr + OFF_ENTMGR_COUNT);
    if (!valid_guest_ptr(actors_addr) || count > 1024) return;
    const uint64_t *actors = (const uint64_t *)(uintptr_t)actors_addr;

    uint64_t encount_vtbl = get_encount_vtable();
    if (!encount_vtbl) return;

    NetOverworldState loc;
    if (!net_overworld_get_local(&loc)) return;
    bool same_world = net_is_connected() && net_overworld_same_map();
    uint64_t now = plat_now_ns();

    uint64_t save_x[32];
    u128 save_v[32];
    memcpy(save_x, c->x, sizeof(save_x));
    memcpy(save_v, c->v, sizeof(save_v));
    uint64_t save_sp = c->sp;

    if (net_is_host()) {
        host_tick_wilds(c, entity_mgr, actors, count, encount_vtbl, same_world, &loc, now);
    } else {
        client_tick_wilds(c, field_mgr, entity_mgr, actors, count, encount_vtbl, same_world, &loc);
    }

    memcpy(c->x, save_x, sizeof(save_x));
    memcpy(c->v, save_v, sizeof(save_v));
    c->sp = save_sp;
}

void net_wild_configure(void) {
    static bool hooked;
    if (hooked) return;
    hooked = true;

    net_register_handler(PKT_WILD_SPAWN,    on_pkt_wild_spawn);
    net_register_handler(PKT_WILD_DESPAWN,  on_pkt_wild_despawn);
    net_register_handler(PKT_WILD_CLAIM,    on_pkt_wild_claim);
    net_register_handler(PKT_WILD_SYNC_REQ, on_pkt_wild_sync_req);

    rt_register_fnhook(WILD_SPAWN_GROUND_REF, on_wild_spawner);
    rt_register_fnhook(WILD_SPAWN_SKY_REF,    on_wild_spawner);
    rt_register_fnhook(WILD_AI_ALERT_REF,     on_wild_ai_helper);
    rt_register_fnhook(WILD_AI_PROXIMITY_REF, on_wild_ai_helper);
    rt_register_fnhook(WILD_AI_IDLE_MOVE_REF, on_wild_ai_helper);
    rt_register_fnhook_observer(WILD_BUILDER_REF, on_wild_builder);

    LOG("[net/wild] Shared overworld wild Pokemon sync armed (Host-authoritative, 20Hz UDP)\n");
}
