// Online co-op Overworld synchronization (Fases 2 y 3).
// - Reads local map_id from FIELD_UPDATE and Player 1 (x, y, z, quat) from MOVE_FN.
// - Sends local state over UDP at 20Hz when connected.
// - When remote map_id matches local map_id, spawns native Player 2 (Support Trainer)
//   via FIELD_UPDATE flags (+0x18 bit 0x10) and smoothly interpolates P2's transform
//   (+0xA0 quat, +0xB0 pos, +0xC0 dirty) toward the remote player.
// - When remote map_id differs or peer disconnects, despawns P2 (+0x18 bit 0x20).
// All offsets verified and documented in docs/NET_OFFSETS.md.
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../rt.h"
#include "net_core.h"
#include "net_battle.h"
#include "net_overworld.h"
#include "net_trade.h"
#include "net_wild.h"

void rt_register_fnhook(uint64_t addr, int (*fn)(Cpu *c, uint64_t addr));                    // runtime/fnhook.c
void rt_register_fnhook_observer(uint64_t addr, void (*obs)(Cpu *c, uint64_t addr));       // runtime/fnhook.c
void rt_register_fnhook_post_observer(uint64_t addr, void (*obs)(Cpu *c, uint64_t addr));  // runtime/fnhook.c
void rt_call_original(Cpu *c, uint64_t addr);                                               // runtime/fnhook.c
uint64_t rt_addr(uint64_t eevee);  // runtime/fnhook.c

// Eevee 1.0.0 addresses (automatically translated to Pikachu 1.0.0 / Eevee 1.0.2 by fnhook.c)
#define OW_FIELD_UPDATE     0x70002f8bb0ull  // Pikachu 1.0.0: 0x70002f8b80
#define OW_MOVE_FN          0x700021b720ull  // Pikachu 1.0.0: 0x700021b6f0
#define OW_AMX_EVENT_START  0x700017a7f0ull  // Pikachu 1.0.0: 0x700017a7c0 (EventSystem::StartScript)
#define OW_P2_DROPOUT_UPD   0x7000288da0ull  // Pikachu 1.0.0: 0x7000288d70 (2P Drop-Out Event OnUpdate)
#define OW_P2_DROPIN_UPD    0x70003180a0ull  // Pikachu 1.0.0: 0x7000318070 (2P Drop-In Event OnUpdate)
#define OW_MAP_CHANGE       0x70002901a0ull  // Pikachu 1.0.0: 0x7000290170, Eevee 1.0.2: 0x7000290070 (Field::RequestMapChange)
#define OW_GET_FOLLOW_PARAM 0x7000245020ull  // Pikachu 1.0.0: 0x7000244ff0, Eevee 1.0.2: 0x7000244ef0 (GetFollowPokemonParam)

// Pikachu 1.0.0 PokemonParam / CoreParam helpers for remote following-Pokemon sync (verified in main_165.c)
#define PK_PARAM_CREATE     0x7000722970ull  // PokemonParam::Create(unused, heap, &heap, &species, &level, &id)
#define PK_PARAM_SPECIES    0x70007248f0ull  // PokemonParam::GetSpecies(param)
#define PK_PARAM_FORM       0x70007269f0ull  // PokemonParam::GetFormNo(param)
#define PK_PARAM_GENDER     0x7000727be0ull  // PokemonParam::GetSex(param)
#define PK_PARAM_SHINY      0x7000728c30ull  // PokemonParam::IsRare(param)
#define PK_CORE_SERIALIZE   0x7000729a50ull  // CoreParam::Serialize(core, guest_buf_260)
#define PK_CORE_DESERIALIZE 0x7000729bb0ull  // CoreParam::Deserialize(core, guest_buf_260)
#define OFF_FIELDMGR_PARTY  0x60ull          // field_mgr -> PokeParty *
#define OFF_PARAM_CORE      0x98ull          // PokemonParam -> CoreParam *
#define PB7_FULL_SIZE       0x104u           // 260 bytes serialized CoreParam (PB7)

// Verified offsets (docs/NET_OFFSETS.md)
#define OFF_FIELDHOLDER_FLAGS 0x18ull   // x19 (FIELD_UPDATE) -> uint8_t flags (bit 0x10 spawn 2P, bit 0x20 despawn 2P)
#define OFF_FIELDSYS_MGR      0x98ull   // field_sys  -> field_mgr
#define OFF_FIELDMGR_ZONE     0xB8ull   // field_mgr  -> zone_mgr
#define OFF_ZONEMGR_SCENE     0x280ull  // zone_mgr   -> loaded scene/area StringObj (main_038.c:96,226)
#define OFF_SCENEOBJ_HASH     0x58ull   // scene_obj  -> uint64_t area_id (64-bit loaded world hash, main_038.c:97,106)
#define OFF_SCENEOBJ_NAME     0x60ull   // scene_obj  -> const char * area_name (main_038.c:320-322)
#define OFF_ZONEMGR_OBJ0      0x328ull  // zone_mgr   -> zone_obj[0]
#define OFF_ZONEMGR_COUNT     0x378ull  // zone_mgr   -> uint32_t zone_count
#define OFF_ZONEOBJ_ID        0x3C0ull  // zone_obj   -> uint64_t map_id (zone hash)

#define OFF_PLAYER_QUAT       0xA0ull   // PlayerEntity -> float[4] (qx, qy, qz, qw)
#define OFF_PLAYER_POS        0xB0ull   // PlayerEntity -> float[4] (x, y, z, w)
#define OFF_PLAYER_DIRTY      0xC0ull   // PlayerEntity -> uint8_t transform dirty flag
#define OFF_PLAYER_INDEX      0xB20ull  // PlayerEntity -> uint32_t (0 = P1, 1 = P2)
#define OFF_MOVECOMP_STATE    0x60ull   // move_comp (x0 in MOVE_FN) -> uint32_t (1=idle, 3=walk, 2=run)

// Input manager GOT slot (verified in MOVE_FN main_037.c:21638 & f_700013f270/f_700013f600):
// input_sys = **(uint64_t ***)GOT_INPUT_SYS; P2 stick float[2] at input_sys + 0x158 (0x70 + 0x80 + 0x68).
#define GOT_INPUT_SYS         0x70015faea0ull
#define OFF_INPUTSYS_P2_STICK 0x158ull

// SaveData / FieldSubMgr singleton GOT slot (verified in main_049.c:10461-10476 & main_235.c:27525-27537)
#define GOT_SAVEDATA_MGR           0x70015fad08ull  // *(0x70015fa000 + 0xd08) -> +0x0 -> +0x98 = FieldSubMgr
#define OFF_FIELDSUBMGR_P2_DRESSUP 0xC38ull         // FieldSubMgr + 0xC38 -> P2 0x50-byte DressUp
#define OFF_SAVEOBJ_DRESSUP        0x160ull         // SaveData::GetDressUp (f_70001c9f00 -> save_obj + 0x160)
#define DRESSUP_SIZE               0x50u            // 80 bytes: +0x00 gender (0=boy,1=girl), +0x08..+0x40 8 hashes

// Heap manager GOT slot (verified in main_068.c:10878, main_073.c:5423, main_076.c:226, main_079.c:22776):
// FieldEventHeap = *(*(*(GOT_HEAP_MGR)) + 0x68) -> x0 of OW_MAP_CHANGE.
#define GOT_HEAP_MGR          0x70015faab8ull
#define FNV1A_EMPTY_HASH      0xcbf29ce484222645ull
#define OW_TRAINER_SIGHT_HASH 0x233d326bbb672632ull
#define EV_FLAG_AUTO_TELEPORT 1u

#define OW_UDP_MAGIC          0x4F574C47u  // 'G','L','W','O'
#define OW_SEND_INTERVAL_NS   50000000ull    // 50 ms = 20 Hz
#define OW_REMOTE_IDLE_NS     300000000ull   // 0.3 s without UDP -> switch remote avatar to idle pose (e.g. in menu/dialogue)
#define OW_P2_ALIVE_WINDOW_NS 500000000ull   // P2 seen in MOVE_FN within last 0.5 s
#define OW_SPAWN_COOLDOWN_NS  500000000ull   // 0.5 s cooldown between silent instant spawn/despawn pulses
#define OW_LOG_INTERVAL_NS    2000000000ull  // 2 s debug log interval (when enabled)

#define OW_SNAP_DIST_CM       400.0f   // snap instead of lerp if further than 4 meters
#define OW_POS_LERP_ALPHA     0.25f    // smooth position interpolation factor per frame
#define OW_ROT_LERP_ALPHA     0.30f    // smooth rotation interpolation factor per frame

#define OW_EVENT_NEAR_DIST_CM 2500.0f  // within 25m on same map: trigger auto-event directly without warp fade
#define OW_WARP_ARRIVE_CM     800.0f   // post-warp arrival distance check (8m allows minor spawn clamping)
#define OW_MANUAL_WARP_MIN_CM 200.0f   // F7 skips fade if already within 2m on same map
#define OW_P1_FREE_WINDOW_NS   50000000ull   // 50 ms since grounded P1 MOVE_FN -> free controllable overworld
#define OW_P1_AIRBORNE_COOL_NS 400000000ull  // 0.4 s settle window after ledge jump / special move state
#define OW_EVENT_QUEUE_TTL_NS 60000000000ull // 60 s queue window if busy in wild battle/capture
#define OW_MANUAL_WARP_TTL_NS 10000000000ull // 10 s queue window for F7 manual warp
#define OW_WARP_MIN_WAIT_NS   400000000ull   // 0.4 s minimum wait for MapChange fade to begin
#define OW_WARP_TIMEOUT_NS    12000000000ull // 12 s safety timeout for MapChange completion
#define OW_WARP_SETTLE_FRAMES 12

typedef struct NetOverworldPkt {
    uint32_t magic;
    uint32_t seq;
    uint64_t map_id;
    uint64_t area_id;
    float x, y, z;
    float qx, qy, qz, qw;
    uint32_t move_state;  // 1=idle, 3=walk, 2=run
    char area_name[64];   // null-terminated scene/area name for Case B MapChange
} NetOverworldPkt;

_Static_assert(sizeof(NetOverworldPkt) == 120, "NetOverworldPkt must be 120 bytes");

typedef struct NetEventStartPkt {
    uint64_t map_id;
    uint64_t area_id;
    uint64_t args[6];     // EventSystem::StartScript(x0..x5): script hash + 5 integer/hash params
    float pos[3];         // triggering player's world position (x, y, z)
    float quat[4];        // triggering player's rotation quaternion (qx, qy, qz, qw)
    uint32_t ev_flags;    // EV_FLAG_AUTO_TELEPORT when auto-triggered story/rival/trainer-sight event
    char area_name[64];   // null-terminated scene/area name for Case B MapChange
} NetEventStartPkt;

_Static_assert(sizeof(NetEventStartPkt) == 160, "NetEventStartPkt must be 160 bytes");

typedef struct NetFollowPokePkt {
    uint8_t has_follow;
    uint8_t pad[3];
    uint8_t pb7[PB7_FULL_SIZE];
} NetFollowPokePkt;

_Static_assert(sizeof(NetFollowPokePkt) == 264, "NetFollowPokePkt must be 264 bytes");

typedef enum EvSyncStage {
    EV_STAGE_IDLE = 0,
    EV_STAGE_PENDING,  // event received; waiting for free overworld to run or initiate MapChange
    EV_STAGE_WARPING,  // MapChange in flight; waiting to arrive in target scene & regain free overworld
    EV_STAGE_SETTLE,   // arrived; settling a few frames before invoking StartScript (unless game triggers it naturally)
} EvSyncStage;

#define OW_EVENT_DEDUP_NS     1500000000ull  // 1.5 s dedup window for synced cutscenes/dialogues

static pthread_mutex_t g_ow_lock = PTHREAD_MUTEX_INITIALIZER;
static NetOverworldState g_local_state;
static NetOverworldState g_remote_state;
static uint32_t g_tx_seq;
static uint32_t g_rx_seq;
static uint64_t g_last_send_ns;
static uint64_t g_remote_rx_ns;
static uint64_t g_p1_free_frame_ns;
static uint64_t g_p1_airborne_ns;
static uint64_t g_p2_last_seen_ns;
static uint64_t g_last_spawn_pulse_ns;
static uint64_t g_last_despawn_pulse_ns;
static uint8_t g_pulse_clear_mask;  // bits we set on x19+0x18 to clear on the next FIELD_UPDATE
static uint64_t g_last_log_ns;
static bool g_log_enabled;
static uint64_t g_field_sys_ptr;

// Synced overworld events (conversations / cutscenes / auto-warp) & dialogue advancing
static EvSyncStage g_remote_event_stage;
static bool g_launching_remote_event;
static NetEventStartPkt g_remote_event;
static uint64_t g_remote_event_rx_ns;
static uint64_t g_warp_start_ns;
static int g_warp_settle_frames;
static bool g_manual_warp_req;
static uint64_t g_manual_warp_req_ns;
static uint64_t g_last_event_args[3];
static uint64_t g_last_event_ns;
static bool g_in_synced_event;
static uint64_t g_synced_event_start_ns;
static uint64_t g_last_dialog_adv_ns;
static uint64_t g_prev_input_buttons;

void input_net_inject_a(void);  // runtime/hle/input.c
static void ref_release_guest(Cpu *c, uint64_t obj);

// Smoothed P2 transform owned by net_overworld so MOVE_FN's internal slerp cannot spin P2
static bool g_p2_smooth_init;
static float g_p2_pos[3];
static float g_p2_quat[4];
static __thread uint64_t t_p2_entity;
static __thread bool t_p2_has_target;
static __thread NetOverworldState t_p2_target;

// Synced following Pokemon state (so P2 follows with the remote peer's actual out-of-ball Pokemon)
#define OW_FOLLOW_CHECK_NS  200000000ull  // 200 ms poll interval for local follower species/form/shiny changes
static bool g_follow_was_connected;
static bool g_local_follow_sent;
static bool g_local_follow_has;
static uint32_t g_local_follow_species;
static uint32_t g_local_follow_form;
static uint32_t g_local_follow_gender;
static uint32_t g_local_follow_shiny;
static uint64_t g_last_local_follow_ptr;
static uint64_t g_local_follow_check_ns;

static bool g_remote_follow_known;
static bool g_remote_follow_has;
static bool g_remote_follow_dirty;
static uint32_t g_remote_follow_gen;
static uint8_t g_remote_follow_pb7[PB7_FULL_SIZE];
static uint64_t g_remote_follow_param;  // persistent guest PokemonParam * allocated on party heap

// Synced player DressUp / avatar appearance (boy/girl + outfit/hair/skin)
static bool g_dressup_was_connected;
static bool g_local_dressup_sent;
static uint8_t g_local_dressup[DRESSUP_SIZE];
static uint64_t g_local_dressup_check_ns;
static bool g_remote_dressup_known;
static bool g_remote_dressup_dirty;
static uint8_t g_remote_dressup[DRESSUP_SIZE];

RT_ON_RESET(net_overworld_reset) {
    pthread_mutex_lock(&g_ow_lock);
    memset(&g_local_state, 0, sizeof(g_local_state));
    memset(&g_remote_state, 0, sizeof(g_remote_state));
    g_tx_seq = 0;
    g_rx_seq = 0;
    g_last_send_ns = 0;
    g_remote_rx_ns = 0;
    g_p1_free_frame_ns = 0;
    g_p1_airborne_ns = 0;
    g_p2_last_seen_ns = 0;
    g_last_spawn_pulse_ns = 0;
    g_last_despawn_pulse_ns = 0;
    g_pulse_clear_mask = 0;
    g_last_log_ns = 0;
    g_p2_smooth_init = false;
    g_field_sys_ptr = 0;
    g_remote_event_stage = EV_STAGE_IDLE;
    g_launching_remote_event = false;
    memset(&g_remote_event, 0, sizeof(g_remote_event));
    g_remote_event_rx_ns = 0;
    g_warp_start_ns = 0;
    g_warp_settle_frames = 0;
    g_manual_warp_req = false;
    g_manual_warp_req_ns = 0;
    memset(g_last_event_args, 0, sizeof(g_last_event_args));
    g_last_event_ns = 0;
    g_in_synced_event = false;
    g_synced_event_start_ns = 0;
    g_last_dialog_adv_ns = 0;
    g_prev_input_buttons = 0;
    g_follow_was_connected = false;
    g_local_follow_sent = false;
    g_local_follow_has = false;
    g_local_follow_species = 0;
    g_local_follow_form = 0;
    g_local_follow_gender = 0;
    g_local_follow_shiny = 0;
    g_last_local_follow_ptr = 0;
    g_local_follow_check_ns = 0;
    g_remote_follow_known = false;
    g_remote_follow_has = false;
    g_remote_follow_dirty = false;
    g_remote_follow_gen = 0;
    memset(g_remote_follow_pb7, 0, sizeof(g_remote_follow_pb7));
    g_remote_follow_param = 0;
    g_dressup_was_connected = false;
    g_local_dressup_sent = false;
    memset(g_local_dressup, 0, sizeof(g_local_dressup));
    g_local_dressup_check_ns = 0;
    g_remote_dressup_known = false;
    g_remote_dressup_dirty = false;
    memset(g_remote_dressup, 0, sizeof(g_remote_dressup));
    pthread_mutex_unlock(&g_ow_lock);
}

static bool valid_guest_ptr(uint64_t p) {
    return p >= GUEST_LO && p < GUEST_HI && (p & 3ull) == 0;
}

static void copy_area_name(char dst[64], const char *src) {
    size_t i = 0;
    if (src) {
        for (; i < 63 && src[i] != '\0'; i++) dst[i] = src[i];
    }
    dst[i] = '\0';
    if (i < 63) memset(dst + i + 1, 0, 63 - i);
}

static float dist3_cm(float ax, float ay, float az, float bx, float by, float bz) {
    float dx = ax - bx;
    float dy = ay - by;
    float dz = az - bz;
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

// Classify whether EventSystem::StartScript was triggered automatically (story/rival/cutscene/trainer sight)
// vs manually via A-button interaction (signs, Nurse Joy, town NPCs, item balls).
// Relative offsets from OW_FIELD_UPDATE and OW_AMX_EVENT_START are verified build-independent (docs/NET_OFFSETS.md).
static bool is_auto_teleport_event(const Cpu *c) {
    if (c->x[0] == OW_TRAINER_SIGHT_HASH) return true;
    uint64_t lr = c->x[30];
    uint64_t fu = rt_addr(OW_FIELD_UPDATE);
    uint64_t ev = rt_addr(OW_AMX_EVENT_START);
    if (fu) {
        if (lr == fu + 0x1160ull) return true;  // f_70002f9680: positional trigger box / POS story event
        if (lr == fu + 0x2048ull) return true;  // f_70002fa830: trainer line-of-sight
        if (lr == fu + 0x5334ull) return true;  // f_70002fd9d0: auto zone/object trigger
    }
    if (ev) {
        if (lr == ev - 0x1300ull || lr == ev - 0x1260ull) return true;  // f_7000179470 / f_7000179510: queued zone story script
    }
    return false;
}

// Invoke native Field::RequestMapChange (f_7000290170 Pikachu / 0x70002901a0 Eevee / 0x7000290070 Eevee 1.0.2).
// Handles BOTH Case A (same outdoor area_id, different zone or far) and Case B (different interior/exterior scene).
static bool invoke_map_change(Cpu *c, uint64_t area_id, uint64_t map_id, const char *area_name,
                              const float pos[3], const float quat[4]) {
    if (!area_id || !map_id || !area_name || area_name[0] == '\0') return false;
    if (!rt_addr(OW_MAP_CHANGE)) return false;

    uint64_t got = *(const uint64_t *)(uintptr_t)GOT_HEAP_MGR;
    if (!valid_guest_ptr(got)) return false;
    uint64_t mgr = *(const uint64_t *)(uintptr_t)got;
    if (!valid_guest_ptr(mgr)) return false;
    uint64_t field_heap = *(const uint64_t *)(uintptr_t)(mgr + 0x68ull);
    if (!valid_guest_ptr(field_heap)) return false;

    uint64_t save_x[32];
    u128 save_v[32];
    memcpy(save_x, c->x, sizeof(save_x));
    memcpy(save_v, c->v, sizeof(save_v));
    uint64_t save_sp = c->sp;

    c->sp = (save_sp - 0x100ull) & ~15ull;
    uint64_t out_addr = c->sp + 0x10ull;
    uint64_t warp_addr = c->sp + 0x40ull;  // 0x80-byte WarpData (16-byte aligned)
    *(uint64_t *)(uintptr_t)out_addr = 0;
    *(uint64_t *)(uintptr_t)(out_addr + 8ull) = 0;
    memset((void *)(uintptr_t)warp_addr, 0, 0x80);

    *(uint64_t *)(uintptr_t)(warp_addr + 0x00ull) = area_id;
    *(uint64_t *)(uintptr_t)(warp_addr + 0x08ull) = map_id;
    float *wpos = (float *)(uintptr_t)(warp_addr + 0x20ull);
    wpos[0] = pos[0];
    wpos[1] = pos[1];
    wpos[2] = pos[2];
    wpos[3] = 0.0f;

    float qx = quat[0], qy = quat[1], qz = quat[2], qw = quat[3];
    float qlen = sqrtf(qx * qx + qy * qy + qz * qz + qw * qw);
    float *wquat = (float *)(uintptr_t)(warp_addr + 0x30ull);
    if (qlen > 1e-4f) {
        wquat[0] = qx / qlen;
        wquat[1] = qy / qlen;
        wquat[2] = qz / qlen;
        wquat[3] = qw / qlen;
    } else {
        wquat[0] = 0.0f;
        wquat[1] = 0.0f;
        wquat[2] = 0.0f;
        wquat[3] = 1.0f;
    }
    copy_area_name((char *)(uintptr_t)(warp_addr + 0x40ull), area_name);

    c->x[0] = field_heap;
    c->x[1] = warp_addr;
    c->x[2] = 2ull;               // clean fade/warp transition (matches ZenmetsuEvent)
    c->x[3] = FNV1A_EMPTY_HASH;   // no internal post-warp script
    c->x[4] = 0xffffffffull;      // default BGM/transition
    c->x[5] = 0ull;               // is_door = false
    c->x[8] = out_addr;
    rt_call_original(c, OW_MAP_CHANGE);

    uint64_t handle = *(const uint64_t *)(uintptr_t)out_addr;
    if (valid_guest_ptr(handle)) {
        ref_release_guest(c, handle);
    }

    memcpy(c->x, save_x, sizeof(save_x));
    memcpy(c->v, save_v, sizeof(save_v));
    c->sp = save_sp;
    return true;
}

static void invoke_amx_event_start(Cpu *c, const NetEventStartPkt *ev_pkt) {
    uint64_t save_x[32];
    u128 save_v[32];
    memcpy(save_x, c->x, sizeof(save_x));
    memcpy(save_v, c->v, sizeof(save_v));
    uint64_t save_sp = c->sp;

    c->sp = (save_sp - 0x40ull) & ~15ull;
    uint64_t out_addr = c->sp + 0x10ull;
    *(uint64_t *)(uintptr_t)out_addr = 0;
    *(uint64_t *)(uintptr_t)(out_addr + 8ull) = 0;

    for (int i = 0; i < 6; i++) c->x[i] = ev_pkt->args[i];
    c->x[8] = out_addr;
    rt_call_original(c, OW_AMX_EVENT_START);

    // Release returned refcounted event handle if non-null (matches main_068.c:9939-9944)
    uint64_t handle = *(const uint64_t *)(uintptr_t)out_addr;
    if (valid_guest_ptr(handle)) {
        ref_release_guest(c, handle);
    }

    memcpy(c->x, save_x, sizeof(save_x));
    memcpy(c->v, save_v, sizeof(save_v));
    c->sp = save_sp;
}

static float quat_to_yaw(float qx, float qy, float qz, float qw) {
    float siny = 2.0f * (qw * qy + qx * qz);
    float cosy = 1.0f - 2.0f * (qy * qy + qz * qz);
    return atan2f(siny, cosy);
}

// UDP receive callback (called from net_core background thread).
static void on_udp_overworld(const uint8_t *data, uint32_t len) {
    if (len >= 4) {
        uint32_t magic;
        memcpy(&magic, data, 4);
        if (magic == WILD_UDP_MAGIC) {
            net_wild_on_udp(data, len);
            return;
        }
    }
    if (len != sizeof(NetOverworldPkt)) return;

    NetOverworldPkt pkt;
    memcpy(&pkt, data, sizeof(pkt));
    if (pkt.magic != OW_UDP_MAGIC) return;

    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&g_ow_lock);
    // Accept monotonic packets (or restart if remote sequence reset after reconnect/reboot)
    bool newer = (g_rx_seq == 0) || (pkt.seq > g_rx_seq) || (g_rx_seq - pkt.seq > 100u);
    if (newer) {
        g_rx_seq = pkt.seq;
        g_remote_state.map_id = pkt.map_id;
        g_remote_state.area_id = pkt.area_id;
        g_remote_state.x = pkt.x;
        g_remote_state.y = pkt.y;
        g_remote_state.z = pkt.z;
        g_remote_state.qx = pkt.qx;
        g_remote_state.qy = pkt.qy;
        g_remote_state.qz = pkt.qz;
        g_remote_state.qw = pkt.qw;
        g_remote_state.yaw_rad = quat_to_yaw(pkt.qx, pkt.qy, pkt.qz, pkt.qw);
        g_remote_state.move_state = pkt.move_state;
        pkt.area_name[63] = '\0';
        copy_area_name(g_remote_state.area_name, pkt.area_name);
        g_remote_state.valid = true;
        g_remote_rx_ns = now;
    }
    pthread_mutex_unlock(&g_ow_lock);
}

static bool is_same_world_locked(uint64_t now) {
    (void)now;
    if (!net_is_connected()) return false;
    if (!g_local_state.valid || !g_remote_state.valid) return false;
    // Do NOT despawn on UDP silence while TCP is connected: when the remote player opens a menu,
    // talks to an NPC, or enters a cutscene, MOVE_FN pauses on their PC but they are still in this world.
    // Match the loaded world/scene container (area_id) so seamless outdoor towns/routes (e.g. Pallet Town <-> Route 1)
    // keep the remote player visible across route boundaries, while separate interiors/houses/caves despawn P2.
    if (g_local_state.area_id != 0 && g_remote_state.area_id != 0) {
        return g_local_state.area_id == g_remote_state.area_id;
    }
    if (g_local_state.map_id == 0 || g_remote_state.map_id == 0) return false;
    return g_local_state.map_id == g_remote_state.map_id;
}

static bool is_same_zone_locked(uint64_t now) {
    if (!is_same_world_locked(now)) return false;
    if (g_local_state.map_id == 0 || g_remote_state.map_id == 0) return false;
    return g_local_state.map_id == g_remote_state.map_id;
}

// Observer for FIELD_UPDATE: reads current map_id and manages native P2 spawn/despawn.
static uint64_t get_field_sub_mgr(void) {
    uint64_t g0 = *(const uint64_t *)(uintptr_t)GOT_SAVEDATA_MGR;
    if (!valid_guest_ptr(g0)) return 0;
    uint64_t g1 = *(const uint64_t *)(uintptr_t)g0;
    if (!valid_guest_ptr(g1)) return 0;
    uint64_t fsm = *(const uint64_t *)(uintptr_t)(g1 + 0x98ull);
    if (!valid_guest_ptr(fsm)) return 0;
    return fsm;
}

static bool read_local_dressup(uint8_t out[DRESSUP_SIZE]) {
    uint64_t fsm = get_field_sub_mgr();
    if (!fsm) return false;
    uint64_t sub = *(const uint64_t *)(uintptr_t)(fsm + 0x58ull);
    if (!valid_guest_ptr(sub)) return false;
    uint64_t save_obj = *(const uint64_t *)(uintptr_t)(sub + 0x78ull);
    if (!valid_guest_ptr(save_obj)) return false;
    uint64_t du = save_obj + OFF_SAVEOBJ_DRESSUP;
    if (!valid_guest_ptr(du)) return false;
    memcpy(out, (const void *)(uintptr_t)du, DRESSUP_SIZE);
    if (out[0] > 1u) return false;
    // Ensure at least one outfit/hair hash is populated
    uint64_t h0 = 0;
    memcpy(&h0, out + 8, sizeof(h0));
    return h0 != 0;
}

static void apply_remote_dressup_to_p2(const uint8_t data[DRESSUP_SIZE]) {
    uint64_t fsm = get_field_sub_mgr();
    if (!fsm) return;
    uint64_t dst = fsm + OFF_FIELDSUBMGR_P2_DRESSUP;
    if (!valid_guest_ptr(dst)) return;
    memcpy((void *)(uintptr_t)dst, data, DRESSUP_SIZE);
}

static void on_pkt_dressup(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len != DRESSUP_SIZE || !payload) return;
    pthread_mutex_lock(&g_ow_lock);
    bool changed = !g_remote_dressup_known || (memcmp(g_remote_dressup, payload, DRESSUP_SIZE) != 0);
    if (changed) {
        memcpy(g_remote_dressup, payload, DRESSUP_SIZE);
        g_remote_dressup_known = true;
        g_remote_dressup_dirty = true;
        LOG("[net/ow] received remote player DressUp (gender=%u)\n", (unsigned)payload[0]);
    }
    pthread_mutex_unlock(&g_ow_lock);
}

static void on_field_update(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t holder = c->x[1];
    if (!valid_guest_ptr(holder)) return;

    uint64_t field_sys = *(const uint64_t *)(uintptr_t)holder;
    if (!valid_guest_ptr(field_sys)) return;

    uint64_t field_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FIELDSYS_MGR);
    if (!valid_guest_ptr(field_mgr)) return;

    uint64_t zone_mgr = *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FIELDMGR_ZONE);
    if (!valid_guest_ptr(zone_mgr)) { net_battle_on_field_update(c, field_sys); net_trade_on_field_update(c, field_sys); return; }

    uint32_t zone_count = *(const uint32_t *)(uintptr_t)(zone_mgr + OFF_ZONEMGR_COUNT);
    if (zone_count == 0) { net_battle_on_field_update(c, field_sys); net_trade_on_field_update(c, field_sys); return; }

    uint64_t zone_obj0 = *(const uint64_t *)(uintptr_t)(zone_mgr + OFF_ZONEMGR_OBJ0);
    if (!valid_guest_ptr(zone_obj0)) { net_battle_on_field_update(c, field_sys); net_trade_on_field_update(c, field_sys); return; }

    uint64_t map_id = *(const uint64_t *)(uintptr_t)(zone_obj0 + OFF_ZONEOBJ_ID);
    uint64_t scene_obj = *(const uint64_t *)(uintptr_t)(zone_mgr + OFF_ZONEMGR_SCENE);
    uint64_t area_id = 0;
    const char *area_name = "";
    if (valid_guest_ptr(scene_obj)) {
        area_id = *(const uint64_t *)(uintptr_t)(scene_obj + OFF_SCENEOBJ_HASH);
        uint64_t name_ptr = *(const uint64_t *)(uintptr_t)(scene_obj + OFF_SCENEOBJ_NAME);
        if (name_ptr >= GUEST_LO && name_ptr < GUEST_HI) {
            area_name = (const char *)(uintptr_t)name_ptr;
        }
    }
    uint64_t now = plat_now_ns();

    uint8_t *flags_ptr = (uint8_t *)(uintptr_t)(holder + OFF_FIELDHOLDER_FLAGS);
    bool do_spawn = false;
    bool do_despawn = false;
    bool dressup_send = false;
    uint8_t dressup_tx[DRESSUP_SIZE];

    pthread_mutex_lock(&g_ow_lock);
    g_field_sys_ptr = field_sys;
    g_local_state.map_id = map_id;
    g_local_state.area_id = area_id;
    copy_area_name(g_local_state.area_name, area_name);

    // Clear any single-frame spawn/despawn bit we pulsed on the previous FIELD_UPDATE
    if (g_pulse_clear_mask != 0) {
        *flags_ptr &= (uint8_t)(~g_pulse_clear_mask);
        g_pulse_clear_mask = 0;
    }

    if (net_is_enabled()) {
        bool connected = net_is_connected();
        if (connected && !g_follow_was_connected) {
            // Force resend of our current following Pokemon on fresh connection / reconnect
            g_local_follow_sent = false;
        } else if (!connected && g_follow_was_connected) {
            g_local_follow_sent = false;
            g_remote_follow_known = false;
            g_remote_follow_has = false;
            g_remote_follow_dirty = false;
        }
        g_follow_was_connected = connected;

        // DressUp / character appearance sync (boy/girl + outfit)
        bool dressup_apply = false;
        uint8_t dressup_rx[DRESSUP_SIZE];
        bool dressup_respawn = false;

        if (connected && !g_dressup_was_connected) {
            g_local_dressup_sent = false;
        } else if (!connected && g_dressup_was_connected) {
            g_local_dressup_sent = false;
            g_remote_dressup_known = false;
            g_remote_dressup_dirty = false;
        }
        g_dressup_was_connected = connected;

        if (connected && (now - g_local_dressup_check_ns >= OW_FOLLOW_CHECK_NS)) {
            g_local_dressup_check_ns = now;
            uint8_t cur_du[DRESSUP_SIZE];
            if (read_local_dressup(cur_du)) {
                if (!g_local_dressup_sent || memcmp(g_local_dressup, cur_du, DRESSUP_SIZE) != 0) {
                    memcpy(g_local_dressup, cur_du, DRESSUP_SIZE);
                    g_local_dressup_sent = true;
                    memcpy(dressup_tx, cur_du, DRESSUP_SIZE);
                    dressup_send = true;
                }
            }
        }

        if (connected && g_remote_dressup_known) {
            memcpy(dressup_rx, g_remote_dressup, DRESSUP_SIZE);
            dressup_apply = true;
            if (g_remote_dressup_dirty) {
                g_remote_dressup_dirty = false;
                dressup_respawn = true;
            }
        }

        bool same_world = is_same_world_locked(now);
        bool p2_alive = (g_p2_last_seen_ns != 0) && (now - g_p2_last_seen_ns <= OW_P2_ALIVE_WINDOW_NS);

        if (dressup_apply) {
            apply_remote_dressup_to_p2(dressup_rx);
        }

        if (same_world) {
            // Prevent f_70002f79f0 from auto-despawning P2 when no physical Joy-Con 2 is connected
            *flags_ptr &= (uint8_t)(~0x20u);
        }

        if (same_world && p2_alive && dressup_respawn && (now - g_last_despawn_pulse_ns >= OW_SPAWN_COOLDOWN_NS)) {
            // Refresh P2 model so remote player's gender/outfit takes effect immediately
            *flags_ptr |= 0x20u;
            g_pulse_clear_mask = 0x20u;
            g_last_despawn_pulse_ns = now;
            do_despawn = true;
        } else if (same_world && !p2_alive && (now - g_last_spawn_pulse_ns >= OW_SPAWN_COOLDOWN_NS)) {
            *flags_ptr |= 0x10u;  // bit 4: native 2P drop-in (f_70002fd4a0)
            g_pulse_clear_mask = 0x10u;
            g_last_spawn_pulse_ns = now;
            do_spawn = true;
        } else if (!same_world && p2_alive && (now - g_last_despawn_pulse_ns >= OW_SPAWN_COOLDOWN_NS)) {
            *flags_ptr |= 0x20u;  // bit 5: native 2P drop-out (f_70002fd6a0)
            g_pulse_clear_mask = 0x20u;
            g_last_despawn_pulse_ns = now;
            do_despawn = true;
        }
    }
    pthread_mutex_unlock(&g_ow_lock);

    if (dressup_send) {
        net_send_reliable(PKT_DRESSUP, dressup_tx, DRESSUP_SIZE);
    }

    if (do_spawn) {
        LOG("[net/ow] same world '%.32s' (area=0x%016llx map=0x%016llx) -> spawning remote P2 avatar\n",
            area_name, (unsigned long long)area_id, (unsigned long long)map_id);
    } else if (do_despawn) {
        LOG("[net/ow] different world '%.32s' (area=0x%016llx) or disconnected -> despawning remote P2 avatar\n",
            area_name, (unsigned long long)area_id);
    }

    // Synced overworld event state machine (Case A & Case B auto-teleport + safe wild-battle queueing)
    // and F7 manual warp to peer.
    NetEventStartPkt ev_pkt;
    NetOverworldState warp_peer;
    bool run_ev = false;
    bool do_event_warp = false;
    bool do_manual_warp = false;
    bool manual_already_near = false;
    bool battle_busy = net_battle_is_active() || net_battle_has_pending();

    pthread_mutex_lock(&g_ow_lock);
    bool p1_free = (!g_in_synced_event) &&
                   (g_p1_free_frame_ns != 0) &&
                   (now - g_p1_free_frame_ns < OW_P1_FREE_WINDOW_NS) &&
                   (g_p1_airborne_ns == 0 || (now - g_p1_airborne_ns) >= OW_P1_AIRBORNE_COOL_NS);

    if (net_battle_has_pending() && g_remote_event_stage != EV_STAGE_IDLE) {
        // Cancel stale pre-battle event if a synced trainer battle arrived first
        g_remote_event_stage = EV_STAGE_IDLE;
    }

    if (!battle_busy) {
        if (g_remote_event_stage == EV_STAGE_PENDING) {
            if (now - g_remote_event_rx_ns > OW_EVENT_QUEUE_TTL_NS) {
                g_remote_event_stage = EV_STAGE_IDLE;
            } else if (p1_free && map_id != 0) {
                bool auto_tp = (g_remote_event.ev_flags & EV_FLAG_AUTO_TELEPORT) != 0;
                bool same_loc = (g_remote_event.map_id == map_id) &&
                                (g_remote_event.area_id == 0 || area_id == 0 || g_remote_event.area_id == area_id);
                float dist = g_local_state.valid
                    ? dist3_cm(g_local_state.x, g_local_state.y, g_local_state.z,
                               g_remote_event.pos[0], g_remote_event.pos[1], g_remote_event.pos[2])
                    : 0.0f;
                if (same_loc && (!auto_tp || dist <= OW_EVENT_NEAR_DIST_CM)) {
                    ev_pkt = g_remote_event;
                    g_remote_event_stage = EV_STAGE_IDLE;
                    g_launching_remote_event = true;
                    g_last_event_args[0] = ev_pkt.args[0];
                    g_last_event_args[1] = ev_pkt.args[1];
                    g_last_event_args[2] = ev_pkt.args[2];
                    g_last_event_ns = now;
                    g_in_synced_event = true;
                    g_synced_event_start_ns = now;
                    run_ev = true;
                } else if (auto_tp && g_remote_event.area_id != 0 && g_remote_event.map_id != 0 &&
                           g_remote_event.area_name[0] != '\0') {
                    ev_pkt = g_remote_event;
                    g_remote_event_stage = EV_STAGE_WARPING;
                    g_warp_start_ns = now;
                    do_event_warp = true;
                } else {
                    g_remote_event_stage = EV_STAGE_IDLE;
                }
            }
        } else if (g_remote_event_stage == EV_STAGE_WARPING) {
            if (now - g_warp_start_ns > OW_WARP_TIMEOUT_NS) {
                g_remote_event_stage = EV_STAGE_IDLE;
            } else if (p1_free && (now - g_warp_start_ns >= OW_WARP_MIN_WAIT_NS) &&
                       g_remote_event.area_id == area_id && g_remote_event.map_id == map_id) {
                float dist = g_local_state.valid
                    ? dist3_cm(g_local_state.x, g_local_state.y, g_local_state.z,
                               g_remote_event.pos[0], g_remote_event.pos[1], g_remote_event.pos[2])
                    : 0.0f;
                if (dist <= OW_WARP_ARRIVE_CM) {
                    g_remote_event_stage = EV_STAGE_SETTLE;
                    g_warp_settle_frames = OW_WARP_SETTLE_FRAMES;
                }
            }
        } else if (g_remote_event_stage == EV_STAGE_SETTLE) {
            if (now - g_warp_start_ns > OW_WARP_TIMEOUT_NS) {
                g_remote_event_stage = EV_STAGE_IDLE;
            } else if (p1_free) {
                if (--g_warp_settle_frames <= 0) {
                    ev_pkt = g_remote_event;
                    g_remote_event_stage = EV_STAGE_IDLE;
                    g_launching_remote_event = true;
                    g_last_event_args[0] = ev_pkt.args[0];
                    g_last_event_args[1] = ev_pkt.args[1];
                    g_last_event_args[2] = ev_pkt.args[2];
                    g_last_event_ns = now;
                    g_in_synced_event = true;
                    g_synced_event_start_ns = now;
                    run_ev = true;
                }
            }
        }

        // F7 manual warp to peer (when idle and in free overworld)
        if (g_manual_warp_req) {
            if (now - g_manual_warp_req_ns > OW_MANUAL_WARP_TTL_NS) {
                g_manual_warp_req = false;
            } else if (p1_free && g_remote_event_stage == EV_STAGE_IDLE && !run_ev && !do_event_warp) {
                g_manual_warp_req = false;
                if (net_is_connected() && g_remote_state.valid &&
                    g_remote_state.area_id != 0 && g_remote_state.map_id != 0 &&
                    g_remote_state.area_name[0] != '\0') {
                    bool same_loc = (g_remote_state.area_id == area_id && g_remote_state.map_id == map_id);
                    float dist = g_local_state.valid
                        ? dist3_cm(g_local_state.x, g_local_state.y, g_local_state.z,
                                   g_remote_state.x, g_remote_state.y, g_remote_state.z)
                        : 99999.0f;
                    if (same_loc && dist <= OW_MANUAL_WARP_MIN_CM) {
                        manual_already_near = true;
                    } else {
                        warp_peer = g_remote_state;
                        do_manual_warp = true;
                    }
                }
            }
        }
    }
    pthread_mutex_unlock(&g_ow_lock);

    if (do_event_warp) {
        LOG("[net/ev] Auto-warping to peer '%.32s' (area=0x%016llx map=0x%016llx pos=%.1f,%.1f,%.1f) for script=0x%016llx\n",
            ev_pkt.area_name, (unsigned long long)ev_pkt.area_id, (unsigned long long)ev_pkt.map_id,
            ev_pkt.pos[0], ev_pkt.pos[1], ev_pkt.pos[2], (unsigned long long)ev_pkt.args[0]);
        if (!invoke_map_change(c, ev_pkt.area_id, ev_pkt.map_id, ev_pkt.area_name, ev_pkt.pos, ev_pkt.quat)) {
            LOG("[net/ev] Auto-warp failed (MapChange unavailable or invalid heap)\n");
            pthread_mutex_lock(&g_ow_lock);
            if (g_remote_event_stage == EV_STAGE_WARPING) g_remote_event_stage = EV_STAGE_IDLE;
            pthread_mutex_unlock(&g_ow_lock);
        }
    } else if (do_manual_warp) {
        float tpos[3] = { warp_peer.x, warp_peer.y, warp_peer.z };
        float tquat[4] = { warp_peer.qx, warp_peer.qy, warp_peer.qz, warp_peer.qw };
        LOG("[net/ow] F7 manual warp to peer '%.32s' (area=0x%016llx map=0x%016llx pos=%.1f,%.1f,%.1f)\n",
            warp_peer.area_name, (unsigned long long)warp_peer.area_id, (unsigned long long)warp_peer.map_id,
            tpos[0], tpos[1], tpos[2]);
        invoke_map_change(c, warp_peer.area_id, warp_peer.map_id, warp_peer.area_name, tpos, tquat);
    } else if (manual_already_near) {
        LOG("[net/ow] F7 warp skipped: already right next to peer\n");
    }

    if (run_ev) {
        LOG("[net/ev] Launching synced event script=0x%016llx a1=0x%016llx a2=0x%016llx\n",
            (unsigned long long)ev_pkt.args[0],
            (unsigned long long)ev_pkt.args[1],
            (unsigned long long)ev_pkt.args[2]);

        invoke_amx_event_start(c, &ev_pkt);

        pthread_mutex_lock(&g_ow_lock);
        g_launching_remote_event = false;
        pthread_mutex_unlock(&g_ow_lock);
    }

    net_battle_on_field_update(c, field_sys);
    net_trade_on_field_update(c, field_sys);
    net_wild_on_field_update(c, field_sys);
}

// Observer for MOVE_FN:
// - player_idx == 0 (local P1): reads transform and sends UDP packet at 20Hz.
// - player_idx == 1 (native P2): smoothly interpolates P2's transform to remote player.
static void on_move_fn(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t holder = c->x[1];
    if (!valid_guest_ptr(holder)) return;

    uint64_t player = *(const uint64_t *)(uintptr_t)holder;
    if (!valid_guest_ptr(player)) return;

    uint32_t player_idx = *(const uint32_t *)(uintptr_t)(player + OFF_PLAYER_INDEX);
    uint64_t now = plat_now_ns();

    if (player_idx == 0) {
        const float *quat = (const float *)(uintptr_t)(player + OFF_PLAYER_QUAT);
        const float *pos = (const float *)(uintptr_t)(player + OFF_PLAYER_POS);
        uint32_t move_state = 1u;
        if (valid_guest_ptr(c->x[0])) {
            move_state = *(const uint32_t *)(uintptr_t)(c->x[0] + OFF_MOVECOMP_STATE);
        }

        float qx = quat[0];
        float qy = quat[1];
        float qz = quat[2];
        float qw = quat[3];
        float x = pos[0];
        float y = pos[1];
        float z = pos[2];
        float yaw = quat_to_yaw(qx, qy, qz, qw);

        bool do_send = false;
        bool do_log = false;
        NetOverworldPkt pkt;
        NetOverworldState snap;

        pthread_mutex_lock(&g_ow_lock);
        bool grounded_move = (move_state == 1u || move_state == 2u || move_state == 3u);
        bool vertical_jump = g_local_state.valid && (fabsf(y - g_local_state.y) >= 6.0f);
        if (grounded_move && !vertical_jump) {
            g_p1_free_frame_ns = now;
        } else {
            g_p1_airborne_ns = now;
        }
        g_local_state.x = x;
        g_local_state.y = y;
        g_local_state.z = z;
        g_local_state.qx = qx;
        g_local_state.qy = qy;
        g_local_state.qz = qz;
        g_local_state.qw = qw;
        g_local_state.yaw_rad = yaw;
        g_local_state.move_state = move_state;
        g_local_state.valid = true;

        if (net_is_connected() && (g_last_send_ns == 0 || now - g_last_send_ns >= OW_SEND_INTERVAL_NS)) {
            g_last_send_ns = now;
            pkt.magic = OW_UDP_MAGIC;
            pkt.seq = ++g_tx_seq;
            pkt.map_id = g_local_state.map_id;
            pkt.area_id = g_local_state.area_id;
            pkt.x = x;
            pkt.y = y;
            pkt.z = z;
            pkt.qx = qx;
            pkt.qy = qy;
            pkt.qz = qz;
            pkt.qw = qw;
            pkt.move_state = move_state;
            copy_area_name(pkt.area_name, g_local_state.area_name);
            do_send = true;
        }

        if (g_in_synced_event && (now - g_synced_event_start_ns) > 500000000ull) {
            g_in_synced_event = false;
        }
        if (g_log_enabled && (g_last_log_ns == 0 || now - g_last_log_ns >= OW_LOG_INTERVAL_NS)) {
            g_last_log_ns = now;
            snap = g_local_state;
            do_log = true;
        }
        pthread_mutex_unlock(&g_ow_lock);

        if (do_send) {
            net_send_udp(&pkt, sizeof(pkt));
        }
        if (do_log) {
            float yaw_deg = yaw * (180.0f / 3.14159265f);
            LOG("[net/ow] area=0x%016llx map_id=0x%016llx pos=(%.2f, %.2f, %.2f) yaw=%.1fdeg\n",
                (unsigned long long)snap.area_id, (unsigned long long)snap.map_id, snap.x, snap.y, snap.z, yaw_deg);
        }
        return;
    }

    if (player_idx == 1 && net_is_enabled()) {
        bool have_target = false;
        bool first_seen = false;
        NetOverworldState target;

        pthread_mutex_lock(&g_ow_lock);
        if (g_p2_last_seen_ns == 0 || (now - g_p2_last_seen_ns > OW_P2_ALIVE_WINDOW_NS)) {
            first_seen = true;
            g_p2_smooth_init = false;
        }
        g_p2_last_seen_ns = now;
        if (is_same_world_locked(now)) {
            target = g_remote_state;
            if (now - g_remote_rx_ns > OW_REMOTE_IDLE_NS) {
                target.move_state = 1u;  // remote player is paused in menu/dialogue: stand idle
            }
            have_target = true;
        }
        pthread_mutex_unlock(&g_ow_lock);

        if (first_seen) {
            LOG("[net/ow] remote P2 entity active (ptr=0x%llx)\n", (unsigned long long)player);
        }

        t_p2_entity = player;
        t_p2_has_target = have_target;
        if (!have_target) return;
        t_p2_target = target;

        const float *cur_pos = g_p2_smooth_init ? g_p2_pos : (const float *)(uintptr_t)(player + OFF_PLAYER_POS);
        float dx = target.x - cur_pos[0];
        float dz = target.z - cur_pos[2];
        float dist_xz = sqrtf(dx * dx + dz * dz);

        // Drive P2's native Idle/Walk/Run animation via P2's virtual stick magnitude BEFORE MOVE_FN runs.
        // Final pos/quat are written in on_move_fn_post AFTER MOVE_FN finishes so MOVE_FN's slerp never spins P2.
        uint64_t got_slot = *(const uint64_t *)(uintptr_t)GOT_INPUT_SYS;
        if (valid_guest_ptr(got_slot)) {
            uint64_t input_sys = *(const uint64_t *)(uintptr_t)got_slot;
            if (valid_guest_ptr(input_sys)) {
                float *p2_stick = (float *)(uintptr_t)(input_sys + OFF_INPUTSYS_P2_STICK);
                float mag = 0.0f;
                if (target.move_state == 2u || dist_xz > 12.0f) {
                    mag = 1.0f;   // Run animation
                } else if (target.move_state == 3u || dist_xz > 3.0f) {
                    mag = 0.45f;  // Walk animation
                }
                p2_stick[0] = 0.0f;
                p2_stick[1] = mag;
            }
        }
    } else {
        t_p2_entity = 0;
        t_p2_has_target = false;
    }
}

// Post-observer for MOVE_FN: applies exact interpolated pos & quat to P2 AFTER MOVE_FN's slerp/offset.
static void on_move_fn_post(Cpu *c, uint64_t addr) {
    (void)c;
    (void)addr;
    uint64_t player = t_p2_entity;
    bool have_target = t_p2_has_target;
    t_p2_entity = 0;
    t_p2_has_target = false;

    if (!player || !have_target || !valid_guest_ptr(player)) return;

    // Clear virtual stick after MOVE_FN consumed it for animation
    uint64_t got_slot = *(const uint64_t *)(uintptr_t)GOT_INPUT_SYS;
    if (valid_guest_ptr(got_slot)) {
        uint64_t input_sys = *(const uint64_t *)(uintptr_t)got_slot;
        if (valid_guest_ptr(input_sys)) {
            float *p2_stick = (float *)(uintptr_t)(input_sys + OFF_INPUTSYS_P2_STICK);
            p2_stick[0] = 0.0f;
            p2_stick[1] = 0.0f;
        }
    }

    NetOverworldState target = t_p2_target;
    float *quat = (float *)(uintptr_t)(player + OFF_PLAYER_QUAT);
    float *pos = (float *)(uintptr_t)(player + OFF_PLAYER_POS);

    if (!g_p2_smooth_init) {
        g_p2_pos[0] = target.x;
        g_p2_pos[1] = target.y;
        g_p2_pos[2] = target.z;
        g_p2_quat[0] = target.qx;
        g_p2_quat[1] = target.qy;
        g_p2_quat[2] = target.qz;
        g_p2_quat[3] = target.qw;
        g_p2_smooth_init = true;
    } else {
        float dx = target.x - g_p2_pos[0];
        float dy = target.y - g_p2_pos[1];
        float dz = target.z - g_p2_pos[2];
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);

        if (dist > OW_SNAP_DIST_CM) {
            g_p2_pos[0] = target.x;
            g_p2_pos[1] = target.y;
            g_p2_pos[2] = target.z;
            g_p2_quat[0] = target.qx;
            g_p2_quat[1] = target.qy;
            g_p2_quat[2] = target.qz;
            g_p2_quat[3] = target.qw;
        } else {
            g_p2_pos[0] += dx * OW_POS_LERP_ALPHA;
            g_p2_pos[1] += dy * OW_POS_LERP_ALPHA;
            g_p2_pos[2] += dz * OW_POS_LERP_ALPHA;

            // Shortest-arc normalized linear interpolation (nlerp) for rotation quaternion
            float tx = target.qx;
            float ty = target.qy;
            float tz = target.qz;
            float tw = target.qw;
            float dot = g_p2_quat[0] * tx + g_p2_quat[1] * ty + g_p2_quat[2] * tz + g_p2_quat[3] * tw;
            if (dot < 0.0f) {
                tx = -tx;
                ty = -ty;
                tz = -tz;
                tw = -tw;
            }
            float rx = g_p2_quat[0] + (tx - g_p2_quat[0]) * OW_ROT_LERP_ALPHA;
            float ry = g_p2_quat[1] + (ty - g_p2_quat[1]) * OW_ROT_LERP_ALPHA;
            float rz = g_p2_quat[2] + (tz - g_p2_quat[2]) * OW_ROT_LERP_ALPHA;
            float rw = g_p2_quat[3] + (tw - g_p2_quat[3]) * OW_ROT_LERP_ALPHA;
            float len = sqrtf(rx * rx + ry * ry + rz * rz + rw * rw);
            if (len > 1e-5f) {
                g_p2_quat[0] = rx / len;
                g_p2_quat[1] = ry / len;
                g_p2_quat[2] = rz / len;
                g_p2_quat[3] = rw / len;
            }
        }
    }

    pos[0] = g_p2_pos[0];
    pos[1] = g_p2_pos[1];
    pos[2] = g_p2_pos[2];
    quat[0] = g_p2_quat[0];
    quat[1] = g_p2_quat[1];
    quat[2] = g_p2_quat[2];
    quat[3] = g_p2_quat[3];
    *(uint8_t *)(uintptr_t)(player + OFF_PLAYER_DIRTY) = 1u;
}

// Script hashes that MUST remain strictly local (never broadcast or execute remotely):
// - 0x2cb99d3d7d01b7a9: following-Pokemon talk / '!' hidden-item gift (main_073.c:3697).
//   Syncing this crashes the remote peer in f_70002bbb50 (+0x50 NULL deref) when their own
//   following Pokemon does not have an active '!' interaction.
// - 0xe50eab89579be4ca: ground/hidden field item pickup (main_068.c:12185).
//   Each player has their own bag and item flags.
#define OW_FOLLOW_TALK_SCRIPT_HASH 0x2cb99d3d7d01b7a9ull
#define OW_FIELD_ITEM_SCRIPT_HASH  0xe50eab89579be4caull

static bool is_local_only_event_script(uint64_t script_hash) {
    return script_hash == OW_FOLLOW_TALK_SCRIPT_HASH ||
           script_hash == OW_FIELD_ITEM_SCRIPT_HASH;
}

static void on_pkt_event_start(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len != sizeof(NetEventStartPkt)) return;

    NetEventStartPkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));
    pkt.area_name[63] = '\0';

    if (is_local_only_event_script(pkt.args[0])) {
        LOG("[net/ev] Ignored local-only remote script=0x%016llx\n",
            (unsigned long long)pkt.args[0]);
        return;
    }

    uint64_t now = plat_now_ns();
    bool accepted = false;
    pthread_mutex_lock(&g_ow_lock);
    bool dup = (now - g_last_event_ns < OW_EVENT_DEDUP_NS) &&
               (pkt.args[0] == g_last_event_args[0]) &&
               (pkt.args[1] == g_last_event_args[1]) &&
               (pkt.args[2] == g_last_event_args[2]);
    bool warping_now = (g_remote_event_stage == EV_STAGE_WARPING || g_remote_event_stage == EV_STAGE_SETTLE);
    bool auto_tp = (pkt.ev_flags & EV_FLAG_AUTO_TELEPORT) != 0;
    // Do not let a manual interaction clobber an active story/event warp
    if (!dup && (!warping_now || auto_tp)) {
        g_remote_event = pkt;
        g_remote_event_stage = EV_STAGE_PENDING;
        g_remote_event_rx_ns = now;
        accepted = true;
    }
    pthread_mutex_unlock(&g_ow_lock);

    if (accepted) {
        LOG("[net/ev] RX PKT_EVENT_START area='%.32s' (0x%016llx) map=0x%016llx script=0x%016llx auto=%u\n",
            pkt.area_name,
            (unsigned long long)pkt.area_id,
            (unsigned long long)pkt.map_id,
            (unsigned long long)pkt.args[0],
            (unsigned)(pkt.ev_flags & EV_FLAG_AUTO_TELEPORT));
    }
}

static void on_amx_event_start(Cpu *c, uint64_t addr) {
    (void)addr;
    if (!net_is_enabled() || !net_is_connected()) return;

    if (is_local_only_event_script(c->x[0])) {
        LOG("[net/ev] Local-only script=0x%016llx (not synced)\n",
            (unsigned long long)c->x[0]);
        return;
    }

    uint64_t now = plat_now_ns();
    bool auto_ev = is_auto_teleport_event(c);
    NetEventStartPkt pkt;
    bool do_send = false;
    bool consumed_post_warp = false;

    pthread_mutex_lock(&g_ow_lock);
    // If we just warped for a synced auto-event and landing on the peer's coordinates naturally tripped
    // the exact same script, consume the pending settle launch and do NOT echo it back to the peer.
    if (!g_launching_remote_event &&
        (g_remote_event_stage == EV_STAGE_WARPING || g_remote_event_stage == EV_STAGE_SETTLE) &&
        c->x[0] == g_remote_event.args[0]) {
        g_remote_event_stage = EV_STAGE_IDLE;
        g_last_event_args[0] = c->x[0];
        g_last_event_args[1] = c->x[1];
        g_last_event_args[2] = c->x[2];
        g_last_event_ns = now;
        g_in_synced_event = true;
        g_synced_event_start_ns = now;
        consumed_post_warp = true;
    } else if (!g_launching_remote_event && (is_same_zone_locked(now) || auto_ev)) {
        bool dup = (now - g_last_event_ns < OW_EVENT_DEDUP_NS) &&
                   (c->x[0] == g_last_event_args[0]) &&
                   (c->x[1] == g_last_event_args[1]) &&
                   (c->x[2] == g_last_event_args[2]);
        if (!dup && g_local_state.map_id != 0) {
            memset(&pkt, 0, sizeof(pkt));
            pkt.map_id = g_local_state.map_id;
            pkt.area_id = g_local_state.area_id;
            for (int i = 0; i < 6; i++) pkt.args[i] = c->x[i];
            pkt.pos[0] = g_local_state.x;
            pkt.pos[1] = g_local_state.y;
            pkt.pos[2] = g_local_state.z;
            pkt.quat[0] = g_local_state.qx;
            pkt.quat[1] = g_local_state.qy;
            pkt.quat[2] = g_local_state.qz;
            pkt.quat[3] = g_local_state.qw;
            pkt.ev_flags = auto_ev ? EV_FLAG_AUTO_TELEPORT : 0u;
            copy_area_name(pkt.area_name, g_local_state.area_name);
            g_last_event_args[0] = pkt.args[0];
            g_last_event_args[1] = pkt.args[1];
            g_last_event_args[2] = pkt.args[2];
            g_last_event_ns = now;
            g_in_synced_event = true;
            g_synced_event_start_ns = now;
            do_send = true;
        }
    }
    pthread_mutex_unlock(&g_ow_lock);

    if (consumed_post_warp) {
        LOG("[net/ev] Post-warp natural trigger matched script=0x%016llx (skipping duplicate launch)\n",
            (unsigned long long)c->x[0]);
    } else if (do_send && net_send_reliable(PKT_EVENT_START, &pkt, sizeof(pkt)) == 0) {
        LOG("[net/ev] TX PKT_EVENT_START area='%.32s' map=0x%016llx script=0x%016llx auto=%u lr=0x%llx\n",
            pkt.area_name,
            (unsigned long long)pkt.map_id,
            (unsigned long long)pkt.args[0],
            (unsigned)(pkt.ev_flags & EV_FLAG_AUTO_TELEPORT),
            (unsigned long long)c->x[30]);
    }
}

static void on_pkt_dialog_advance(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    (void)payload;
    (void)len;
    if (!net_is_enabled() || !net_is_connected() || net_battle_is_active()) return;

    bool active = false;
    pthread_mutex_lock(&g_ow_lock);
    active = g_in_synced_event;
    pthread_mutex_unlock(&g_ow_lock);

    if (active) {
        input_net_inject_a();
    }
}

void net_overworld_on_input_poll(uint64_t buttons) {
    uint64_t prev = g_prev_input_buttons;
    g_prev_input_buttons = buttons;

    // Detect rising edge of BTN_A (bit 0) during a synced overworld conversation/cutscene
    if (!((buttons & 1ull) && !(prev & 1ull))) return;
    if (!net_is_enabled() || !net_is_connected() || net_battle_is_active()) return;

    uint64_t now = plat_now_ns();
    bool do_send = false;
    pthread_mutex_lock(&g_ow_lock);
    if (g_in_synced_event && (now - g_last_dialog_adv_ns) > 150000000ull) {
        g_last_dialog_adv_ns = now;
        do_send = true;
    }
    pthread_mutex_unlock(&g_ow_lock);

    if (do_send) {
        uint8_t dummy = 1u;
        net_send_reliable(PKT_DIALOG_ADVANCE, &dummy, 1u);
    }
}

static void ref_add_guest(Cpu *c, uint64_t obj) {
    if (!valid_guest_ptr(obj)) return;
    uint64_t ref_obj = obj + 72ull;
    uint64_t vtbl = *(const uint64_t *)(uintptr_t)ref_obj;
    if (!valid_guest_ptr(vtbl)) return;
    uint64_t fn = *(const uint64_t *)(uintptr_t)(vtbl + 0x10ull);
    if (fn >= GUEST_LO && fn < GUEST_HI) {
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
    if (fn >= GUEST_LO && fn < GUEST_HI) {
        c->x[0] = ref_obj;
        rt_call_original(c, fn);
    }
}

// Instant silent 2P Drop-Out (f_7000288d70, main_052.c:14116):
// Removes P2 (+ optional P2 partner Pokemon) from the scene in 1 frame without playing the
// beam-up animation, sky-beam VFX, or freezing the local player's movement.
static int on_p2_dropout_update(Cpu *c, uint64_t addr) {
    (void)addr;
    if (!net_is_enabled()) return 0;

    uint64_t ev = c->x[0];
    if (!valid_guest_ptr(ev)) return 0;

    uint64_t save_x[32];
    u128 save_v[32];
    memcpy(save_x, c->x, sizeof(save_x));
    memcpy(save_v, c->v, sizeof(save_v));
    uint64_t save_sp = c->sp;

    uint64_t p2 = *(const uint64_t *)(uintptr_t)(ev + 0x90ull);
    uint64_t p2_poke = *(const uint64_t *)(uintptr_t)(ev + 0x98ull);

    if (valid_guest_ptr(p2)) {
        uint64_t vtbl = *(const uint64_t *)(uintptr_t)p2;
        if (valid_guest_ptr(vtbl)) {
            uint64_t fn_rm = *(const uint64_t *)(uintptr_t)(vtbl + 0x68ull);
            if (fn_rm >= GUEST_LO && fn_rm < GUEST_HI) {
                c->x[0] = p2;
                rt_call_original(c, fn_rm);
            }
        }
    }
    if (valid_guest_ptr(p2_poke)) {
        uint64_t vtbl = *(const uint64_t *)(uintptr_t)p2_poke;
        if (valid_guest_ptr(vtbl)) {
            uint64_t fn_rm = *(const uint64_t *)(uintptr_t)(vtbl + 0x68ull);
            if (fn_rm >= GUEST_LO && fn_rm < GUEST_HI) {
                c->x[0] = p2_poke;
                rt_call_original(c, fn_rm);
            }
        }
    }

    pthread_mutex_lock(&g_ow_lock);
    g_p2_last_seen_ns = 0;
    g_p2_smooth_init = false;
    pthread_mutex_unlock(&g_ow_lock);

    memcpy(c->x, save_x, sizeof(save_x));
    memcpy(c->v, save_v, sizeof(save_v));
    c->sp = save_sp;
    c->x[0] = 1ull;  // event finished immediately
    return 1;
}

// Instant silent 2P Drop-In (f_7000318070, main_071.c:2134):
// Waits for P2's model to finish async load, adds P2 to the scene directly at the remote player's
// coordinates, and finishes immediately without playing the sky-drop animation, beam VFX, or freeze.
static int on_p2_dropin_update(Cpu *c, uint64_t addr) {
    (void)addr;
    if (!net_is_enabled()) return 0;

    uint64_t ev = c->x[0];
    if (!valid_guest_ptr(ev)) return 0;

    uint32_t state = *(const uint32_t *)(uintptr_t)(ev + 0xECull);
    if (state != 1u) {
        c->x[0] = 1ull;
        return 1;
    }

    uint64_t p2 = *(const uint64_t *)(uintptr_t)(ev + 0xD8ull);
    if (!valid_guest_ptr(p2)) return 0;

    uint64_t vtbl = *(const uint64_t *)(uintptr_t)p2;
    if (!valid_guest_ptr(vtbl)) return 0;

    uint64_t fn_loaded = *(const uint64_t *)(uintptr_t)(vtbl + 0x48ull);
    uint64_t fn_in_scene = *(const uint64_t *)(uintptr_t)(vtbl + 0x58ull);
    uint64_t fn_add = *(const uint64_t *)(uintptr_t)(vtbl + 0x50ull);
    if (fn_loaded < GUEST_LO || fn_loaded >= GUEST_HI ||
        fn_in_scene < GUEST_LO || fn_in_scene >= GUEST_HI ||
        fn_add < GUEST_LO || fn_add >= GUEST_HI) {
        return 0;
    }

    uint64_t field_sys = net_overworld_field_sys();
    if (!valid_guest_ptr(field_sys)) return 0;
    uint64_t field_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FIELDSYS_MGR);
    if (!valid_guest_ptr(field_mgr)) return 0;
    uint64_t actor_mgr = *(const uint64_t *)(uintptr_t)(field_mgr + 0x90ull);
    if (!valid_guest_ptr(actor_mgr)) return 0;

    uint64_t save_x[32];
    u128 save_v[32];
    memcpy(save_x, c->x, sizeof(save_x));
    memcpy(save_v, c->v, sizeof(save_v));
    uint64_t save_sp = c->sp;
    c->sp = (save_sp - 0x60ull) & ~15ull;

    ref_add_guest(c, field_mgr);
    ref_add_guest(c, actor_mgr);

    // 1. Check if P2 model finished async loading
    c->x[0] = p2;
    rt_call_original(c, fn_loaded);
    if ((c->x[0] & 1ull) == 0) {
        ref_release_guest(c, actor_mgr);
        ref_release_guest(c, field_mgr);
        memcpy(c->x, save_x, sizeof(save_x));
        memcpy(c->v, save_v, sizeof(save_v));
        c->sp = save_sp;
        c->x[0] = 0ull;  // still loading model (1-2 frames)
        return 1;
    }

    // 2. Add P2 to the scene if not yet added (exact mirror of main_071.c:2174-2231)
    c->x[0] = p2;
    rt_call_original(c, fn_in_scene);
    if ((c->x[0] & 1ull) == 0) {
        uint64_t sp_a = c->sp + 0x10ull;
        uint64_t sp_b = c->sp + 0x18ull;
        uint64_t sp_c = c->sp + 0x20ull;
        uint64_t obj_a = *(const uint64_t *)(uintptr_t)(actor_mgr + 0x88ull);
        uint64_t obj_b = *(const uint64_t *)(uintptr_t)(actor_mgr + 0x98ull);
        uint64_t obj_c = *(const uint64_t *)(uintptr_t)(actor_mgr + 0xA0ull);
        *(uint64_t *)(uintptr_t)sp_a = obj_a;
        *(uint64_t *)(uintptr_t)sp_b = obj_b;
        *(uint64_t *)(uintptr_t)sp_c = obj_c;
        ref_add_guest(c, obj_a);
        ref_add_guest(c, obj_b);
        ref_add_guest(c, obj_c);

        c->x[0] = p2;
        c->x[1] = *(const uint64_t *)(uintptr_t)(actor_mgr + 0x60ull);
        c->x[2] = sp_a;
        c->x[3] = sp_b;
        c->x[4] = sp_c;
        c->x[5] = *(const uint64_t *)(uintptr_t)(actor_mgr + 0x78ull);
        c->x[6] = *(const uint64_t *)(uintptr_t)(actor_mgr + 0x80ull);
        rt_call_original(c, fn_add);

        ref_release_guest(c, *(const uint64_t *)(uintptr_t)sp_c);
        ref_release_guest(c, *(const uint64_t *)(uintptr_t)sp_b);
        ref_release_guest(c, *(const uint64_t *)(uintptr_t)sp_a);
    }

    // 3. Snap P2 directly to the remote player's coordinates so it never flickers on top of P1
    pthread_mutex_lock(&g_ow_lock);
    if (g_remote_state.valid) {
        float *pos = (float *)(uintptr_t)(p2 + OFF_PLAYER_POS);
        float *quat = (float *)(uintptr_t)(p2 + OFF_PLAYER_QUAT);
        pos[0] = g_remote_state.x;
        pos[1] = g_remote_state.y;
        pos[2] = g_remote_state.z;
        quat[0] = g_remote_state.qx;
        quat[1] = g_remote_state.qy;
        quat[2] = g_remote_state.qz;
        quat[3] = g_remote_state.qw;
        *(uint8_t *)(uintptr_t)(p2 + OFF_PLAYER_DIRTY) = 1u;
        g_p2_pos[0] = g_remote_state.x;
        g_p2_pos[1] = g_remote_state.y;
        g_p2_pos[2] = g_remote_state.z;
        g_p2_quat[0] = g_remote_state.qx;
        g_p2_quat[1] = g_remote_state.qy;
        g_p2_quat[2] = g_remote_state.qz;
        g_p2_quat[3] = g_remote_state.qw;
        g_p2_smooth_init = true;
    }
    pthread_mutex_unlock(&g_ow_lock);

    *(uint32_t *)(uintptr_t)(ev + 0xECull) = 3u;

    ref_release_guest(c, actor_mgr);
    ref_release_guest(c, field_mgr);
    memcpy(c->x, save_x, sizeof(save_x));
    memcpy(c->v, save_v, sizeof(save_v));
    c->sp = save_sp;
    c->x[0] = 1ull;  // event finished immediately (no sky-drop animation or beam VFX!)
    return 1;
}

static void on_pkt_follow_poke(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len != sizeof(NetFollowPokePkt)) return;
    NetFollowPokePkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));

    pthread_mutex_lock(&g_ow_lock);
    g_remote_follow_known = true;
    g_remote_follow_has = (pkt.has_follow != 0);
    g_remote_follow_gen++;
    if (g_remote_follow_has) {
        memcpy(g_remote_follow_pb7, pkt.pb7, PB7_FULL_SIZE);
        g_remote_follow_dirty = true;
    } else {
        g_remote_follow_dirty = false;
    }
    pthread_mutex_unlock(&g_ow_lock);
    LOG("[net/ow] received remote following Pokemon: has_follow=%u\n", (unsigned)pkt.has_follow);
}

// Allocate a persistent guest PokemonParam on the permanent PokeParty heap (or FieldEventHeap fallback).
static uint64_t alloc_remote_follow_param(Cpu *c) {
    uint64_t heap = 0;
    pthread_mutex_lock(&g_ow_lock);
    uint64_t field_sys = g_field_sys_ptr;
    pthread_mutex_unlock(&g_ow_lock);

    if (valid_guest_ptr(field_sys)) {
        uint64_t field_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FIELDSYS_MGR);
        if (valid_guest_ptr(field_mgr)) {
            uint64_t party = *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FIELDMGR_PARTY);
            if (valid_guest_ptr(party)) {
                uint64_t party_heap = *(const uint64_t *)(uintptr_t)(party + 0x08ull);
                if (valid_guest_ptr(party_heap)) heap = party_heap;
            }
        }
    }
    if (!heap) {
        uint64_t got_slot = *(const uint64_t *)(uintptr_t)GOT_HEAP_MGR;
        if (valid_guest_ptr(got_slot)) {
            uint64_t mgr = *(const uint64_t *)(uintptr_t)got_slot;
            if (valid_guest_ptr(mgr)) {
                uint64_t ev_heap = *(const uint64_t *)(uintptr_t)(mgr + 0x68ull);
                if (valid_guest_ptr(ev_heap)) heap = ev_heap;
            }
        }
    }
    if (!heap) return 0;

    uint64_t save_sp = c->sp;
    c->sp = (c->sp - 0x40ull) & ~15ull;
    *(uint64_t *)(uintptr_t)(c->sp + 0x00ull) = heap;
    *(uint32_t *)(uintptr_t)(c->sp + 0x08ull) = 0u;  // species
    *(uint32_t *)(uintptr_t)(c->sp + 0x0Cull) = 1u;  // level
    *(uint32_t *)(uintptr_t)(c->sp + 0x10ull) = 0u;  // id

    c->x[0] = 0ull;
    c->x[1] = heap;
    c->x[2] = c->sp + 0x00ull;
    c->x[3] = c->sp + 0x08ull;
    c->x[4] = c->sp + 0x0Cull;
    c->x[5] = c->sp + 0x10ull;
    rt_call_original(c, PK_PARAM_CREATE);
    uint64_t param = c->x[0];
    c->sp = save_sp;
    return valid_guest_ptr(param) ? param : 0;
}

// Hook for GetFollowPokemonParam(player_idx, zone_hash) @ Pikachu 1.0.0 0x7000244ff0:
// - For player_idx == 0 (local P1): runs original, detects changes to the local out-of-ball Pokemon,
//   serializes its 260-byte PB7 and sends PKT_FOLLOW_POKE to the remote peer.
// - For player_idx == 1 (remote P2): instead of vanilla's `(follow_slot + 1) % count` from the LOCAL party,
//   returns our persistent guest PokemonParam deserialized from the peer's PKT_FOLLOW_POKE (or NULL if put away).
static int on_get_follow_param(Cpu *c, uint64_t addr) {
    (void)addr;
    if (!net_is_enabled() || !net_is_connected()) return 0;
    if (rt_addr(OW_GET_FOLLOW_PARAM) != 0x7000244ff0ull) return 0;  // Pikachu 1.0.0 verified helpers

    uint32_t player_idx = (uint32_t)c->x[0];

    if (player_idx == 0u) {
        rt_call_original(c, OW_GET_FOLLOW_PARAM);
        uint64_t param = c->x[0];
        uint64_t now = plat_now_ns();

        pthread_mutex_lock(&g_ow_lock);
        bool need_check = !g_local_follow_sent ||
                          (param != g_last_local_follow_ptr) ||
                          (now - g_local_follow_check_ns >= OW_FOLLOW_CHECK_NS);
        pthread_mutex_unlock(&g_ow_lock);

        if (need_check) {
            uint64_t save_x[32];
            u128 save_v[32];
            memcpy(save_x, c->x, sizeof(save_x));
            memcpy(save_v, c->v, sizeof(save_v));
            uint64_t save_sp = c->sp;

            bool has_follow = valid_guest_ptr(param);
            uint32_t sp = 0, fm = 0, gd = 0, sh = 0;
            if (has_follow) {
                c->x[0] = param; rt_call_original(c, PK_PARAM_SPECIES); sp = (uint32_t)c->x[0];
                c->x[0] = param; rt_call_original(c, PK_PARAM_FORM);    fm = (uint32_t)c->x[0];
                c->x[0] = param; rt_call_original(c, PK_PARAM_GENDER);  gd = (uint32_t)c->x[0];
                c->x[0] = param; rt_call_original(c, PK_PARAM_SHINY);   sh = (uint32_t)(c->x[0] & 1ull);
                if (sp == 0u) has_follow = false;
            }

            pthread_mutex_lock(&g_ow_lock);
            g_last_local_follow_ptr = param;
            g_local_follow_check_ns = now;
            bool changed = !g_local_follow_sent ||
                           (has_follow != g_local_follow_has) ||
                           (has_follow && (sp != g_local_follow_species ||
                                           fm != g_local_follow_form ||
                                           gd != g_local_follow_gender ||
                                           sh != g_local_follow_shiny));
            pthread_mutex_unlock(&g_ow_lock);

            if (changed) {
                NetFollowPokePkt pkt;
                memset(&pkt, 0, sizeof(pkt));
                bool ok = true;
                if (has_follow) {
                    uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
                    if (valid_guest_ptr(core)) {
                        c->sp = (save_sp - 0x140ull) & ~15ull;
                        uint64_t guest_buf = c->sp + 0x10ull;
                        memset((void *)(uintptr_t)guest_buf, 0, PB7_FULL_SIZE);
                        c->x[0] = core;
                        c->x[1] = guest_buf;
                        rt_call_original(c, PK_CORE_SERIALIZE);
                        memcpy(pkt.pb7, (const void *)(uintptr_t)guest_buf, PB7_FULL_SIZE);
                        pkt.has_follow = 1u;
                    } else {
                        ok = false;
                    }
                }
                if (ok && net_send_reliable(PKT_FOLLOW_POKE, &pkt, (uint32_t)sizeof(pkt)) == 0) {
                    pthread_mutex_lock(&g_ow_lock);
                    g_local_follow_sent = true;
                    g_local_follow_has = has_follow;
                    g_local_follow_species = sp;
                    g_local_follow_form = fm;
                    g_local_follow_gender = gd;
                    g_local_follow_shiny = sh;
                    pthread_mutex_unlock(&g_ow_lock);
                    LOG("[net/ow] sent local following Pokemon: has=%d sp=%u form=%u gender=%u shiny=%u\n",
                        has_follow ? 1 : 0, sp, fm, gd, sh);
                }
            }

            memcpy(c->x, save_x, sizeof(save_x));
            memcpy(c->v, save_v, sizeof(save_v));
            c->sp = save_sp;
        }

        c->x[0] = param;
        return 1;
    }

    if (player_idx == 1u) {
        uint8_t pb7_copy[PB7_FULL_SIZE];
        pthread_mutex_lock(&g_ow_lock);
        bool known = g_remote_follow_known;
        bool has = g_remote_follow_has;
        bool dirty = g_remote_follow_dirty;
        uint32_t gen = g_remote_follow_gen;
        uint64_t rparam = g_remote_follow_param;
        if (has && dirty) {
            memcpy(pb7_copy, g_remote_follow_pb7, PB7_FULL_SIZE);
        }
        pthread_mutex_unlock(&g_ow_lock);

        if (!known || !has) {
            c->x[0] = 0ull;
            return 1;
        }

        if (!valid_guest_ptr(rparam) || dirty) {
            uint64_t save_x[32];
            u128 save_v[32];
            memcpy(save_x, c->x, sizeof(save_x));
            memcpy(save_v, c->v, sizeof(save_v));
            uint64_t save_sp = c->sp;

            if (!valid_guest_ptr(rparam)) {
                rparam = alloc_remote_follow_param(c);
                if (rparam) {
                    pthread_mutex_lock(&g_ow_lock);
                    g_remote_follow_param = rparam;
                    pthread_mutex_unlock(&g_ow_lock);
                }
            }

            if (valid_guest_ptr(rparam) && dirty) {
                uint64_t core = *(const uint64_t *)(uintptr_t)(rparam + OFF_PARAM_CORE);
                if (valid_guest_ptr(core)) {
                    c->sp = (save_sp - 0x140ull) & ~15ull;
                    uint64_t guest_buf = c->sp + 0x10ull;
                    memcpy((void *)(uintptr_t)guest_buf, pb7_copy, PB7_FULL_SIZE);
                    c->x[0] = core;
                    c->x[1] = guest_buf;
                    rt_call_original(c, PK_CORE_DESERIALIZE);
                    pthread_mutex_lock(&g_ow_lock);
                    if (g_remote_follow_gen == gen) g_remote_follow_dirty = false;
                    pthread_mutex_unlock(&g_ow_lock);
                } else {
                    rparam = 0ull;
                }
            }

            memcpy(c->x, save_x, sizeof(save_x));
            memcpy(c->v, save_v, sizeof(save_v));
            c->sp = save_sp;
        }

        c->x[0] = valid_guest_ptr(rparam) ? rparam : 0ull;
        return 1;
    }

    return 0;
}

void net_overworld_configure(void) {
    static bool hooked;
    const char *env_log = getenv("LARECOMP_COOP_POS_LOG");
    if (env_log && *env_log) {
        g_log_enabled = (atoi(env_log) != 0);
    } else {
        g_log_enabled = false;  // quiet by default in Phase 3; set LARECOMP_COOP_POS_LOG=1 to log coords
    }

    if (hooked) return;
    if (!net_is_enabled() && !g_log_enabled) {
        return;  // Zero overworld/wild hook overhead in single-player (coop.ini mode=off)
    }
    if (!rt_addr(OW_FIELD_UPDATE) || !rt_addr(OW_MOVE_FN)) {
        LOG("[net/ow] unknown game build: overworld sync disabled\n");
        return;
    }

    hooked = true;
    net_set_udp_handler(on_udp_overworld);
    net_register_handler(PKT_EVENT_START, on_pkt_event_start);
    net_register_handler(PKT_DIALOG_ADVANCE, on_pkt_dialog_advance);
    net_register_handler(PKT_FOLLOW_POKE, on_pkt_follow_poke);
    net_register_handler(PKT_DRESSUP, on_pkt_dressup);
    rt_register_fnhook_observer(OW_FIELD_UPDATE, on_field_update);
    rt_register_fnhook_observer(OW_MOVE_FN, on_move_fn);
    rt_register_fnhook_post_observer(OW_MOVE_FN, on_move_fn_post);
    if (rt_addr(OW_AMX_EVENT_START)) {
        rt_register_fnhook_observer(OW_AMX_EVENT_START, on_amx_event_start);
    }
    if (rt_addr(OW_P2_DROPOUT_UPD)) {
        rt_register_fnhook(OW_P2_DROPOUT_UPD, on_p2_dropout_update);
    }
    if (rt_addr(OW_P2_DROPIN_UPD)) {
        rt_register_fnhook(OW_P2_DROPIN_UPD, on_p2_dropin_update);
    }
    if (rt_addr(OW_GET_FOLLOW_PARAM)) {
        rt_register_fnhook(OW_GET_FOLLOW_PARAM, on_get_follow_param);
    }
    net_wild_configure();
    LOG("[net/ow] Phase 3 overworld + event sync armed (20Hz UDP, FIELD_UPDATE=%llx, MOVE_FN=%llx, EVENT=%llx, MAP_CHANGE=%llx)\n",
        (unsigned long long)rt_addr(OW_FIELD_UPDATE),
        (unsigned long long)rt_addr(OW_MOVE_FN),
        (unsigned long long)rt_addr(OW_AMX_EVENT_START),
        (unsigned long long)rt_addr(OW_MAP_CHANGE));
}

void net_overworld_request_warp_to_peer(void) {
    if (!net_is_enabled() || !net_is_connected()) {
        LOG("[net/ow] F7 warp ignored: co-op not connected\n");
        return;
    }
    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&g_ow_lock);
    g_manual_warp_req = true;
    g_manual_warp_req_ns = now;
    pthread_mutex_unlock(&g_ow_lock);
    LOG("[net/ow] F7 manual warp to peer queued\n");
}

bool net_overworld_get_local(NetOverworldState *out) {
    if (!out) return false;
    pthread_mutex_lock(&g_ow_lock);
    *out = g_local_state;
    bool ok = g_local_state.valid;
    pthread_mutex_unlock(&g_ow_lock);
    return ok;
}

bool net_overworld_same_map(void) {
    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&g_ow_lock);
    bool same = is_same_world_locked(now);
    pthread_mutex_unlock(&g_ow_lock);
    return same;
}

uint64_t net_overworld_field_sys(void) {
    pthread_mutex_lock(&g_ow_lock);
    uint64_t p = g_field_sys_ptr;
    pthread_mutex_unlock(&g_ow_lock);
    return p;
}

bool net_overworld_is_p1_free(void) {
    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&g_ow_lock);
    // Require grounded MOVE_FN within the last 50ms, not airborne/mid-ledge-jump,
    // AND not inside a synced overworld event/cutscene!
    bool free_now = (!g_in_synced_event) &&
                    (g_p1_free_frame_ns != 0) &&
                    (now - g_p1_free_frame_ns < OW_P1_FREE_WINDOW_NS) &&
                    (g_p1_airborne_ns == 0 || (now - g_p1_airborne_ns) >= OW_P1_AIRBORNE_COOL_NS);
    pthread_mutex_unlock(&g_ow_lock);
    return free_now;
}
