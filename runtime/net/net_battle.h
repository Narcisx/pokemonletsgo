// Online co-op Trainer Double Battle & Online PvP Duel synchronization (Fase 4 + PvP).
// Verified offsets and function addresses documented in docs/NET_OFFSETS.md.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "../cpu.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NetPvpPokeSummary {
    uint16_t species;
    uint8_t  form;
    uint8_t  level;
    uint8_t  shiny;
    uint8_t  valid;
    uint16_t hp;
    uint16_t max_hp;
    char     name[48];
} NetPvpPokeSummary;

typedef struct NetPvpUiSnapshot {
    bool connected;
    bool is_host;
    bool in_field;
    bool in_battle;
    bool peer_in_battle;
    bool pvp_active;

    bool local_open;
    bool peer_open;
    bool local_ready;
    bool peer_ready;

    uint8_t rule;          // 0 = 1v1 Individual, 1 = 2v2 Doble
    bool    level_50;      // false = Nivel real, true = Nivel 50 plano

    int local_count;
    NetPvpPokeSummary local_party[6];
    char local_name[48];

    int peer_count;
    char peer_name[48];

    bool status_is_error;
    bool status_is_success;
    char status_msg[192];
} NetPvpUiSnapshot;

// Register battle hooks and TCP packet handlers (called before boot in main.c).
void net_battle_configure(void);

// Called from net_overworld on FIELD_UPDATE (game thread) to launch remote-triggered
// trainer battles or online PvP duels safely on the main game thread.
void net_battle_on_field_update(Cpu *c, uint64_t field_sys);

// True while a co-op battle OR PvP duel is currently active.
bool net_battle_is_active(void);

// True while a remote PKT_BATTLE_START or PKT_PVP_START is queued waiting to launch on FIELD_UPDATE.
bool net_battle_has_pending(void);

// Thread-safe PvP Duel UI queries & controls (called from runtime/ui/menu.mm).
void net_pvp_get_snapshot(NetPvpUiSnapshot *out);
void net_pvp_set_open(bool open);
void net_pvp_set_rule(uint8_t rule);
void net_pvp_set_level_50(bool level_50);
void net_pvp_set_ready(bool ready);
bool net_pvp_has_peer_invite(void);
bool net_pvp_is_open(void);
bool net_pvp_is_active(void);

#ifdef __cplusplus
}
#endif
