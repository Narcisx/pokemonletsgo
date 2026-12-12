// Online co-op Overworld state tracking (Fase 2: solo lectura y logs).
// Verified offsets documented in docs/NET_OFFSETS.md.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NetOverworldState {
    uint64_t map_id;       // 64-bit zone hash from zone_obj0 + 0x3C0 (changes per town/route)
    uint64_t area_id;      // 64-bit loaded world/scene hash from zone_mgr + 0x280 -> +0x58 (shared across seamless routes)
    float x, y, z;         // world position from PlayerEntity + 0xB0
    float qx, qy, qz, qw;  // rotation quaternion from PlayerEntity + 0xA0
    float yaw_rad;         // yaw in radians derived from quaternion
    uint32_t move_state;   // movement state from move_comp + 0x60 (1=idle, 3=walk, 2=run)
    char area_name[64];    // null-terminated loaded scene/area name from scene_obj + 0x60
    bool valid;
} NetOverworldState;

// Register read-only hooks for FIELD_UPDATE and MOVE_FN (called before boot in main.c).
void net_overworld_configure(void);

// Copy the latest observed local player state (thread-safe).
bool net_overworld_get_local(NetOverworldState *out);

// True when connected and both peers are in the same loaded world/area (area_id).
bool net_overworld_same_map(void);

// Latest observed FieldSystem pointer (0 if not in field).
uint64_t net_overworld_field_sys(void);

// True when local P1 is in free controllable overworld (MOVE_FN ran recently, not in cutscene/dialogue/battle/menu).
bool net_overworld_is_p1_free(void);

// Called from input.c on every controller poll (with raw local buttons before net injection)
// to mirror A-button dialogue advances during synced overworld events/cutscenes.
void net_overworld_on_input_poll(uint64_t buttons);

// Request a manual co-op warp (F7) to the remote peer's current map/scene and coordinates.
void net_overworld_request_warp_to_peer(void);

#ifdef __cplusplus
}
#endif
