// Online co-op Pokémon Trade subsystem (reliable TCP + game-thread PB7 swap).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Cpu Cpu;

typedef enum NetTradePhase {
    NET_TRADE_PHASE_IDLE = 0,
    NET_TRADE_PHASE_OPEN = 1,
    NET_TRADE_PHASE_EXCHANGING = 2
} NetTradePhase;

typedef struct NetTradePokeInfo {
    uint16_t species;      // National Dex species id (1..151, 808..809)
    uint8_t  form;         // 0=normal, 1=Alola (or Partner Eevee if species==133), 8=Partner Pikachu
    uint8_t  level;        // 1..100
    uint8_t  gender;       // 0=male, 1=female, 2=genderless
    uint8_t  shiny;        // 0 or 1
    uint8_t  is_starter;   // 1 if Partner Pikachu (25, form 8) or Partner Eevee (133, form 1)
    uint8_t  valid;        // 1 if slot is occupied
    uint16_t hp;
    uint16_t max_hp;
    uint16_t cp;
    uint8_t  is_nicknamed; // 0 or 1
    uint8_t  pad;
    char     nickname[48];     // UTF-8 nickname (or species name)
    char     species_name[48]; // UTF-8 localized species name from game ROM
} NetTradePokeInfo;

typedef struct NetTradeAnimInfo {
    uint32_t seq;            // monotonically increments on each completed trade
    char     sent_name[64];
    uint8_t  sent_level;
    uint8_t  sent_shiny;
    uint8_t  recv_level;
    uint8_t  recv_shiny;
    uint8_t  recv_form;
    uint8_t  evolved;        // 1 if trade evolution occurred
    uint8_t  pad[2];
    char     recv_name[64];
    char     evo_name[64];
} NetTradeAnimInfo;

typedef struct NetTradeUiSnapshot {
    bool connected;
    bool is_host;
    bool in_field;
    bool in_battle;
    bool peer_in_battle;

    NetTradePhase phase;

    int local_count;
    NetTradePokeInfo local_party[6];
    int local_selected_slot;   // -1 or 0..5
    bool local_ready;
    bool local_allow_evo;

    bool peer_open;
    bool peer_has_offer;
    bool peer_ready;
    NetTradePokeInfo peer_offer;

    bool status_is_error;
    bool status_is_success;
    char status_msg[192];

    NetTradeAnimInfo last_trade;
} NetTradeUiSnapshot;

// Register TCP packet handlers and reset hook (called once before boot).
void net_trade_configure(void);

// Called on the game thread every FIELD_UPDATE from net_overworld.c.
void net_trade_on_field_update(Cpu *c, uint64_t field_sys);

// Thread-safe UI queries & controls (called from runtime/ui/menu.mm).
void net_trade_get_snapshot(NetTradeUiSnapshot *out);
void net_trade_set_open(bool open);
void net_trade_select_slot(int slot);
void net_trade_set_ready(bool ready);
void net_trade_set_allow_evo(bool allow);
bool net_trade_has_peer_invite(void);

#ifdef __cplusplus
}
#endif
