// Online co-op Trainer Multi Battle synchronization (Fase 4 — Independent 6-Pokemon Teams).
// - Uses Let's Go's native Multi Battle mode (rule=1, multi_mode=3):
//   Host owns clientID=0 (Party[0], 1..6 Pokemon), Client owns clientID=2 (Party[2], 1..6 Pokemon).
// - Intercepts BATTLE_START (trainer battle): initiator upgrades to Multi Battle and sends
//   PKT_BATTLE_START (TrainerBattleDesc + rng_seed + Party); peer replies PKT_BATTLE_ACCEPT (+ Party)
//   and launches the same trainer battle on the next FIELD_UPDATE.
// - Synchronizes all player choices (req 2 TurnAction, req 4 FaintSwitch, req 5 MidSwitch) by
//   capturing local Human BTL_CLIENT::SendReply over TCP and injecting into remote AI proxy.
// All offsets verified and documented in docs/NET_OFFSETS.md.
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdarg.h>
#include "../hle.h"
#include "../rt.h"
#include "net_battle.h"
#include "net_core.h"
#include "net_overworld.h"

static FILE *g_btl_log_fp;
static pthread_mutex_t g_btl_log_lock = PTHREAD_MUTEX_INITIALIZER;
static void btl_logf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&g_btl_log_lock);
    if (!g_btl_log_fp && net_is_enabled()) {
        g_btl_log_fp = fopen(net_is_host() ? "coop_battle_host.log" : "coop_battle_client.log", "w");
    }
    if (g_btl_log_fp) {
        va_start(ap, fmt);
        vfprintf(g_btl_log_fp, fmt, ap);
        va_end(ap);
        fflush(g_btl_log_fp);
    }
    pthread_mutex_unlock(&g_btl_log_lock);
}
#undef LOG
#define LOG(...) btl_logf(__VA_ARGS__)

void rt_register_fnhook(uint64_t addr, int (*fn)(Cpu *c, uint64_t addr));
void rt_register_fnhook_observer(uint64_t addr, void (*obs)(Cpu *c, uint64_t addr));
void rt_register_fnhook_post_observer(uint64_t addr, void (*obs)(Cpu *c, uint64_t addr));
void rt_call_original(Cpu *c, uint64_t addr);
uint64_t rt_addr(uint64_t eevee);

// Eevee 1.0.0 addresses (automatically translated to Pikachu 1.0.0 / Eevee 1.0.2 by fnhook.c)
#define BTL_START         0x700028bb60ull  // Pikachu 1.0.0: 0x700028bb30
#define BTL_EVENT_UPDATE  0x700028be80ull  // Pikachu 1.0.0: 0x700028be50
#define BTL_BPP_SETUP     0x70009e2490ull  // Pikachu 1.0.0: 0x70009e24a0
#define BTL_CMD_DECIDE    0x7000ab1e80ull  // Pikachu 1.0.0: 0x7000ab1e90
#define BTL_IS_STARTER    0x7000a7e090ull  // Pikachu 1.0.0: 0x7000a7e0a0 (avoids null field starter model crash in f_7000a9ddc0)
#define BTL_MODEL_POKE    0x7000a99b40ull  // Pikachu 1.0.0: 0x7000a99b50 (maps starter form 8/1 -> form 0 to avoid null key in f_7000a9bf30)
#define BTL_MODEL_JOINT   0x7000a9c700ull  // Pikachu 1.0.0: 0x7000a9c710 (returns NULL when battle model resource key is 0)
#define BTL_ACT_ROOT      0x7000a5a180ull  // Pikachu 1.0.0: 0x7000a5a190 (BTL_CLIENT::actSelect_Root)
#define BTL_ACT_NEXT      0x7000a5ab70ull  // Pikachu 1.0.0: 0x7000a5ab80 (BTL_CLIENT::actSelect_NextPos)
#define INPUT_GET_PAD     0x700013f2a0ull  // Pikachu 1.0.0: 0x700013f270 (InputManager::GetPad)
#define BTL_RNG_INIT      0x70009e8a50ull  // Pikachu 1.0.0: 0x70009e8a60 (BtlRandom::Initialize())
#define BTL_AI_DECIDE     0x7000a5c9a0ull  // Pikachu 1.0.0: 0x7000a5c9b0 (BTL_CLIENT::aiDecisionToAction)
#define BTL_VIEW_GET_RULE 0x7000a7e130ull  // Pikachu 1.0.0: 0x7000a7e140 (BattleView::GetRule — vtable+0x6F8)
#define BTL_VIEW_GET_COMM 0x7000a6e7a0ull  // Pikachu 1.0.0: 0x7000a6e7b0 (BattleView::GetCommMode — vtable+0x700)
#define BTL_VIEW_IS_MULTI 0x7000a6e860ull  // Pikachu 1.0.0: 0x7000a6e870 (BattleView::IsMultiBattle — vtable+0x718)
#define BTL_INIT_TRAINERS 0x70009d4d60ull  // Pikachu 1.0.0: 0x70009d4d70 (BTL_MAIN::InitTrainers — populates BTL_TRAINER_INFO[0..1] in 1v1/2v2 battles)
#define BTL_INIT_POKECON  0x70009d66c0ull  // Pikachu 1.0.0: 0x70009d66d0 (BTL_MAIN::InitPokeCons — right after offline f_70009d6490 populates BTL_TRAINER_INFO[0..3])
#define BTL_IS_AI_CLIENT  0x7000a54ce0ull  // Pikachu 1.0.0: 0x7000a54cf0 (BtlUtil::IsAIClient)
#define BTL_CLIENT_SEND   0x7000a566c0ull  // Pikachu 1.0.0: 0x7000a566d0 (BTL_CLIENT::SendReply)
#define BTL_AI_ACT_SELECT 0x7000a577f0ull  // Pikachu 1.0.0: 0x7000a57800 (BTL_CLIENT::AI_ActSelect, req 2)
#define BTL_AI_POKE_IN    0x7000a58000ull  // Pikachu 1.0.0: 0x7000a58010 (BTL_CLIENT::AI_PokeIn, req 4 & 5)
#define BTL_FLAGWORK_SET  0x70001c41e0ull  // Pikachu 1.0.0: 0x70001c41b0 (FlagWork::SetFlag)
#define BTL_TR_SIGHT_CHK  0x70002768e0ull  // Pikachu 1.0.0: 0x70002768b0 (FieldTrainerObject::IsPlayerInSight)

// Pikachu 1.0.0 CoreParam / PokemonParam / Personal / BTL_CLIENT helpers (called directly via rt_call_original on game thread)
#define PK_PML_GET_SPECIES_NAME 0x700071fab0ull  // Pml::GetSpeciesName(uint16_t *out_utf16_13, uint32_t species, uint32_t lang)
#define PK_PML_GET_SYSTEM       0x700073b450ull  // Pml::GetSystem() -> PmlSystem * (+0x308 = uint8_t lang)
#define PK_PERSONAL_LOAD        0x700071fbb0ull  // Personal::Load(uint32_t species, uint32_t form)
#define PK_PERSONAL_GET_PARAM   0x700071fbd0ull  // Personal::GetParam(uint32_t param_id) -> 0..5 = HP,Atk,Def,Spe,SpA,SpD
#define PK_CORE_SERIALIZE       0x7000729a50ull  // CoreParam::Serialize(CoreParam *core, void *buf_260)
#define PK_CORE_DESERIALIZE     0x7000729bb0ull  // CoreParam::Deserialize(CoreParam *core, const void *buf_260)
#define PK_PARAM_GET_SPECIES    0x70007248f0ull  // PokemonParam::GetSpecies(PokemonParam *param) -> uint16_t
#define PK_PARAM_GET_STAT       0x7000725d00ull  // PokemonParam::GetStat(PokemonParam *param, uint32_t idx) -> uint16_t (0=MaxHP)
#define PK_PARAM_GET_HP         0x7000726520ull  // PokemonParam::GetHp(PokemonParam *param) -> uint16_t
#define PK_PARAM_GET_FORM       0x70007269f0ull  // PokemonParam::GetForm(PokemonParam *param) -> uint8_t
#define PK_PARAM_GET_LEVEL      0x70007266b0ull  // PokemonParam::GetLevel(PokemonParam *param) -> uint8_t
#define PK_PARAM_IS_NICKNAMED   0x7000727dd0ull  // PokemonParam::IsNicknamed(PokemonParam *param) -> bool
#define PK_PARAM_GET_NICKNAME   0x7000727df0ull  // PokemonParam::GetNickname(PokemonParam *param, uint16_t *out, uint32_t max)
#define PK_PARAM_IS_SHINY       0x7000728c30ull  // PokemonParam::IsShiny(PokemonParam *param) -> bool
#define PK_PARAM_SET_ITEM       0x7000724920ull  // PokemonParam::SetHeldItem(PokemonParam *param, uint16_t item_id)
#define PK_PARAM_CHANGE_SPECIES 0x70007284f0ull  // PokemonParam::ChangeSpecies(PokemonParam *param, uint16_t species, uint8_t form)
#define PK_PARAM_SET_LEVEL      0x7000a77370ull  // PokemonParam::SetLevel(PokemonParam *param, uint32_t level) -> sets EXP for species growth rate
#define PK_PARAM_SET_DEF_MOVES  0x7000724180ull  // PokemonParam::SetDefaultMoves(PokemonParam *param)
#define PK_PARAM_RESET_NICK     0x7000724310ull  // PokemonParam::ResetNicknameToSpeciesName(PokemonParam *param)
#define PK_PARAM_RECALC_STATS   0x7000725bd0ull  // PokemonParam::RecalcStats(PokemonParam *param, bool full_heal)
#define PK_PARAM_HEAL_CALC      0x7000724370ull  // PokemonParam::RecalcBattleStatsAndHeal(PokemonParam *param) -> full HP, PP, status
#define PK_BTL_ACTSELECT_INIT   0x7000a5a620ull  // BTL_CLIENT::actSelect_InitPos(BTL_CLIENT *client)
#define PK_BTL_RNG_SEED         0x70009e8a90ull  // BtlRandom::Initialize(BtlRandom *this, uint64_t seed)
#define PK_BTL_INIT_TR_MYSTATUS 0x70009d5130ull  // BTL_MAIN::InitTrainerInfoFromMyStatus(btl_main, slot, alloc, &myStatus)
#define GOT_BTL_ACTSELECT_NEXT  0x7001608b98ull  // GOT slot holding BTL_CLIENT::actSelect_NextPos state fn ptr
#define GOT_INPUT_MGR           0x70015faea0ull  // GOT slot holding InputManager ** (J1 pad at +0x70, J2 pad at +0xF0)

// Verified offsets (docs/NET_OFFSETS.md)
#define GOT_BTL_ALLOCATOR    0x70015faab8ull
#define OFF_FIELDSYS_PROCMGR 0x68ull
#define OFF_FIELDSYS_MGR     0x98ull
#define OFF_FIELDMGR_SAVE    0x58ull
#define OFF_FIELDMGR_PARTY   0x60ull
#define OFF_SAVE_MYSTATUS    0x78ull
#define OFF_SAVE_FLAGWORK    0x80ull
#define OFF_TRAINER_FLAGHASH 0xD48ull  // FieldTrainerObject + 0x50 + 0xCF8 (verified main_068.c:9917)
#define FNV1A_EMPTY_HASH     0xcbf29ce484222645ull
#define OFF_PMLSYS_LANG      0x308ull
#define MYSTATUS_DATA_OFF    0x58ull
#define MYSTATUS_DATA_SIZE   0x168u   // 360 bytes copied by MyStatus::CopyFrom (f_70001c9c80)
#define MYSTATUS_NAME_OFF    0x90ull  // UTF-16LE player name (up to 13 chars)

#define OFF_PARTY_SLOTS      0x58ull  // PokemonParam *slots[6]
#define OFF_PARTY_COUNT      0x88ull  // uint8_t count (0..6)
#define OFF_PARAM_CORE       0x98ull  // CoreParam *
#define OFF_CORE_CALC_PTR    0x08ull  // void *calc_data (0x1C bytes)
#define OFF_CORE_DATA_PTR    0x10ull  // void *core_data (0xE8 bytes)
#define OFF_CORE_ENCRYPTED   0x18ull  // uint8_t is_encrypted

#define OFF_BTLEV_KIND         0xD0ull  // BattleEvent + 0xD0 (uint32_t: 1=Trainer battle, 2=Wild battle)
#define OFF_BTLEV_SETUP_RULE   0xE4ull  // BattleEvent + 0xE0 (BattleSetupParam) + 0x04 (rule: 0=1v1, 1=2v2, 3=2v1)
#define OFF_BTLEV_SETUP_MULTI  0x145ull // BattleEvent + 0xE0 (BattleSetupParam) + 0x65 (multi_mode: 0=normal, 3=multi)
#define OFF_BTLEV_SETUP_MYCID  0x146ull // BattleEvent + 0xE0 (BattleSetupParam) + 0x66 (uint8_t myClientID: 0=Host, 1=Client PvP, 2=Client Multi)
#define OFF_BTLEV_SETUP_P1     0x190ull // BattleEvent + 0xE0 (BattleSetupParam) + 0xB0 (Local player PokeParty *)
#define OFF_BTLEV_SETUP_ENEMY  0x198ull // BattleEvent + 0xE0 (BattleSetupParam) + 0xB8 (Enemy 1 PokeParty *)
#define OFF_BTLEV_SETUP_ALLY   0x1A0ull // BattleEvent + 0xE0 (BattleSetupParam) + 0xC0 (Ally/Remote player PokeParty *)
#define OFF_BTLEV_SETUP_ENEMY2 0x1A8ull // BattleEvent + 0xE0 (BattleSetupParam) + 0xC8 (Enemy 2 PokeParty *)
#define OFF_BTLEV_SETUP_FLAGS  0x574ull // BattleEvent + 0xE0 (BattleSetupParam) + 0x494 (flags: 0x40=NoBlackout, 0x2000|0x4000=NoBag/NoExp)
#define OFF_BTLEV_SETUP_NOMONEY 0x584ull // BattleEvent + 0xE0 (BattleSetupParam) + 0x4A4 (uint8_t: 1=prize money 0)
#define OFF_BTLEV_SETUP_RESULT 0x5E8ull // BattleEvent + 0xE0 (BattleSetupParam) + 0x508 (uint32_t battle result)
#define OFF_BTLEV_SETUP_LVLF   0x63Full // BattleEvent + 0xE0 (BattleSetupParam) + 0x55F (uint8_t[6] per-slot battle evolve/level flags)

#define NET_BTL_FLAG_SOLO_SPLIT 1u      // bit 0 of NetBattleStartPkt.party.reserved: split solo trainer team across enemy0 & enemy1

#define BTL_DESC_SIZE          0x30u
#define PB7_FULL_SIZE          0x104u   // 0xE8 core + 0x1C calc (exact CoreParam::Serialize/Deserialize format)
#define BTL_REPLY_MAX_PAYLOAD  48u      // BTL_CLIENT send_buf at +0x230 is 0x2C (44) bytes
#define BTL_REPLY_BUF_LIMIT    0x2Cu
#define BTL_REPLY_Q_CAP        16u
#define BTL_REQ_PEER_ENDED     0xFFFFu

typedef struct NetPokeRaw {
    uint8_t pb7[PB7_FULL_SIZE];
    uint8_t valid;
    uint8_t pad[3];
} NetPokeRaw;

_Static_assert(sizeof(NetPokeRaw) == 264, "NetPokeRaw must be 264 bytes");

typedef struct NetPartyData {
    uint32_t count;
    uint32_t reserved;
    NetPokeRaw slots[6];
} NetPartyData;

_Static_assert(sizeof(NetPartyData) == 1592, "NetPartyData must be 1592 bytes");

typedef struct NetBattleStartPkt {
    uint8_t desc[BTL_DESC_SIZE];
    uint64_t rng_seed;
    NetPartyData party;
} NetBattleStartPkt;

_Static_assert(sizeof(NetBattleStartPkt) == 1648, "NetBattleStartPkt must be 1648 bytes");

typedef struct NetBattleAcceptPkt {
    uint64_t rng_seed;
    NetPartyData party;
} NetBattleAcceptPkt;

_Static_assert(sizeof(NetBattleAcceptPkt) == 1600, "NetBattleAcceptPkt must be 1600 bytes");

typedef struct NetBattleReplyPkt {
    uint32_t seq;
    uint16_t req_type;    // 2 = TurnAction, 4 = FaintSwitch, 5 = MidSwitch
    uint16_t payload_len; // normally 0x2C (44 bytes)
    uint8_t  sender_cid;  // 0 = Host, 2 = Client
    uint8_t  pad[3];
    uint8_t  payload[BTL_REPLY_MAX_PAYLOAD];
} NetBattleReplyPkt;

_Static_assert(sizeof(NetBattleReplyPkt) == 60, "NetBattleReplyPkt must be 60 bytes");

typedef struct NetPvpStatePkt {
    uint8_t  open;
    uint8_t  ready;
    uint8_t  rule;          // 0 = 1v1 Individual, 1 = 2v2 Doble
    uint8_t  level_50;      // 0 = Nivel real, 1 = Nivel 50 plano
    uint8_t  in_battle;
    uint8_t  party_count;
    uint8_t  pad[2];
    uint32_t settings_rev;
    char     trainer_name[48];
} NetPvpStatePkt;

_Static_assert(sizeof(NetPvpStatePkt) == 60, "NetPvpStatePkt must be 60 bytes");

typedef struct NetPvpStartPkt {
    uint8_t      rule;
    uint8_t      level_50;
    uint8_t      mystatus_valid;
    uint8_t      pad[5];
    uint64_t     rng_seed;
    NetPartyData party;
    uint8_t      mystatus[MYSTATUS_DATA_SIZE];
} NetPvpStartPkt;

_Static_assert(sizeof(NetPvpStartPkt) == 1968, "NetPvpStartPkt must be 1968 bytes");

typedef struct NetPvpAcceptPkt {
    uint8_t      mystatus_valid;
    uint8_t      pad[7];
    uint64_t     rng_seed;
    NetPartyData party;
    uint8_t      mystatus[MYSTATUS_DATA_SIZE];
} NetPvpAcceptPkt;

_Static_assert(sizeof(NetPvpAcceptPkt) == 1968, "NetPvpAcceptPkt must be 1968 bytes");

typedef struct NetTrainerFlagPkt {
    uint64_t flag_hash;
} NetTrainerFlagPkt;

_Static_assert(sizeof(NetTrainerFlagPkt) == 8, "NetTrainerFlagPkt must be 8 bytes");

static pthread_mutex_t g_btl_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_in_coop_battle;
static uint32_t g_coop_rule;
static uint8_t g_coop_multi;
static bool g_coop_solo_split;
static bool g_launching_remote_battle;
static bool g_launched_via_field_update;
static bool g_remote_battle_pending;
static uint8_t g_remote_desc[BTL_DESC_SIZE];
static uint8_t g_orig_desc[BTL_DESC_SIZE];
static bool g_orig_desc_valid;
static uint64_t g_battle_rng_seed;
static uint64_t g_battle_wait_start_ns;
static uint64_t g_remote_battle_rx_ns;
static NetPartyData g_local_party;
static bool g_local_party_ready;
static NetPartyData g_remote_party;
static bool g_remote_party_ready;
static uint32_t g_last_btl_state = ~0u;
static uint64_t g_need_fadein_ev = 0;

// Defeated trainer flag synchronization (prevents peer from being re-challenged by defeated co-op trainers)
#define MAX_KNOWN_TR_FLAGS   64u
#define MAX_PENDING_TR_FLAGS 32u
static uint64_t g_known_tr_flags[MAX_KNOWN_TR_FLAGS];
static uint32_t g_known_tr_flag_pos;
static uint64_t g_pending_tr_flags[MAX_PENDING_TR_FLAGS];
static uint32_t g_pending_tr_flag_cnt;
static bool     g_applying_remote_tr_flag;

// Online PvP Duel state (guarded by g_btl_lock)
static bool g_in_pvp_battle;
static uint8_t g_pvp_battle_rule;
static bool g_pvp_battle_lv50;
static bool g_pvp_post_heal_pending;
static bool g_pvp_local_open;
static bool g_pvp_local_ready;
static uint8_t g_pvp_rule;
static bool g_pvp_level_50;
static uint32_t g_pvp_settings_rev = 1;
static int g_pvp_local_count;
static NetPvpPokeSummary g_pvp_local_party[6];
static char g_pvp_local_name[48];
static bool g_pvp_peer_open;
static bool g_pvp_peer_ready;
static bool g_pvp_peer_in_battle;
static int g_pvp_peer_count;
static char g_pvp_peer_name[48];
static uint8_t g_pvp_peer_mystatus[MYSTATUS_DATA_SIZE];
static bool g_pvp_peer_mystatus_valid;
static bool g_pvp_remote_start_pending;
static NetPvpStartPkt g_pvp_pending_start;
static bool g_pvp_was_connected;
static uint64_t g_pvp_last_field_ms;
static uint64_t g_pvp_last_refresh_ms;
static bool g_pvp_need_refresh = true;
static bool g_pvp_need_send_state;
static bool g_pvp_status_is_error;
static bool g_pvp_status_is_success;
static char g_pvp_status_msg[192];

// Per-slot ownership table for legacy merged-party mode (unused in native Multi Battle multi_mode==3)
static uint8_t g_coop_slot_owner[6];
static uint8_t g_coop_slot_orig_idx[6];
static uint32_t g_coop_slot_count;
static bool g_coop_party_merged;

// Multi Battle reply synchronization state (FIFO queue guarded by g_btl_lock)
static uint32_t g_rng_init_seq;
static uint32_t g_ai_redirect_seq;
static uint32_t g_reply_tx_seq;
static NetBattleReplyPkt g_reply_q[BTL_REPLY_Q_CAP];
static uint32_t g_reply_q_head;
static uint32_t g_reply_q_tail;
static bool g_wait_logged;
static bool g_peer_battle_ended;

// Thread-local stash for BTL_POKEPARAM::Setup post-observer
static __thread uint64_t t_bpp_obj;
static __thread uint8_t t_bpp_id;

static void reset_turn_sync_locked(void) {
    g_rng_init_seq = 0;
    g_ai_redirect_seq = 0;
    g_reply_tx_seq = 0;
    g_reply_q_head = 0;
    g_reply_q_tail = 0;
    memset(g_reply_q, 0, sizeof(g_reply_q));
    g_wait_logged = false;
    g_peer_battle_ended = false;
}

RT_ON_RESET(net_battle_reset) {
    pthread_mutex_lock(&g_btl_lock);
    g_in_coop_battle = false;
    g_coop_rule = 0;
    g_coop_multi = 0;
    g_coop_solo_split = false;
    g_launching_remote_battle = false;
    g_launched_via_field_update = false;
    g_remote_battle_pending = false;
    g_remote_battle_rx_ns = 0;
    g_orig_desc_valid = false;
    g_battle_rng_seed = 0;
    g_battle_wait_start_ns = 0;
    memset(&g_local_party, 0, sizeof(g_local_party));
    g_local_party_ready = false;
    memset(&g_remote_party, 0, sizeof(g_remote_party));
    g_remote_party_ready = false;
    g_last_btl_state = ~0u;
    g_need_fadein_ev = 0;
    memset(g_coop_slot_owner, 0, sizeof(g_coop_slot_owner));
    memset(g_coop_slot_orig_idx, 0, sizeof(g_coop_slot_orig_idx));
    g_coop_slot_count = 0;
    g_coop_party_merged = false;
    g_in_pvp_battle = false;
    g_pvp_battle_rule = 0;
    g_pvp_battle_lv50 = false;
    g_pvp_post_heal_pending = false;
    g_pvp_local_open = false;
    g_pvp_local_ready = false;
    g_pvp_rule = 0;
    g_pvp_level_50 = false;
    g_pvp_settings_rev = 1;
    g_pvp_local_count = 0;
    memset(g_pvp_local_party, 0, sizeof(g_pvp_local_party));
    g_pvp_local_name[0] = '\0';
    g_pvp_peer_open = false;
    g_pvp_peer_ready = false;
    g_pvp_peer_in_battle = false;
    g_pvp_peer_count = 0;
    g_pvp_peer_name[0] = '\0';
    memset(g_pvp_peer_mystatus, 0, sizeof(g_pvp_peer_mystatus));
    g_pvp_peer_mystatus_valid = false;
    g_pvp_remote_start_pending = false;
    memset(&g_pvp_pending_start, 0, sizeof(g_pvp_pending_start));
    g_pvp_was_connected = false;
    g_pvp_last_field_ms = 0;
    g_pvp_last_refresh_ms = 0;
    g_pvp_need_refresh = true;
    g_pvp_need_send_state = false;
    g_pvp_status_is_error = false;
    g_pvp_status_is_success = false;
    g_pvp_status_msg[0] = '\0';
    reset_turn_sync_locked();
    pthread_mutex_unlock(&g_btl_lock);
}

static uint64_t btl_now_ms(void) {
    return plat_now_ns() / 1000000ull;
}

static void pvp_set_status_locked(bool is_err, bool is_ok, const char *msg) {
    g_pvp_status_is_error = is_err;
    g_pvp_status_is_success = is_ok;
    if (msg) {
        snprintf(g_pvp_status_msg, sizeof(g_pvp_status_msg), "%s", msg);
    } else {
        g_pvp_status_msg[0] = '\0';
    }
}

static void pvp_utf16_to_utf8(const uint16_t *src, size_t max_chars, char *dst, size_t dst_cap) {
    size_t o = 0;
    if (!dst || dst_cap == 0) return;
    for (size_t i = 0; i < max_chars && src[i] != 0; i++) {
        uint32_t cp = src[i];
        if (cp < 0x80u) {
            if (o + 1 >= dst_cap) break;
            dst[o++] = (char)cp;
        } else if (cp < 0x800u) {
            if (o + 2 >= dst_cap) break;
            dst[o++] = (char)(0xC0u | (cp >> 6));
            dst[o++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            if (o + 3 >= dst_cap) break;
            dst[o++] = (char)(0xE0u | (cp >> 12));
            dst[o++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[o++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    dst[o] = '\0';
}

static bool valid_guest_ptr(uint64_t p) {
    return p >= GUEST_LO && p < GUEST_HI && (p & 3ull) == 0;
}

// Call PokeParty::GetMemberPointer virtual method (vtable + 0x50) on game thread,
// with direct slot-array fallback so all 6 pre-allocated slots are accessible.
static uint64_t party_get_member_guest(Cpu *c, uint64_t party, uint32_t idx) {
    if (!valid_guest_ptr(party) || idx >= 6u) return 0;
    uint64_t vtbl = *(const uint64_t *)(uintptr_t)party;
    if (valid_guest_ptr(vtbl)) {
        uint64_t fn = *(const uint64_t *)(uintptr_t)(vtbl + 0x50ull);
        if (fn >= GUEST_LO && fn < GUEST_HI) {
            c->x[0] = party;
            c->x[1] = idx;
            rt_call_original(c, fn);
            if (valid_guest_ptr(c->x[0])) return c->x[0];
        }
    }
    return *(const uint64_t *)(uintptr_t)(party + OFF_PARTY_SLOTS + (uint64_t)idx * 8ull);
}

// Call PokeParty::RemoveMember virtual method (vtable + 0x38, f_7000721680) on game thread.
// Clears the slot via PokemonParam::Clear(), compacts slots, and decrements OFF_PARTY_COUNT.
static void party_remove_member_guest(Cpu *c, uint64_t party, uint32_t idx) {
    if (!valid_guest_ptr(party)) return;
    uint64_t vtbl = *(const uint64_t *)(uintptr_t)party;
    if (!valid_guest_ptr(vtbl)) return;
    uint64_t fn = *(const uint64_t *)(uintptr_t)(vtbl + 0x38ull);
    if (fn < GUEST_LO || fn >= GUEST_HI) return;
    c->x[0] = party;
    c->x[1] = idx;
    rt_call_original(c, fn);
}

// Serialize local PokeParty on the GAME THREAD using PokeParty::vtable+0x50 and CoreParam::Serialize (f_7000729a50).
static bool serialize_local_party_guest(Cpu *c, uint64_t field_sys, NetPartyData *out) {
    memset(out, 0, sizeof(*out));
    if (!c || !valid_guest_ptr(field_sys)) {
        LOG("[net/btl] serialize_local_party: invalid field_sys=0x%llx\n", (unsigned long long)field_sys);
        return false;
    }

    uint64_t field_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FIELDSYS_MGR);
    if (!valid_guest_ptr(field_mgr)) {
        LOG("[net/btl] serialize_local_party: invalid field_mgr=0x%llx\n", (unsigned long long)field_mgr);
        return false;
    }

    uint64_t party = *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FIELDMGR_PARTY);
    if (!valid_guest_ptr(party)) {
        LOG("[net/btl] serialize_local_party: invalid party=0x%llx\n", (unsigned long long)party);
        return false;
    }

    uint8_t count = *(const uint8_t *)(uintptr_t)(party + OFF_PARTY_COUNT);
    if (count > 6) count = 6;

    uint64_t save_x[32];
    memcpy(save_x, c->x, sizeof(save_x));
    uint64_t save_sp = c->sp;
    c->sp = (save_sp - 0x140ull) & ~15ull;
    uint64_t buf_addr = c->sp + 0x10ull;

    uint32_t valid_count = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t param = party_get_member_guest(c, party, i);
        if (!valid_guest_ptr(param)) {
            LOG("[net/btl] serialize_local_party[%u]: invalid param=0x%llx (party=0x%llx count=%u)\n",
                i, (unsigned long long)param, (unsigned long long)party, (unsigned)count);
            continue;
        }

        uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
        if (!valid_guest_ptr(core)) {
            LOG("[net/btl] serialize_local_party[%u]: invalid core=0x%llx\n", i, (unsigned long long)core);
            continue;
        }

        memset((void *)(uintptr_t)buf_addr, 0, PB7_FULL_SIZE);
        c->x[0] = core;
        c->x[1] = buf_addr;
        rt_call_original(c, PK_CORE_SERIALIZE);

        // Verify species via PokemonParam::GetSpecies
        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_SPECIES);
        uint16_t sp = (uint16_t)(c->x[0] & 0xFFFFu);
        if (sp == 0) {
            LOG("[net/btl] serialize_local_party[%u]: species=0\n", i);
            continue;
        }

        memcpy(out->slots[valid_count].pb7, (const void *)(uintptr_t)buf_addr, PB7_FULL_SIZE);
        out->slots[valid_count].valid = 1u;
        LOG("[net/btl] Serialized local party[%u]: species=%u\n", valid_count, (unsigned)sp);
        valid_count++;
    }

    memcpy(c->x, save_x, sizeof(save_x));
    c->sp = save_sp;

    out->count = valid_count;
    return valid_count > 0;
}

// Read local MyStatus payload (0x168 bytes at MyStatus + 0x58) and UTF-8 trainer name (+0x90).
static bool serialize_local_mystatus_guest(uint64_t field_sys, uint8_t out_data[MYSTATUS_DATA_SIZE],
                                           char out_name[48]) {
    if (out_data) memset(out_data, 0, MYSTATUS_DATA_SIZE);
    if (out_name) out_name[0] = '\0';
    if (!valid_guest_ptr(field_sys)) return false;

    uint64_t field_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FIELDSYS_MGR);
    if (!valid_guest_ptr(field_mgr)) return false;
    uint64_t save_c = *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FIELDMGR_SAVE);
    if (!valid_guest_ptr(save_c)) return false;
    uint64_t my_status = *(const uint64_t *)(uintptr_t)(save_c + OFF_SAVE_MYSTATUS);
    if (!valid_guest_ptr(my_status)) return false;

    if (out_data) {
        memcpy(out_data, (const void *)(uintptr_t)(my_status + MYSTATUS_DATA_OFF), MYSTATUS_DATA_SIZE);
    }
    if (out_name) {
        const uint16_t *u16 = (const uint16_t *)(uintptr_t)(my_status + MYSTATUS_NAME_OFF);
        pvp_utf16_to_utf8(u16, 13u, out_name, 48u);
    }
    return true;
}

// Fully heal every Pokemon in a PokeParty (100% HP, 100% PP for all 4 moves, clear status).
// If force_lv50 is true, temporarily sets battle-copy level to 50 before recalculating stats.
static void heal_party_guest(Cpu *c, uint64_t party, bool force_lv50) {
    if (!c || !valid_guest_ptr(party)) return;
    uint8_t count = *(const uint8_t *)(uintptr_t)(party + OFF_PARTY_COUNT);
    if (count > 6u) count = 6u;
    if (count == 0u) return;

    uint64_t save_x[32];
    u128 save_v[32];
    memcpy(save_x, c->x, sizeof(save_x));
    memcpy(save_v, c->v, sizeof(save_v));
    uint64_t save_sp = c->sp;

    for (uint32_t i = 0; i < (uint32_t)count; i++) {
        uint64_t param = party_get_member_guest(c, party, i);
        if (!valid_guest_ptr(param)) continue;

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_SPECIES);
        if ((uint16_t)(c->x[0] & 0xFFFFu) == 0u) continue;

        if (force_lv50) {
            c->x[0] = param;
            c->x[1] = 50ull;
            rt_call_original(c, PK_PARAM_SET_LEVEL);
        }

        c->x[0] = param;
        c->x[1] = 1ull;
        rt_call_original(c, PK_PARAM_RECALC_STATS);

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_HEAL_CALC);
    }

    memcpy(c->x, save_x, sizeof(save_x));
    memcpy(c->v, save_v, sizeof(save_v));
    c->sp = save_sp;
}

static void heal_local_save_party_guest(Cpu *c, uint64_t field_sys) {
    if (!c || !valid_guest_ptr(field_sys)) return;
    uint64_t field_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FIELDSYS_MGR);
    if (!valid_guest_ptr(field_mgr)) return;
    uint64_t party = *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FIELDMGR_PARTY);
    if (!valid_guest_ptr(party)) return;
    heal_party_guest(c, party, false);
    LOG("[net/pvp] Healed local save party completely (HP + PP + status)\n");
}

static uint32_t pvp_get_game_lang_guest(Cpu *c) {
    c->x[0] = 0;
    rt_call_original(c, PK_PML_GET_SYSTEM);
    uint64_t sys = c->x[0];
    if (valid_guest_ptr(sys)) {
        uint8_t lang = *(const uint8_t *)(uintptr_t)(sys + OFF_PMLSYS_LANG);
        if (lang >= 1u && lang <= 10u) return (uint32_t)lang;
    }
    return 7u;  // Spanish fallback
}

static void refresh_pvp_local_summary_guest(Cpu *c, uint64_t field_sys) {
    if (!c || !valid_guest_ptr(field_sys)) return;
    uint64_t field_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FIELDSYS_MGR);
    if (!valid_guest_ptr(field_mgr)) return;
    uint64_t party = *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FIELDMGR_PARTY);
    if (!valid_guest_ptr(party)) return;

    char local_name[48];
    serialize_local_mystatus_guest(field_sys, NULL, local_name);

    uint8_t count = *(const uint8_t *)(uintptr_t)(party + OFF_PARTY_COUNT);
    if (count > 6u) count = 6u;

    uint64_t save_x[32];
    u128 save_v[32];
    memcpy(save_x, c->x, sizeof(save_x));
    memcpy(save_v, c->v, sizeof(save_v));
    uint64_t save_sp = c->sp;
    c->sp = (save_sp - 0x80ull) & ~15ull;
    uint64_t u16_buf = c->sp + 0x10ull;

    uint32_t lang = pvp_get_game_lang_guest(c);
    NetPvpPokeSummary summaries[6];
    memset(summaries, 0, sizeof(summaries));
    int valid_n = 0;

    for (uint32_t i = 0; i < (uint32_t)count; i++) {
        uint64_t param = party_get_member_guest(c, party, i);
        if (!valid_guest_ptr(param)) continue;

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_SPECIES);
        uint16_t sp = (uint16_t)(c->x[0] & 0xFFFFu);
        if (sp == 0u) continue;

        NetPvpPokeSummary *dst = &summaries[valid_n];
        dst->species = sp;
        dst->valid = 1u;

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_FORM);
        dst->form = (uint8_t)(c->x[0] & 0xFFu);

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_LEVEL);
        dst->level = (uint8_t)(c->x[0] & 0xFFu);

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_IS_SHINY);
        dst->shiny = (uint8_t)(c->x[0] & 1u);

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_HP);
        dst->hp = (uint16_t)(c->x[0] & 0xFFFFu);

        c->x[0] = param;
        c->x[1] = 0ull;
        rt_call_original(c, PK_PARAM_GET_STAT);
        dst->max_hp = (uint16_t)(c->x[0] & 0xFFFFu);

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_IS_NICKNAMED);
        bool is_nick = (c->x[0] & 1u) != 0u;

        memset((void *)(uintptr_t)u16_buf, 0, 32u);
        if (is_nick) {
            c->x[0] = param;
            c->x[1] = u16_buf;
            c->x[2] = 13ull;
            rt_call_original(c, PK_PARAM_GET_NICKNAME);
            pvp_utf16_to_utf8((const uint16_t *)(uintptr_t)u16_buf, 13u, dst->name, sizeof(dst->name));
        }
        if (dst->name[0] == '\0') {
            memset((void *)(uintptr_t)u16_buf, 0, 32u);
            c->x[0] = u16_buf;
            c->x[1] = (uint64_t)sp;
            c->x[2] = (uint64_t)lang;
            rt_call_original(c, PK_PML_GET_SPECIES_NAME);
            pvp_utf16_to_utf8((const uint16_t *)(uintptr_t)u16_buf, 13u, dst->name, sizeof(dst->name));
        }
        if (dst->name[0] == '\0') {
            snprintf(dst->name, sizeof(dst->name), "Pokemon #%u", (unsigned)sp);
        }
        valid_n++;
    }

    memcpy(c->x, save_x, sizeof(save_x));
    memcpy(c->v, save_v, sizeof(save_v));
    c->sp = save_sp;

    pthread_mutex_lock(&g_btl_lock);
    bool changed = (g_pvp_local_count != valid_n) || (strcmp(g_pvp_local_name, local_name) != 0);
    g_pvp_local_count = valid_n;
    memcpy(g_pvp_local_party, summaries, sizeof(summaries));
    snprintf(g_pvp_local_name, sizeof(g_pvp_local_name), "%s", local_name);
    if (changed && g_pvp_local_open) {
        g_pvp_need_send_state = true;
    }
    pthread_mutex_unlock(&g_btl_lock);
}

static void pvp_send_state_now(void) {
    if (!net_is_connected()) return;
    NetPvpStatePkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    pthread_mutex_lock(&g_btl_lock);
    pkt.open = g_pvp_local_open ? 1u : 0u;
    pkt.ready = g_pvp_local_ready ? 1u : 0u;
    pkt.rule = g_pvp_rule;
    pkt.level_50 = g_pvp_level_50 ? 1u : 0u;
    pkt.in_battle = (g_in_coop_battle || g_in_pvp_battle) ? 1u : 0u;
    pkt.party_count = (uint8_t)g_pvp_local_count;
    pkt.settings_rev = g_pvp_settings_rev;
    snprintf(pkt.trainer_name, sizeof(pkt.trainer_name), "%s", g_pvp_local_name);
    pthread_mutex_unlock(&g_btl_lock);
    net_send_reliable(PKT_PVP_STATE, &pkt, sizeof(pkt));
}

// ---- TCP packet handlers (called from net_core background thread — DO NOT touch guest memory here!)
static void on_pkt_battle_start(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len != sizeof(NetBattleStartPkt)) {
        LOG("[net/btl] PKT_BATTLE_START bad size=%u\n", len);
        return;
    }

    NetBattleStartPkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));

    uint32_t btype = *(const uint32_t *)(pkt.desc + 0x00);
    uint32_t ally = *(const uint32_t *)(pkt.desc + 0x04);
    uint32_t enemy0 = *(const uint32_t *)(pkt.desc + 0x08);
    uint32_t enemy1 = *(const uint32_t *)(pkt.desc + 0x0C);
    bool solo_split = (pkt.party.reserved & NET_BTL_FLAG_SOLO_SPLIT) != 0u;
    LOG("[net/btl] RX PKT_BATTLE_START type=%u ally=%u enemy0=%u enemy1=%u split=%u seed=0x%016llx peer_party=%u\n",
        btype, ally, enemy0, enemy1, solo_split ? 1u : 0u, (unsigned long long)pkt.rng_seed, pkt.party.count);

    pthread_mutex_lock(&g_btl_lock);
    if (g_in_coop_battle) {
        // Simultaneous battle trigger (e.g. both players entered the same Rival/story cutscene at once):
        // Host ALWAYS wins the rng_seed & solo_split tie-break so both PCs share the exact same
        // seed (identical padded enemy partner + identical BtlRandom) and never queue a phantom 2nd battle.
        if (!net_is_host()) {
            memcpy(g_remote_desc, pkt.desc, BTL_DESC_SIZE);
            g_battle_rng_seed = pkt.rng_seed;
            g_coop_solo_split = solo_split;
        }
        g_remote_party = pkt.party;
        g_remote_party_ready = true;
        g_remote_battle_pending = false;
        LOG("[net/btl] Simultaneous PKT_BATTLE_START resolved (%s using Host seed=0x%016llx, peer_party=%u)\n",
            net_is_host() ? "Host" : "Client", (unsigned long long)g_battle_rng_seed, pkt.party.count);
    } else {
        memcpy(g_remote_desc, pkt.desc, BTL_DESC_SIZE);
        g_battle_rng_seed = pkt.rng_seed;
        g_coop_solo_split = solo_split;
        g_remote_party = pkt.party;
        g_remote_party_ready = true;
        g_remote_battle_pending = true;
        g_remote_battle_rx_ns = plat_now_ns();
    }
    // Do NOT set g_in_coop_battle here: this peer may currently be inside a local wild battle.
    // g_in_coop_battle is armed only when the synced trainer BattleEvent actually starts!
    pthread_mutex_unlock(&g_btl_lock);
}

static void on_pkt_battle_accept(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len != sizeof(NetBattleAcceptPkt)) {
        LOG("[net/btl] PKT_BATTLE_ACCEPT bad size=%u\n", len);
        return;
    }

    NetBattleAcceptPkt acc;
    memcpy(&acc, payload, sizeof(acc));

    pthread_mutex_lock(&g_btl_lock);
    g_remote_party = acc.party;
    g_remote_party_ready = true;
    pthread_mutex_unlock(&g_btl_lock);

    LOG("[net/btl] RX PKT_BATTLE_ACCEPT seed=0x%016llx remote_party=%u\n",
        (unsigned long long)acc.rng_seed, acc.party.count);
}

static void on_pkt_battle_action(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len != sizeof(NetBattleReplyPkt)) {
        LOG("[net/btl] PKT_BATTLE_ACTION bad size=%u (expected %zu)\n", len, sizeof(NetBattleReplyPkt));
        return;
    }

    NetBattleReplyPkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));
    if (pkt.req_type == BTL_REQ_PEER_ENDED) {
        pthread_mutex_lock(&g_btl_lock);
        g_peer_battle_ended = true;
        pthread_mutex_unlock(&g_btl_lock);
        LOG("[net/btl] RX PKT_BATTLE_ACTION PEER_ENDED (cid=%u) — releasing any remaining wait to native AI\n",
            (unsigned)pkt.sender_cid);
        return;
    }
    uint32_t w0 = 0, w1 = 0;
    if (pkt.payload_len >= 4u) memcpy(&w0, pkt.payload + 0, 4u);
    if (pkt.payload_len >= 8u) memcpy(&w1, pkt.payload + 4, 4u);
    LOG("[net/btl] RX PKT_BATTLE_ACTION seq=%u cid=%u req=%u len=%u w0=0x%08x w1=0x%08x\n",
        pkt.seq, (unsigned)pkt.sender_cid, (unsigned)pkt.req_type, (unsigned)pkt.payload_len, w0, w1);

    pthread_mutex_lock(&g_btl_lock);
    uint32_t next_tail = (g_reply_q_tail + 1u) % BTL_REPLY_Q_CAP;
    if (next_tail == g_reply_q_head) {
        LOG("[net/btl] WARN: reply queue full, dropping oldest entry!\n");
        g_reply_q_head = (g_reply_q_head + 1u) % BTL_REPLY_Q_CAP;
    }
    g_reply_q[g_reply_q_tail] = pkt;
    g_reply_q_tail = next_tail;
    pthread_mutex_unlock(&g_btl_lock);
}

static void on_pkt_pvp_state(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len != sizeof(NetPvpStatePkt)) {
        LOG("[net/pvp] PKT_PVP_STATE bad size=%u\n", len);
        return;
    }

    NetPvpStatePkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));
    pkt.trainer_name[sizeof(pkt.trainer_name) - 1] = '\0';

    pthread_mutex_lock(&g_btl_lock);
    g_pvp_peer_open = (pkt.open != 0u);
    g_pvp_peer_ready = (pkt.ready != 0u);
    g_pvp_peer_in_battle = (pkt.in_battle != 0u);
    g_pvp_peer_count = (int)pkt.party_count;
    snprintf(g_pvp_peer_name, sizeof(g_pvp_peer_name), "%s", pkt.trainer_name);

    bool adopt_settings = (pkt.settings_rev > g_pvp_settings_rev) ||
                          (pkt.settings_rev == g_pvp_settings_rev && !net_is_host() &&
                           (pkt.rule != g_pvp_rule || (pkt.level_50 != 0u) != g_pvp_level_50));
    if (adopt_settings) {
        g_pvp_rule = (pkt.rule != 0u) ? 1u : 0u;
        g_pvp_level_50 = (pkt.level_50 != 0u);
        g_pvp_settings_rev = pkt.settings_rev;
        if (g_pvp_local_ready) {
            g_pvp_local_ready = false;
            g_pvp_need_send_state = true;
            pvp_set_status_locked(false, false, "Reglas actualizadas por tu rival. Confirma de nuevo.");
        }
    }
    if (!g_pvp_peer_open) {
        g_pvp_peer_ready = false;
    }
    pthread_mutex_unlock(&g_btl_lock);
}

static void on_pkt_pvp_start(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len != sizeof(NetPvpStartPkt)) {
        LOG("[net/pvp] PKT_PVP_START bad size=%u\n", len);
        return;
    }

    NetPvpStartPkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));
    LOG("[net/pvp] RX PKT_PVP_START rule=%u lv50=%u seed=0x%016llx party=%u ms=%u\n",
        (unsigned)pkt.rule, (unsigned)pkt.level_50, (unsigned long long)pkt.rng_seed,
        pkt.party.count, (unsigned)pkt.mystatus_valid);

    pthread_mutex_lock(&g_btl_lock);
    g_pvp_pending_start = pkt;
    g_pvp_remote_start_pending = true;
    pthread_mutex_unlock(&g_btl_lock);
}

static void on_pkt_pvp_accept(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len != sizeof(NetPvpAcceptPkt)) {
        LOG("[net/pvp] PKT_PVP_ACCEPT bad size=%u\n", len);
        return;
    }

    NetPvpAcceptPkt acc;
    memcpy(&acc, payload, sizeof(acc));
    LOG("[net/pvp] RX PKT_PVP_ACCEPT seed=0x%016llx party=%u ms=%u\n",
        (unsigned long long)acc.rng_seed, acc.party.count, (unsigned)acc.mystatus_valid);

    pthread_mutex_lock(&g_btl_lock);
    g_remote_party = acc.party;
    g_remote_party_ready = true;
    if (acc.mystatus_valid) {
        memcpy(g_pvp_peer_mystatus, acc.mystatus, MYSTATUS_DATA_SIZE);
        g_pvp_peer_mystatus_valid = true;
    } else {
        g_pvp_peer_mystatus_valid = false;
    }
    pthread_mutex_unlock(&g_btl_lock);
}

// Cached Kanto (1..151, form 0) Base Stat Totals read directly from ROMFS Personal Table on game thread.
static uint16_t g_kanto_bst[152];
static bool g_kanto_bst_ready;

static uint16_t get_species_bst_guest(Cpu *c, uint16_t species, uint8_t form) {
    c->x[0] = (uint64_t)species;
    c->x[1] = (uint64_t)form;
    rt_call_original(c, PK_PERSONAL_LOAD);
    uint32_t bst = 0;
    for (uint32_t stat_id = 0; stat_id < 6u; stat_id++) {
        c->x[0] = (uint64_t)stat_id;
        rt_call_original(c, PK_PERSONAL_GET_PARAM);
        bst += (uint32_t)(c->x[0] & 0xFFFFu);
    }
    return (uint16_t)bst;
}

static void ensure_kanto_bst_cache(Cpu *c) {
    if (g_kanto_bst_ready) return;
    for (uint16_t sp = 1u; sp <= 151u; sp++) {
        g_kanto_bst[sp] = get_species_bst_guest(c, sp, 0u);
    }
    g_kanto_bst_ready = true;
}

static bool is_excluded_random_partner(uint16_t sp, const uint16_t *existing, uint32_t existing_cnt,
                                       uint16_t ref_bst) {
    for (uint32_t i = 0; i < existing_cnt; i++) {
        if (sp == existing[i]) return true;
    }
    // Exclude non-attacking / gimmick-only species at low levels (Metapod, Kakuna, Abra, Magikarp, Ditto)
    if (sp == 11u || sp == 14u || sp == 63u || sp == 129u || sp == 132u) return true;
    // Exclude Legendary Birds unless reference Pokemon is already pseudo-legendary+ tier
    if ((sp == 144u || sp == 145u || sp == 146u) && ref_bst < 550u) return true;
    // Exclude Mewtwo & Mew unless reference Pokemon is itself top-legendary tier
    if ((sp == 150u || sp == 151u) && ref_bst < 600u) return true;
    return false;
}

// Deterministically pick a different Kanto species (1..151) with similar Base Stat Total (BST)
// using the synchronized g_battle_rng_seed so Host & Client generate the exact same partner.
static uint16_t pick_similar_bst_species(uint64_t seed, uint16_t ref_species, uint16_t ref_bst,
                                         uint8_t ref_level, const uint16_t *existing,
                                         uint32_t existing_cnt, uint16_t *out_pick_bst) {
    static const int k_tolerances[] = { 25, 45, 70, 110, 200, 1000 };
    uint16_t candidates[152];
    uint32_t cand_count = 0;

    for (size_t t = 0; t < sizeof(k_tolerances) / sizeof(k_tolerances[0]); t++) {
        int tol = k_tolerances[t];
        cand_count = 0;
        for (uint16_t sp = 1u; sp <= 151u; sp++) {
            uint16_t bst = g_kanto_bst[sp];
            if (bst == 0u) continue;
            if (is_excluded_random_partner(sp, existing, existing_cnt, ref_bst)) continue;
            int diff = (int)bst - (int)ref_bst;
            if (diff < 0) diff = -diff;
            if (diff <= tol) {
                candidates[cand_count++] = sp;
            }
        }
        // Require at least 4 candidates for good variety, unless at the widest fallback window
        if (cand_count >= 4u || (t + 1u == sizeof(k_tolerances) / sizeof(k_tolerances[0]) && cand_count > 0u)) {
            break;
        }
    }

    if (cand_count == 0u) {
        if (out_pick_bst) *out_pick_bst = ref_bst;
        return ref_species;
    }

    // Deterministic splitmix64 hash from synchronized battle seed + reference species/level/party count
    uint64_t h = seed ^ ((uint64_t)ref_species << 16) ^ ((uint64_t)ref_level << 8)
                 ^ ((uint64_t)existing_cnt << 24) ^ 0xA5A5F00D12345678ull;
    h += 0x9e3779b97f4a7c15ull;
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
    h = (h ^ (h >> 27)) * 0x94d049bb133111ebull;
    h = h ^ (h >> 31);

    uint16_t picked = candidates[h % cand_count];
    if (out_pick_bst) *out_pick_bst = g_kanto_bst[picked];
    return picked;
}

// Remove any trailing Pokemon slots beyond target_cnt via PokeParty::RemoveMember (vtable + 0x38)
// and ensure OFF_PARTY_COUNT matches target_cnt exactly.
static void trim_party_slots_guest(Cpu *c, uint64_t party, uint32_t target_cnt) {
    if (!valid_guest_ptr(party)) return;
    if (target_cnt > 6u) target_cnt = 6u;
    uint8_t cur_cnt = *(const uint8_t *)(uintptr_t)(party + OFF_PARTY_COUNT);
    if (cur_cnt > 6u) cur_cnt = 6u;
    while (cur_cnt > target_cnt) {
        party_remove_member_guest(c, party, (uint32_t)(cur_cnt - 1u));
        uint8_t next_cnt = *(const uint8_t *)(uintptr_t)(party + OFF_PARTY_COUNT);
        if (next_cnt >= cur_cnt) break;
        cur_cnt = next_cnt;
    }
    *(uint8_t *)(uintptr_t)(party + OFF_PARTY_COUNT) = (uint8_t)target_cnt;
}

// If an enemy trainer has an ODD number of Pokemon (1 -> 2, 3 -> 4, 5 -> 6), pad the party with
// 1 deterministic random similar-BST Kanto partner based on their last Pokemon's level & BST,
// avoiding species already in the trainer's party. Runs identically on Host & Client!
static void pad_odd_enemy_party_guest(Cpu *c, uint64_t enemy_party, uint64_t rng_seed, uint64_t buf_addr) {
    if (!valid_guest_ptr(enemy_party)) return;
    uint8_t enemy_cnt = *(const uint8_t *)(uintptr_t)(enemy_party + OFF_PARTY_COUNT);
    if ((enemy_cnt & 1u) == 0u || enemy_cnt >= 6u) return;

    uint32_t src_idx = (uint32_t)(enemy_cnt - 1u);
    uint32_t dst_idx = (uint32_t)enemy_cnt;

    // Collect all species already in the enemy party so the new partner is never a duplicate
    uint16_t existing_sp[6];
    uint32_t existing_cnt = 0;
    for (uint32_t i = 0; i < (uint32_t)enemy_cnt; i++) {
        uint64_t mp = party_get_member_guest(c, enemy_party, i);
        if (!valid_guest_ptr(mp)) continue;
        c->x[0] = mp;
        rt_call_original(c, PK_PARAM_GET_SPECIES);
        uint16_t sp = (uint16_t)(c->x[0] & 0xFFFFu);
        if (sp != 0u && existing_cnt < 6u) {
            existing_sp[existing_cnt++] = sp;
        }
    }

    uint64_t src_param = party_get_member_guest(c, enemy_party, src_idx);
    uint64_t dst_param = party_get_member_guest(c, enemy_party, dst_idx);
    if (!valid_guest_ptr(src_param) || !valid_guest_ptr(dst_param)) return;
    uint64_t src_core = *(const uint64_t *)(uintptr_t)(src_param + OFF_PARAM_CORE);
    uint64_t dst_core = *(const uint64_t *)(uintptr_t)(dst_param + OFF_PARAM_CORE);
    if (!valid_guest_ptr(src_core) || !valid_guest_ptr(dst_core)) return;

    // 1. Read last Pokemon's species, form, level, and BST from ROMFS Personal Table
    c->x[0] = src_param;
    rt_call_original(c, PK_PARAM_GET_SPECIES);
    uint16_t ref_sp = (uint16_t)(c->x[0] & 0xFFFFu);

    c->x[0] = src_param;
    rt_call_original(c, PK_PARAM_GET_FORM);
    uint8_t ref_form = (uint8_t)(c->x[0] & 0xFFu);

    c->x[0] = src_param;
    rt_call_original(c, PK_PARAM_GET_LEVEL);
    uint8_t ref_lv = (uint8_t)(c->x[0] & 0xFFu);
    if (ref_lv < 1u) ref_lv = 1u;
    if (ref_lv > 100u) ref_lv = 100u;

    // 2. Clone src_core -> dst_core to inherit valid OT/ball/IVs/nature/AVs/trainer metadata
    memset((void *)(uintptr_t)buf_addr, 0, PB7_FULL_SIZE);
    c->x[0] = src_core;
    c->x[1] = buf_addr;
    rt_call_original(c, PK_CORE_SERIALIZE);

    c->x[0] = dst_core;
    c->x[1] = buf_addr;
    rt_call_original(c, PK_CORE_DESERIALIZE);

    // 3. Pick a deterministic similar-BST Kanto species (identical on Host & Client)
    ensure_kanto_bst_cache(c);
    uint16_t ref_bst = (ref_sp >= 1u && ref_sp <= 151u && ref_form == 0u)
        ? g_kanto_bst[ref_sp]
        : get_species_bst_guest(c, ref_sp, ref_form);
    uint16_t pick_bst = ref_bst;
    uint16_t pick_sp = pick_similar_bst_species(
        rng_seed, ref_sp, ref_bst, ref_lv, existing_sp, existing_cnt, &pick_bst);

    if (pick_sp != 0u && pick_sp != ref_sp) {
        c->x[0] = dst_param;
        c->x[1] = (uint64_t)pick_sp;
        c->x[2] = 0ull;
        rt_call_original(c, PK_PARAM_CHANGE_SPECIES);

        c->x[0] = dst_param;
        c->x[1] = 0ull;
        rt_call_original(c, PK_PARAM_SET_ITEM);

        c->x[0] = dst_param;
        c->x[1] = (uint64_t)ref_lv;
        rt_call_original(c, PK_PARAM_SET_LEVEL);

        c->x[0] = dst_param;
        rt_call_original(c, PK_PARAM_SET_DEF_MOVES);

        c->x[0] = dst_param;
        rt_call_original(c, PK_PARAM_RESET_NICK);

        c->x[0] = dst_param;
        c->x[1] = 1ull;
        rt_call_original(c, PK_PARAM_RECALC_STATS);

        c->x[0] = dst_param;
        rt_call_original(c, PK_PARAM_HEAL_CALC);
    }

    c->x[0] = dst_param;
    rt_call_original(c, PK_PARAM_GET_SPECIES);
    uint16_t final_sp = (uint16_t)(c->x[0] & 0xFFFFu);

    c->x[0] = dst_param;
    rt_call_original(c, PK_PARAM_GET_LEVEL);
    uint8_t final_lv = (uint8_t)(c->x[0] & 0xFFu);

    if (final_sp != 0u) {
        uint8_t new_cnt = (uint8_t)(enemy_cnt + 1u);
        *(uint8_t *)(uintptr_t)(enemy_party + OFF_PARTY_COUNT) = new_cnt;
        LOG("[net/btl] Padded odd enemy party %u -> %u with random partner species=%u (BST=%u, lv=%u) based on slot[%u] species=%u (BST=%u, lv=%u)!\n",
            (unsigned)enemy_cnt, (unsigned)new_cnt,
            (unsigned)final_sp, (unsigned)pick_bst, (unsigned)final_lv,
            src_idx, (unsigned)ref_sp, (unsigned)ref_bst, (unsigned)ref_lv);
    }
}

// Inject remote player's independent 1..6 Pokemon team into BattleSetupParam on the GAME THREAD:
// - Native Multi Battle (rule == 1, multi_mode == 3):
//   * Sets myClientID (ev + 0x146): 0 on Host, 2 on Client.
//     f_70009d6c90 maps setup+0xB0 -> BTL_POKECON[myClientID] and setup+0xC0 -> BTL_POKECON[myClientID ^ 2],
//     so BOTH PCs end up with identical BTL_POKECON[0]=Host(1..6), [2]=Client(1..6)!
//   * Leaves local PokeParty (ev + 0x190) 100% untouched (native post-battle save via f_7000a52cc0!).
//   * Overwrites Ally PokeParty (ev + 0x1A0) with remote peer's 1..6 Pokemon and trims excess NPC slots.
//   * When solo_split is set, pads odd solo enemy team (1->2, 3->4, 5->6) with a deterministic random
//     similar-BST Kanto partner, then splits even/odd indices across Enemy 1 (ev+0x198) & Enemy 2 (ev+0x1A8).
static void inject_remote_ally_party(Cpu *c, uint64_t ev) {
    NetPartyData remote;
    bool ready = false;
    bool solo_split = false;
    uint64_t rng_seed = 0;
    pthread_mutex_lock(&g_btl_lock);
    if (g_remote_party_ready && g_remote_party.count > 0) {
        remote = g_remote_party;
        ready = true;
    }
    solo_split = g_coop_solo_split;
    rng_seed = g_battle_rng_seed;
    pthread_mutex_unlock(&g_btl_lock);
    if (!ready) {
        LOG("[net/btl] WARN: remote party not ready for co-op injection\n");
        return;
    }

    uint32_t rule = *(const uint32_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_RULE);
    uint8_t multi = *(const uint8_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_MULTI);
    g_coop_rule = rule;
    g_coop_multi = multi;

    uint64_t save_x[32];
    u128 save_v[32];
    memcpy(save_x, c->x, sizeof(save_x));
    memcpy(save_v, c->v, sizeof(save_v));
    uint64_t save_sp = c->sp;
    c->sp = (save_sp - 0x140ull) & ~15ull;
    uint64_t buf_addr = c->sp + 0x10ull;

    // Set myClientID for native Multi Battle (0 on Host, 2 on Client)
    uint8_t my_cid = net_is_host() ? 0u : 2u;
    if (rule == 1u && multi == 3u) {
        *(uint8_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_MYCID) = my_cid;
        LOG("[net/btl] Native Multi Battle configured: rule=%u multi=%u myClientID=%u solo_split=%u\n",
            rule, (unsigned)multi, (unsigned)my_cid, solo_split ? 1u : 0u);
    } else {
        LOG("[net/btl] WARN: unexpected battle mode rule=%u multi=%u (expected rule=1 multi=3)\n",
            rule, (unsigned)multi);
    }

    // 1. Populate Ally PokeParty (ev + 0x1A0) with remote peer's independent 1..6 Pokemon team
    uint64_t ally_party = *(const uint64_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_ALLY);
    if (!valid_guest_ptr(ally_party)) {
        LOG("[net/btl] WARN: Ally PokeParty pointer at ev+0x1A0 is null/invalid (0x%llx)\n",
            (unsigned long long)ally_party);
        goto restore;
    }

    uint32_t max_slots = remote.count;
    if (max_slots > 6u) max_slots = 6u;
    uint32_t copied = 0;

    for (uint32_t i = 0; i < max_slots; i++) {
        if (!remote.slots[i].valid) continue;
        uint64_t param = party_get_member_guest(c, ally_party, copied);
        if (!valid_guest_ptr(param)) break;

        uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
        if (!valid_guest_ptr(core)) break;

        memcpy((void *)(uintptr_t)buf_addr, remote.slots[i].pb7, PB7_FULL_SIZE);
        c->x[0] = core;
        c->x[1] = buf_addr;
        rt_call_original(c, PK_CORE_DESERIALIZE);

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_SPECIES);
        uint16_t sp = (uint16_t)(c->x[0] & 0xFFFFu);
        if (sp == 0) continue;

        LOG("[net/btl] Injected remote Ally[%u]: species=%u\n", copied, (unsigned)sp);
        copied++;
    }

    if (copied > 0) {
        trim_party_slots_guest(c, ally_party, copied);
        uint64_t local_party = *(const uint64_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_P1);
        uint8_t local_cnt = valid_guest_ptr(local_party)
            ? *(const uint8_t *)(uintptr_t)(local_party + OFF_PARTY_COUNT) : 0u;
        LOG("[net/btl] Independent teams ready: local=%u (ev+0x190 untouched), remote=%u (ev+0x1A0)\n",
            (unsigned)local_cnt, copied);
    }

    // 2. If solo trainer was upgraded to Multi Battle, pad odd team (1->2, 3->4, 5->6) with a
    //    deterministic similar-BST Kanto partner and split even/odd Pokemon across Enemy 1 & Enemy 2.
    if (rule == 1u && multi == 3u && solo_split) {
        uint64_t enemy1_party = *(const uint64_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_ENEMY);
        uint64_t enemy2_party = *(const uint64_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_ENEMY2);
        if (valid_guest_ptr(enemy1_party) && valid_guest_ptr(enemy2_party)) {
            pad_odd_enemy_party_guest(c, enemy1_party, rng_seed, buf_addr);

            uint8_t total_cnt = *(const uint8_t *)(uintptr_t)(enemy1_party + OFF_PARTY_COUNT);
            if (total_cnt > 6u) total_cnt = 6u;
            if (total_cnt >= 2u) {
                uint8_t split_pb7[6][PB7_FULL_SIZE];
                uint32_t valid_n = 0;
                for (uint32_t i = 0; i < (uint32_t)total_cnt; i++) {
                    uint64_t param = party_get_member_guest(c, enemy1_party, i);
                    if (!valid_guest_ptr(param)) continue;
                    uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
                    if (!valid_guest_ptr(core)) continue;
                    memset((void *)(uintptr_t)buf_addr, 0, PB7_FULL_SIZE);
                    c->x[0] = core;
                    c->x[1] = buf_addr;
                    rt_call_original(c, PK_CORE_SERIALIZE);
                    memcpy(split_pb7[valid_n], (const void *)(uintptr_t)buf_addr, PB7_FULL_SIZE);
                    valid_n++;
                }

                uint32_t half = valid_n / 2u;
                if (half > 0u) {
                    // Write even indices (0, 2, 4) into enemy1_party
                    for (uint32_t j = 0; j < half; j++) {
                        uint64_t param = party_get_member_guest(c, enemy1_party, j);
                        if (!valid_guest_ptr(param)) break;
                        uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
                        if (!valid_guest_ptr(core)) break;
                        memcpy((void *)(uintptr_t)buf_addr, split_pb7[j * 2u], PB7_FULL_SIZE);
                        c->x[0] = core;
                        c->x[1] = buf_addr;
                        rt_call_original(c, PK_CORE_DESERIALIZE);
                    }
                    trim_party_slots_guest(c, enemy1_party, half);

                    // Write odd indices (1, 3, 5) into enemy2_party
                    for (uint32_t j = 0; j < half; j++) {
                        uint64_t param = party_get_member_guest(c, enemy2_party, j);
                        if (!valid_guest_ptr(param)) break;
                        uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
                        if (!valid_guest_ptr(core)) break;
                        memcpy((void *)(uintptr_t)buf_addr, split_pb7[j * 2u + 1u], PB7_FULL_SIZE);
                        c->x[0] = core;
                        c->x[1] = buf_addr;
                        rt_call_original(c, PK_CORE_DESERIALIZE);
                    }
                    trim_party_slots_guest(c, enemy2_party, half);

                    LOG("[net/btl] Split solo enemy team (%u total) -> Enemy1=%u, Enemy2=%u\n",
                        valid_n, half, half);
                }
            }
        }
    }

restore:
    memcpy(c->x, save_x, sizeof(save_x));
    memcpy(c->v, save_v, sizeof(save_v));
    c->sp = save_sp;
}

// Configure BattleSetupParam at ev+0xE0 for a symmetric Online PvP Duel (1v1 or 2v2):
// - Host sets myClientID=0 (p1_party->[0], enemy_party->[1]); Client sets myClientID=1 (enemy_party->[0], p1_party->[1]).
// - Forces NO_LOSE_PENALTY/NO_BLACKOUT (0x40), NO_BAG/NO_EXP (0x2000|0x4000), prize money = 0, skip_zenmetsu = 1, reflect_result = 0.
// - Injects peer's 1..6 Pokemon into ev+0x198 and heals BOTH battle parties to 100% HP/PP/status (optional Lv.50 flat).
static void inject_pvp_parties_and_flags(Cpu *c, uint64_t ev) {
    NetPartyData remote;
    bool ready = false;
    bool lv50 = false;
    pthread_mutex_lock(&g_btl_lock);
    if (g_remote_party_ready && g_remote_party.count > 0) {
        remote = g_remote_party;
        ready = true;
    }
    lv50 = g_pvp_battle_lv50;
    pthread_mutex_unlock(&g_btl_lock);

    // Enforce PvP no-penalty / no-blackout / no-bag / no-exp / no-reflect flags
    uint8_t my_cid = net_is_host() ? 0u : 1u;
    *(uint8_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_MYCID) = my_cid;
    *(uint32_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_FLAGS) |= (0x40u | 0x2000u | 0x4000u);
    *(uint8_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_NOMONEY) = 1u;
    *(uint8_t *)(uintptr_t)(ev + 0x736ull) = 1u;  // skip auto Zenmetsu / Pokemon Center warp
    *(uint8_t *)(uintptr_t)(ev + 0x737ull) = 0u;  // skip BattleResultReflectEvent (save party untouched)

    uint64_t p1_party = *(const uint64_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_P1);
    uint64_t enemy_party = *(const uint64_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_ENEMY);
    if (!ready || !valid_guest_ptr(enemy_party)) {
        LOG("[net/pvp] WARN: peer party missing or enemy_party invalid (ready=%u ptr=0x%llx)\n",
            ready ? 1u : 0u, (unsigned long long)enemy_party);
        if (valid_guest_ptr(p1_party)) {
            heal_party_guest(c, p1_party, lv50);
        }
        return;
    }

    uint64_t save_x[32];
    u128 save_v[32];
    memcpy(save_x, c->x, sizeof(save_x));
    memcpy(save_v, c->v, sizeof(save_v));
    uint64_t save_sp = c->sp;
    c->sp = (save_sp - 0x140ull) & ~15ull;
    uint64_t buf_addr = c->sp + 0x10ull;

    uint32_t max_slots = remote.count;
    if (max_slots > 6u) max_slots = 6u;
    uint32_t copied = 0;

    for (uint32_t i = 0; i < max_slots; i++) {
        if (!remote.slots[i].valid) continue;
        uint64_t param = party_get_member_guest(c, enemy_party, copied);
        if (!valid_guest_ptr(param)) break;
        uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
        if (!valid_guest_ptr(core)) break;

        memcpy((void *)(uintptr_t)buf_addr, remote.slots[i].pb7, PB7_FULL_SIZE);
        c->x[0] = core;
        c->x[1] = buf_addr;
        rt_call_original(c, PK_CORE_DESERIALIZE);

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_SPECIES);
        uint16_t sp = (uint16_t)(c->x[0] & 0xFFFFu);
        if (sp == 0u) continue;

        LOG("[net/pvp] Injected opponent[%u]: species=%u\n", copied, (unsigned)sp);
        copied++;
    }

    if (copied > 0u) {
        trim_party_slots_guest(c, enemy_party, copied);
    }

    memcpy(c->x, save_x, sizeof(save_x));
    memcpy(c->v, save_v, sizeof(save_v));
    c->sp = save_sp;

    // Heal BOTH battle parties completely (HP + PP + status) and optionally flatten to Lv.50
    if (valid_guest_ptr(p1_party)) {
        heal_party_guest(c, p1_party, lv50);
    }
    heal_party_guest(c, enemy_party, lv50);

    uint32_t rule = *(const uint32_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_RULE);
    uint8_t local_cnt = valid_guest_ptr(p1_party)
        ? *(const uint8_t *)(uintptr_t)(p1_party + OFF_PARTY_COUNT) : 0u;
    LOG("[net/pvp] PvP Duel ready: rule=%u myClientID=%u lv50=%u local=%u opponent=%u flags=0x%x\n",
        rule, (unsigned)my_cid, lv50 ? 1u : 0u, (unsigned)local_cnt, copied,
        *(const uint32_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_FLAGS));
}

// Restore ONLY the local player's own Pokemon into BattleSetupParam.p1_party (ev + 0x190) at BattleEvent state 5,
// BEFORE state 5 pushes BattleResultReflectEvent (f_7000319b90) which calls save_party->CopyFrom(battle_party).
// Preserves all EXP/levels/HP/moves earned in battle AND any bench Pokemon that didn't fit in the 6-slot co-op party!
static void restore_local_party_after_battle(Cpu *c, uint64_t ev) {
    if (!g_coop_party_merged) return;
    g_coop_party_merged = false;

    uint64_t p1_party = *(const uint64_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_P1);
    if (!valid_guest_ptr(p1_party)) return;

    NetPartyData restored;
    pthread_mutex_lock(&g_btl_lock);
    if (g_local_party_ready && g_local_party.count > 0) {
        restored = g_local_party;
    } else {
        memset(&restored, 0, sizeof(restored));
    }
    pthread_mutex_unlock(&g_btl_lock);

    uint8_t my_owner = net_is_host() ? 0u : 1u;
    uint8_t *lvl_flags = (uint8_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_LVLF);
    uint8_t old_flags[6];
    memcpy(old_flags, lvl_flags, sizeof(old_flags));
    memset(lvl_flags, 0, sizeof(old_flags));

    uint64_t save_x[32];
    memcpy(save_x, c->x, sizeof(save_x));
    uint64_t save_sp = c->sp;
    c->sp = (save_sp - 0x140ull) & ~15ull;
    uint64_t buf_addr = c->sp + 0x10ull;

    // 1. Read back post-battle PB7 state for every merged slot owned by this player
    for (uint32_t j = 0; j < g_coop_slot_count && j < 6u; j++) {
        if (g_coop_slot_owner[j] != my_owner) continue;
        uint32_t orig_idx = g_coop_slot_orig_idx[j];
        if (orig_idx >= 6u) continue;

        uint64_t param = party_get_member_guest(c, p1_party, j);
        if (!valid_guest_ptr(param)) continue;
        uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
        if (!valid_guest_ptr(core)) continue;

        memset((void *)(uintptr_t)buf_addr, 0, PB7_FULL_SIZE);
        c->x[0] = core;
        c->x[1] = buf_addr;
        rt_call_original(c, PK_CORE_SERIALIZE);

        memcpy(restored.slots[orig_idx].pb7, (const void *)(uintptr_t)buf_addr, PB7_FULL_SIZE);
        restored.slots[orig_idx].valid = 1u;
        lvl_flags[orig_idx] = old_flags[j];
        if (orig_idx + 1u > restored.count) restored.count = orig_idx + 1u;
    }

    // 2. Write ONLY the local player's Pokemon back into ev + 0x190
    uint32_t dst_idx = 0;
    for (uint32_t i = 0; i < restored.count && i < 6u; i++) {
        if (!restored.slots[i].valid) continue;
        uint64_t param = party_get_member_guest(c, p1_party, dst_idx);
        if (!valid_guest_ptr(param)) break;
        uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
        if (!valid_guest_ptr(core)) break;

        memcpy((void *)(uintptr_t)buf_addr, restored.slots[i].pb7, PB7_FULL_SIZE);
        c->x[0] = core;
        c->x[1] = buf_addr;
        rt_call_original(c, PK_CORE_DESERIALIZE);

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_SPECIES);
        uint16_t sp = (uint16_t)(c->x[0] & 0xFFFFu);
        if (sp == 0) continue;

        LOG("[net/btl] Restored local party[%u]: species=%u\n", dst_idx, (unsigned)sp);
        dst_idx++;
    }

    // 3. Remove trailing remote Pokemon slots cleanly via PokeParty::RemoveMember (vtable + 0x38)
    uint8_t cur_cnt = *(const uint8_t *)(uintptr_t)(p1_party + OFF_PARTY_COUNT);
    if (cur_cnt > 6u) cur_cnt = 6u;
    while (cur_cnt > dst_idx) {
        party_remove_member_guest(c, p1_party, (uint32_t)(cur_cnt - 1u));
        uint8_t next_cnt = *(const uint8_t *)(uintptr_t)(p1_party + OFF_PARTY_COUNT);
        if (next_cnt >= cur_cnt) break;
        cur_cnt = next_cnt;
    }
    *(uint8_t *)(uintptr_t)(p1_party + OFF_PARTY_COUNT) = (uint8_t)dst_idx;

    LOG("[net/btl] Restored local party after co-op battle: count=%u (merged was %u)\n",
        dst_idx, g_coop_slot_count);

    memcpy(c->x, save_x, sizeof(save_x));
    c->sp = save_sp;
}

static void send_client_battle_accept_guest(Cpu *c, uint64_t field_sys, uint64_t seed) {
    NetBattleAcceptPkt acc;
    memset(&acc, 0, sizeof(acc));
    acc.rng_seed = seed;
    serialize_local_party_guest(c, field_sys, &acc.party);

    pthread_mutex_lock(&g_btl_lock);
    g_local_party = acc.party;
    g_local_party_ready = (acc.party.count > 0);
    pthread_mutex_unlock(&g_btl_lock);

    if (net_send_reliable(PKT_BATTLE_ACCEPT, &acc, sizeof(acc)) == 0) {
        LOG("[net/btl] TX PKT_BATTLE_ACCEPT client_party=%u\n", acc.party.count);
    }
}

// ---- Guest function observers
static void on_battle_start(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t desc_ptr = c->x[2];
    if (!valid_guest_ptr(desc_ptr)) return;

    uint32_t btype = *(const uint32_t *)(uintptr_t)(desc_ptr + 0x00);
    uint32_t tr0 = *(const uint32_t *)(uintptr_t)(desc_ptr + 0x04);
    uint32_t tr1 = *(const uint32_t *)(uintptr_t)(desc_ptr + 0x08);
    uint32_t partner = *(const uint32_t *)(uintptr_t)(desc_ptr + 0x0C);
    uint32_t flags = *(const uint32_t *)(uintptr_t)(desc_ptr + 0x10);

    LOG("[net/btl] BATTLE_START type=%u ally=%u enemy0=%u enemy1=%u flags=%#x\n",
        btype, tr0, tr1, partner, flags);

    if (!net_is_enabled() || !net_is_connected()) return;

    pthread_mutex_lock(&g_btl_lock);
    bool self_launched = g_launching_remote_battle;
    bool peer_had_pending = g_remote_battle_pending;
    uint64_t pending_seed = g_battle_rng_seed;
    uint8_t pending_desc[BTL_DESC_SIZE];
    if (peer_had_pending) {
        g_remote_battle_pending = false;
        memcpy(pending_desc, g_remote_desc, BTL_DESC_SIZE);
    }
    pthread_mutex_unlock(&g_btl_lock);

    if (self_launched) return;

    // If this peer naturally reached BATTLE_START from a synced cutscene while the other peer's
    // PKT_BATTLE_START is already pending, upgrade this local launch into the synced Double Co-op battle directly.
    if (peer_had_pending) {
        memcpy((void *)(uintptr_t)desc_ptr, pending_desc, BTL_DESC_SIZE);
        uint64_t field_sys = net_overworld_field_sys();
        send_client_battle_accept_guest(c, field_sys, pending_seed);

        pthread_mutex_lock(&g_btl_lock);
        g_in_coop_battle = true;
        g_coop_rule = 0;
        g_coop_multi = 0;
        g_coop_party_merged = false;
        g_launched_via_field_update = false;
        g_last_btl_state = ~0u;
    g_need_fadein_ev = 0;
        reset_turn_sync_locked();
        pthread_mutex_unlock(&g_btl_lock);

        LOG("[net/btl] %s joined synced Double Co-op battle from cutscene\n",
            net_is_host() ? "Host" : "Client");
        return;
    }

    // Save original TrainerBattleDesc before upgrading so timeout fallback restores it cleanly
    uint8_t orig_desc[BTL_DESC_SIZE];
    memcpy(orig_desc, (const void *)(uintptr_t)desc_ptr, BTL_DESC_SIZE);

    // Either Host or Client can initiate a synced Multi Co-op trainer battle whenever connected
    // (even if the other player is on a different map/route — the peer is pulled into the trainer battle!).
    // All trainer battles are upgraded to native Multi Battle (btype=1, ally!=0, enemy1!=0 -> rule=1, multi=3)
    // so BOTH Host (clientID=0) and Client (clientID=2) have completely independent 1..6 Pokemon parties!
    bool solo_split = false;
    if ((btype == 0u || btype == 3u) && tr0 == 0u && partner == 0u) {
        // Single enemy trainer -> native Multi Battle (ally=tr1, enemy0=tr1, enemy1=tr1) with team splitting
        *(uint32_t *)(uintptr_t)(desc_ptr + 0x00) = 1u;
        *(uint32_t *)(uintptr_t)(desc_ptr + 0x04) = tr1;
        *(uint32_t *)(uintptr_t)(desc_ptr + 0x0C) = tr1;
        solo_split = true;
        LOG("[net/btl] Upgraded solo trainer battle (btype=%u) to native 2v2 Multi Co-op (enemy0=%u, split=1)\n",
            btype, tr1);
    } else if (btype == 1u && tr0 == 0u && partner != 0u) {
        // 1v2 trainer battle -> native Multi Battle (ally=tr1, enemy0=tr1, enemy1=partner)
        *(uint32_t *)(uintptr_t)(desc_ptr + 0x04) = tr1;
        solo_split = false;
        LOG("[net/btl] Upgraded 1v2 trainer battle to native 2v2 Multi Co-op (enemy0=%u, enemy1=%u)\n",
            tr1, partner);
    } else if (tr0 != 0u && partner == 0u) {
        // Story battle with NPC ally vs solo enemy -> ensure enemy1 is allocated for Multi Battle
        *(uint32_t *)(uintptr_t)(desc_ptr + 0x00) = 1u;
        *(uint32_t *)(uintptr_t)(desc_ptr + 0x0C) = tr1;
        solo_split = true;
        LOG("[net/btl] Upgraded NPC-ally trainer battle to native 2v2 Multi Co-op (enemy0=%u, split=1)\n", tr1);
    }

    NetBattleStartPkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    memcpy(pkt.desc, (const void *)(uintptr_t)desc_ptr, BTL_DESC_SIZE);
    pkt.rng_seed = plat_now_ns() ^ 0x5A5A3C3C96961234ull;

    uint64_t field_sys = net_overworld_field_sys();
    serialize_local_party_guest(c, field_sys, &pkt.party);
    if (solo_split) {
        pkt.party.reserved |= NET_BTL_FLAG_SOLO_SPLIT;
    }

    pthread_mutex_lock(&g_btl_lock);
    memcpy(g_orig_desc, orig_desc, BTL_DESC_SIZE);
    g_orig_desc_valid = true;
    g_battle_wait_start_ns = plat_now_ns();
    g_in_coop_battle = true;
    g_coop_rule = 0;
    g_coop_multi = 0;
    g_coop_party_merged = false;
    g_launched_via_field_update = false;
    g_local_party = pkt.party;
    g_local_party_ready = (pkt.party.count > 0);
    g_last_btl_state = ~0u;
    g_need_fadein_ev = 0;
    reset_turn_sync_locked();
    if (g_remote_battle_pending) {
        // Peer's PKT_BATTLE_START arrived on the network thread while we were serializing our party!
        // Keep g_remote_party & g_remote_party_ready=true, clear g_remote_battle_pending,
        // and let Host ALWAYS win the rng_seed & solo_split tie-break.
        g_remote_battle_pending = false;
        if (net_is_host()) {
            g_battle_rng_seed = pkt.rng_seed;
            g_coop_solo_split = solo_split;
        } else {
            pkt.rng_seed = g_battle_rng_seed;
            if (g_coop_solo_split) pkt.party.reserved |= NET_BTL_FLAG_SOLO_SPLIT;
            else pkt.party.reserved &= ~NET_BTL_FLAG_SOLO_SPLIT;
        }
        LOG("[net/btl] Mid-serialize simultaneous PKT_BATTLE_START resolved (%s using Host seed=0x%016llx, peer_party=%u)\n",
            net_is_host() ? "Host" : "Client", (unsigned long long)g_battle_rng_seed, g_remote_party.count);
    } else {
        g_battle_rng_seed = pkt.rng_seed;
        g_coop_solo_split = solo_split;
        g_remote_party_ready = false;
    }
    pthread_mutex_unlock(&g_btl_lock);

    if (net_send_reliable(PKT_BATTLE_START, &pkt, sizeof(pkt)) == 0) {
        LOG("[net/btl] %s TX PKT_BATTLE_START enemy0=%u split=%u seed=0x%016llx party=%u\n",
            net_is_host() ? "Host" : "Client",
            tr1, solo_split ? 1u : 0u, (unsigned long long)pkt.rng_seed, pkt.party.count);
    }
}

static int on_battle_event_update_hook(Cpu *c, uint64_t addr) {
    uint64_t ev = c->x[0];
    if (!valid_guest_ptr(ev)) return 0;

    // Only manage trainer battles (ev + 0xD0 == 1). Wild battles (ev + 0xD0 == 2) are 100% local & independent!
    uint32_t kind = *(const uint32_t *)(uintptr_t)(ev + OFF_BTLEV_KIND);
    if (kind != 1u) return 0;

    // Legacy P2 pad mirroring (only needed in multi_mode != 3; native Multi Battle uses Pad 0 on both PCs).
    if (g_in_coop_battle && g_coop_multi != 3u && !net_is_host()) {
        uint64_t got = *(const uint64_t *)(uintptr_t)GOT_INPUT_MGR;
        if (valid_guest_ptr(got)) {
            uint64_t mgr = *(const uint64_t *)(uintptr_t)got;
            if (valid_guest_ptr(mgr)) {
                memcpy((void *)(uintptr_t)(mgr + 0xF0ull + 0x38ull),
                       (const void *)(uintptr_t)(mgr + 0x70ull + 0x38ull),
                       0x40u);
            }
        }
    }

    uint32_t st = *(const uint32_t *)(uintptr_t)(ev + 0x68);
    if (st != g_last_btl_state) {
        g_last_btl_state = st;
        if (st == 7u) {
            uint32_t res = 0xFFFFFFFFu;
            uint64_t h720 = *(const uint64_t *)(uintptr_t)(ev + 0x720ull);
            if (valid_guest_ptr(h720)) {
                uint64_t sp = *(const uint64_t *)(uintptr_t)(h720 + 0x68ull);
                if (valid_guest_ptr(sp)) {
                    res = *(const uint32_t *)(uintptr_t)(sp + 0x508ull);
                }
            }
            uint8_t f574 = *(const uint8_t *)(uintptr_t)(ev + 0x574ull);
            uint8_t skip_zm = *(const uint8_t *)(uintptr_t)(ev + 0x736ull);
            LOG("[net/btl] BattleEvent state -> 7 (result=%u ev574=0x%02x skip_zenmetsu=%u)\n",
                res, (unsigned)f574, (unsigned)skip_zm);
        } else {
            LOG("[net/btl] BattleEvent state -> %u\n", st);
        }
        if (st == 5u) {
            if (g_in_pvp_battle) {
                // Double-enforce no-blackout / no-reflect flags so player stays in place with healed Pokemon
                *(uint32_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_FLAGS) |= 0x40u;
                *(uint8_t *)(uintptr_t)(ev + 0x736ull) = 1u;
                *(uint8_t *)(uintptr_t)(ev + 0x737ull) = 0u;

                uint32_t res = *(const uint32_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_RESULT);
                uint64_t h720 = *(const uint64_t *)(uintptr_t)(ev + 0x720ull);
                if (valid_guest_ptr(h720)) {
                    uint64_t sp_ptr = *(const uint64_t *)(uintptr_t)(h720 + 0x68ull);
                    if (valid_guest_ptr(sp_ptr)) {
                        res = *(const uint32_t *)(uintptr_t)(sp_ptr + 0x508ull);
                    }
                }
                LOG("[net/pvp] PvP Duel finished at state 5 (result=%u) -> staying in place & healing save party\n", res);

                uint64_t field_sys = net_overworld_field_sys();
                if (valid_guest_ptr(field_sys)) {
                    heal_local_save_party_guest(c, field_sys);
                }

                pthread_mutex_lock(&g_btl_lock);
                g_need_fadein_ev = ev;
                g_in_pvp_battle = false;
                g_pvp_post_heal_pending = true;
                g_launched_via_field_update = false;
                g_pvp_local_ready = false;
                g_pvp_peer_ready = false;
                g_pvp_need_refresh = true;
                g_pvp_need_send_state = true;
                if (res == 1u) {
                    pvp_set_status_locked(false, true, "\xC2\xA1Victoria en el duelo! Tus Pok\xC3\xA9mon han sido curados.");
                } else if (res == 2u) {
                    pvp_set_status_locked(false, true, "Has perdido el duelo. Sigues en el mismo lugar con tus Pok\xC3\xA9mon curados.");
                } else {
                    pvp_set_status_locked(false, true, "Duelo finalizado. Tus Pok\xC3\xA9mon han sido curados.");
                }
                reset_turn_sync_locked();
                pthread_mutex_unlock(&g_btl_lock);
            } else {
                // In native Multi Battle (multi == 3), ev+0x190 already holds ONLY local player's 1..6 Pokemon,
                // so f_7000a52cc0 -> f_7000319b90 saves it natively! (restore_local_party_after_battle is a no-op.)
                restore_local_party_after_battle(c, ev);

                if (g_in_coop_battle && net_is_connected()) {
                    NetBattleReplyPkt end_pkt;
                    memset(&end_pkt, 0, sizeof(end_pkt));
                    end_pkt.req_type = BTL_REQ_PEER_ENDED;
                    end_pkt.sender_cid = net_is_host() ? 0u : 2u;
                    net_send_reliable(PKT_BATTLE_ACTION, &end_pkt, sizeof(end_pkt));
                    LOG("[net/btl] %s TX PEER_ENDED at state 5\n", net_is_host() ? "Host" : "Client");
                }

                pthread_mutex_lock(&g_btl_lock);
                if (g_launched_via_field_update) {
                    g_need_fadein_ev = ev;
                }
                g_in_coop_battle = false;
                g_coop_rule = 0;
                g_coop_multi = 0;
                g_coop_solo_split = false;
                g_orig_desc_valid = false;
                g_launched_via_field_update = false;
                reset_turn_sync_locked();
                pthread_mutex_unlock(&g_btl_lock);
            }
        } else if (st == 12u && ev == g_need_fadein_ev) {
            g_need_fadein_ev = 0;
        }
    }

    if (st == 8u && ev == g_need_fadein_ev) {
        uint8_t do_resume = *(const uint8_t *)(uintptr_t)(ev + 0x739ull);
        uint8_t do_fadein = *(const uint8_t *)(uintptr_t)(ev + 0x735ull);
        g_need_fadein_ev = 0;
        if (do_resume && do_fadein) {
            rt_call_original(c, addr);
            // Fix Game Freak's State 8 fallthrough bug (L_700028bfb4 -> L_700028bfc0):
            // State 8 pushes FieldResumeEvent (fadeMode=2, skips fade-in) and increments state 8 -> 9,
            // then falls through and overwrites state with 12 (DONE), leaving the fade screen black.
            // Restoring state = 9 lets BattleEvent run State 9 (f_700011ecb0 fade-in) -> State 10 -> State 12.
            if (*(const uint32_t *)(uintptr_t)(ev + 0x68ull) == 12u) {
                *(uint32_t *)(uintptr_t)(ev + 0x68ull) = 9u;
                LOG("[net/btl] BattleEvent state 8 -> fixed fallthrough (12 -> 9) for native overworld fade-in\n");
            }
            return 1;
        }
    }

    if (st == 0u && g_in_pvp_battle) {
        pthread_mutex_lock(&g_btl_lock);
        bool ready = g_remote_party_ready;
        uint64_t wait_start = g_battle_wait_start_ns;
        pthread_mutex_unlock(&g_btl_lock);

        if (!ready && wait_start && (plat_now_ns() - wait_start) < 30000000000ull) {
            c->x[0] = 0;
            return 1;
        }

        // PvP lifecycle flags: clean field unload/resume at exact same spot, NO Zenmetsu, NO save reflect
        *(uint8_t *)(uintptr_t)(ev + 0x734ull) = 1u;
        *(uint8_t *)(uintptr_t)(ev + 0x735ull) = 1u;
        *(uint8_t *)(uintptr_t)(ev + 0x736ull) = 1u;
        *(uint8_t *)(uintptr_t)(ev + 0x737ull) = 0u;
        *(uint8_t *)(uintptr_t)(ev + 0x738ull) = 1u;
        *(uint8_t *)(uintptr_t)(ev + 0x739ull) = 1u;
        *(uint8_t *)(uintptr_t)(ev + 0x73Aull) = 1u;
        *(uint8_t *)(uintptr_t)(ev + 0x73Bull) = 1u;

        rt_call_original(c, addr);
        if (!ready) {
            LOG("[net/pvp] WARN: peer party timeout during PvP setup; enforcing no-penalty flags\n");
            *(uint32_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_FLAGS) |= (0x40u | 0x2000u | 0x4000u);
            *(uint8_t *)(uintptr_t)(ev + OFF_BTLEV_SETUP_NOMONEY) = 1u;
            *(uint8_t *)(uintptr_t)(ev + 0x736ull) = 1u;
            *(uint8_t *)(uintptr_t)(ev + 0x737ull) = 0u;
            return 1;
        }

        inject_pvp_parties_and_flags(c, ev);
        return 1;
    }

    if (st == 0u && g_in_coop_battle) {
        pthread_mutex_lock(&g_btl_lock);
        bool ready = g_remote_party_ready;
        uint64_t wait_start = g_battle_wait_start_ns;
        bool from_field = g_launched_via_field_update;
        bool has_orig = g_orig_desc_valid;
        uint8_t orig_copy[BTL_DESC_SIZE];
        if (has_orig) memcpy(orig_copy, g_orig_desc, BTL_DESC_SIZE);
        pthread_mutex_unlock(&g_btl_lock);

        if (!ready && wait_start && (plat_now_ns() - wait_start) < 60000000000ull) {
            c->x[0] = 0;
            return 1;
        }

        if (!ready) {
            // Peer did not reply within timeout: restore original TrainerBattleDesc cleanly!
            if (has_orig) {
                memcpy((void *)(uintptr_t)(ev + 0x88ull), orig_copy, BTL_DESC_SIZE);
            }
            LOG("[net/btl] WARN: peer party timeout, falling back to solo battle\n");
            pthread_mutex_lock(&g_btl_lock);
            g_in_coop_battle = false;
            g_coop_rule = 0;
            g_coop_multi = 0;
            g_coop_solo_split = false;
            g_orig_desc_valid = false;
            g_launched_via_field_update = false;
            pthread_mutex_unlock(&g_btl_lock);
            return 0;
        }

        // If launched directly from net_battle_on_field_update (Client/remote peer with NO AMX script),
        // DO NOT copy AMX f_700017e120's skip_zenmetsu=1 flag!
        // On Host, the AMX script resumes after BattleEvent, reads GET_BATTLE_RESULT, and calls START_ZENMETSU_EVENT
        // on loss. On Client there is no AMX script, so BattleEvent MUST keep ev+0x736=0 (auto State 11 ZenmetsuEvent
        // -> Pokemon Center warp + party heal + SE restore + fade-in) and ev+0x738/0x739=1 (unload/resume field).
        if (from_field) {
            uint32_t flags = *(const uint32_t *)(uintptr_t)(ev + 0x88 + 0x10);
            *(uint8_t *)(uintptr_t)(ev + 0x734ull) = 1u;
            *(uint8_t *)(uintptr_t)(ev + 0x735ull) = 1u;
            *(uint8_t *)(uintptr_t)(ev + 0x736ull) = 0u;
            *(uint8_t *)(uintptr_t)(ev + 0x738ull) = 1u;
            *(uint8_t *)(uintptr_t)(ev + 0x739ull) = 1u;
            *(uint8_t *)(uintptr_t)(ev + 0x73Aull) = (flags & 0x80u) ? 0u : 1u;
            *(uint8_t *)(uintptr_t)(ev + 0x73Bull) = (flags & 0x100u) ? 0u : 1u;
        }

        // Run state 0 (f_700028c390 builds BattleSetupParam at ev+0xE0), then inject remote Ally party.
        rt_call_original(c, addr);
        inject_remote_ally_party(c, ev);
        return 1;
    }
    return 0;
}

static void on_bpp_setup_pre(Cpu *c, uint64_t addr) {
    (void)addr;
    t_bpp_obj = c->x[0];
    t_bpp_id = valid_guest_ptr(c->x[1]) ? *(const uint8_t *)(uintptr_t)(c->x[1] + 0x30) : 0xFFu;
}

static void on_bpp_setup_post(Cpu *c, uint64_t addr) {
    (void)c;
    (void)addr;
    uint64_t b = t_bpp_obj;
    uint8_t id = t_bpp_id;
    t_bpp_obj = 0;
    if (!valid_guest_ptr(b)) return;

    uint16_t species = *(const uint16_t *)(uintptr_t)(b + 0x78);
    uint16_t max_hp = *(const uint16_t *)(uintptr_t)(b + 0x7C);
    uint16_t hp = *(const uint16_t *)(uintptr_t)(b + 0x7E);
    LOG("[net/btl] BTL_POKEPARAM::Setup id=%u species=%u hp=%u/%u\n",
        (unsigned)id, (unsigned)species, (unsigned)hp, (unsigned)max_hp);
}

static void on_cmd_decide(Cpu *c, uint64_t addr) {
    (void)addr;
    LOG("[net/btl] CMD_DECIDE x0=0x%llx x1=0x%llx x2=0x%llx x3=0x%llx\n",
        (unsigned long long)c->x[0], (unsigned long long)c->x[1],
        (unsigned long long)c->x[2], (unsigned long long)c->x[3]);
}

// In co-op Double Battles and Online PvP Duels, send starters out from Poke Balls instead of dereferencing
// field shoulder-jump models (avoids null pointer crash in f_7000a9ddc0 on Client, Ally & Opponent).
static int on_is_starter(Cpu *c, uint64_t addr) {
    (void)addr;
    if (g_in_coop_battle || g_in_pvp_battle) {
        c->x[0] = 0;
        return 1;
    }
    return 0;
}

// Starter forms (Pikachu form 8 / Eevee form 1) have no standalone battle model; use form 0 (same fix as wildbattle.c).
static int on_battle_model_poke(Cpu *c, uint64_t addr) {
    (void)addr;
    if ((!g_in_coop_battle && !g_in_pvp_battle) || !valid_guest_ptr(c->x[2])) return 0;
    uint32_t sp = *(const uint32_t *)(uintptr_t)(c->x[2] + 0);
    uint8_t form = *(const uint8_t *)(uintptr_t)(c->x[2] + 4);
    if (!((sp == 25u && form == 8u) || (sp == 133u && form == 1u))) return 0;
    static uint8_t desc[0x20] __attribute__((aligned(16)));
    memcpy(desc, (const void *)(uintptr_t)c->x[2], 0x14);
    desc[4] = 0;
    c->x[2] = (uint64_t)(uintptr_t)desc;
    return 0;
}

static int on_battle_model_joint(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t m = c->x[0];
    if ((!g_in_coop_battle && !g_in_pvp_battle) || !valid_guest_ptr(m)) return 0;
    uint8_t flag = *(const uint8_t *)(uintptr_t)(m + 0x192);
    uint64_t k1 = *(const uint64_t *)(uintptr_t)(m + 0x1e8);
    uint64_t k0 = *(const uint64_t *)(uintptr_t)(m + 0x1e0);
    if ((flag && k1) || k0) return 0;
    c->x[0] = 0;
    return 1;
}

// Legacy P2 pad redirection (only needed in multi_mode != 3; native Multi Battle uses Pad 0 on both PCs).
static int on_input_get_pad(Cpu *c, uint64_t addr) {
    (void)addr;
    if (g_in_coop_battle && g_coop_multi != 3u && !net_is_host() && (uint32_t)c->x[1] == 1u) {
        c->x[1] = 0u;
    }
    return 0;
}

// Seed all BtlRandom (xoroshiro128+) instances deterministically from g_battle_rng_seed during co-op & PvP battles
// so damage rolls, accuracy, crits, speed ties, and enemy trainer AI decisions are 100% identical on both PCs.
static int on_btl_rng_init(Cpu *c, uint64_t addr) {
    (void)addr;
    if ((!g_in_coop_battle && !g_in_pvp_battle) || g_battle_rng_seed == 0) return 0;

    uint64_t rng_obj = c->x[0];
    uint32_t seq = g_rng_init_seq++;
    uint64_t seed = g_battle_rng_seed ^ ((uint64_t)seq * 0x9E3779B97F4A7C15ull);
    if (seed == 0) seed = 0x5A5A3C3C96961234ull;

    LOG("[net/btl] BtlRandom::Initialize[%u] -> deterministic seed=0x%016llx\n",
        seq, (unsigned long long)seed);

    c->x[0] = rng_obj;
    c->x[1] = seed;
    rt_call_original(c, PK_BTL_RNG_SEED);
    return 1;
}

// Block enemy AI friendly-fire in upgraded 2v2 Multi / Double Co-op battles:
// Trainers originally designed for 1v1 can pick their own ally (pos 1 or pos 3) as the target in 2v2.
// Redirect deterministically to Host (pos 0) or Client (pos 2) so both PCs stay 100% in sync.
static void on_ai_decide_to_action(Cpu *c, uint64_t addr) {
    (void)addr;
    if (!g_in_coop_battle || g_coop_rule != 1u || (g_coop_multi != 0u && g_coop_multi != 3u)) return;

    uint64_t client = c->x[0];
    uint64_t dec = c->x[6];
    if (!valid_guest_ptr(client) || !valid_guest_ptr(dec)) return;

    uint8_t client_id = *(const uint8_t *)(uintptr_t)(client + 0x1FA);
    if (g_coop_multi == 3u) {
        if (client_id != 1u && client_id != 3u) return;  // enemy trainers are client 1 & client 3
    } else {
        if (client_id != 1u) return;
    }

    uint32_t kind = *(const uint32_t *)(uintptr_t)(dec + 0x00);
    if (kind != 0u) return;  // 0 = Fight

    uint8_t pos_idx = *(const uint8_t *)(uintptr_t)(client + 0x270);
    uint8_t move_slot = *(const uint8_t *)(uintptr_t)(dec + 0x04);
    uint8_t tgt = *(const uint8_t *)(uintptr_t)(dec + 0x06);
    uint8_t ally_pos = (g_coop_multi == 3u)
        ? ((client_id == 1u) ? 3u : 1u)
        : ((pos_idx == 0u) ? 3u : 1u);

    if (tgt == ally_pos) {
        uint8_t new_tgt = ((g_ai_redirect_seq++ & 1u) == 0u) ? 0u : 2u;
        *(uint8_t *)(uintptr_t)(dec + 0x06) = new_tgt;
        LOG("[net/btl] AI friendly-fire blocked (cid=%u posIdx=%u moveSlot=%u): tgt %u -> %u\n",
            (unsigned)client_id, (unsigned)pos_idx, (unsigned)move_slot, (unsigned)tgt, (unsigned)new_tgt);
    }
}

// Legacy BattleView::IsMultiBattle override (only used in multi_mode == 0; native Multi Battle returns 1 natively).
static int on_battle_view_is_multi(Cpu *c, uint64_t addr) {
    (void)addr;
    if (g_in_coop_battle && g_coop_rule == 1u && g_coop_multi == 0u && c->x[30] == 0x7000a7a5b0ull) {
        LOG("[net/btl] BattleView::IsMultiBattle (LR=0x7000a7a5b0) -> 1 (enabling J2 trainer slot 2)\n");
        c->x[0] = 1u;
        return 1;
    }
    return 0;
}

// In native Multi Battle (multi == 3), returning rule=3 ONLY at TrainerModel::Load's two J2 checks
// (LR=0x7000a9920c motion table & LR=0x7000a99350 3D character model) renders the remote co-op partner
// (view_slot == 2 on BOTH Host & Client) as the Support Trainer (J2 boy/girl) instead of a placeholder NPC!
static int on_battle_view_get_rule(Cpu *c, uint64_t addr) {
    (void)addr;
    if (!g_in_coop_battle || g_coop_rule != 1u) return 0;

    uint64_t lr = c->x[30];
    if (g_coop_multi == 3u) {
        // On Host (myClientID == 0), view_slot 2 is the remote ally (MyStatus == NULL), so return
        // rule=3 at TrainerModel::Load's two J2 checks to render the Support Trainer model.
        // On Client (myClientID == 2), view_slot 2 is Client themselves (valid MyStatus) and
        // view_slot 0 is Host (cloned valid MyStatus), so keep native rule=1 -> full Player models!
        if (net_is_host() && (lr == 0x7000a9920cull || lr == 0x7000a99350ull)) {
            LOG("[net/btl] Multi BattleView::GetRule (LR=0x%llx) -> 3 (J2 Support Trainer model)\n",
                (unsigned long long)lr);
            c->x[0] = 3u;
            return 1;
        }
        return 0;
    }

    if (g_coop_multi == 0u) {
        if (lr == 0x7000a7a8ccull || lr == 0x7000a9920cull || lr == 0x7000a99350ull ||
            lr == 0x7000a6eaf4ull || lr == 0x7000a888b0ull ||
            lr == 0x7000aeb944ull || lr == 0x7000aee05cull || lr == 0x7000aee0e0ull) {
            c->x[0] = 3u;
            return 1;
        }
    }
    return 0;
}

// In Online PvP Duels on Client (myClientID == 1, is_comm == 0), TrainerModel::Load (LR=0x7000a991b0) and
// TrainerModel::GetClientID (LR=0x7000a999d0) check BattleView::GetCommMode (vtable+0x700) before calling
// vtable+0x770 (ViewPosToBtlPos) to flip view_slot 0 <-> 1. Returning 1 at those two TrainerModel call sites
// ensures Client renders Client's own avatar at the bottom (slot 0 -> clientID 1) and Host at the top (slot 1 -> clientID 0).
static int on_battle_view_get_comm(Cpu *c, uint64_t addr) {
    (void)addr;
    if (g_in_pvp_battle && !net_is_host()) {
        uint64_t lr = c->x[30];
        if (lr == 0x7000a991b0ull || lr == 0x7000a999d0ull) {
            c->x[0] = 1u;
            return 1;
        }
    }
    return 0;
}

// ---- Online PvP Duel (1v1 / 2v2 Trainer Battle) Trainer Info Setup ----
// Normal 1v1/2v2 trainer battle init (f_70009d4760) calls BTL_MAIN::InitTrainers (f_70009d4d70) instead of
// Multi Battle's f_70009d66d0. Natively, InitTrainers puts local player MyStatus in BTL_TRAINER_INFO[0] (+0x208)
// and NPC Trainer 1 (with my_status == NULL!) in BTL_TRAINER_INFO[1] (+0x248).
// On Client (myClientID == 1), f_70009d5ea0 immediately reads BTL_TRAINER_INFO[myClientID].my_status (+0x00)
// and dereferences NULL+0xC5 in f_70001c9ea0 unless slot 1 holds a valid MyStatus!
// Fix: wrap InitTrainers; after it runs, swap slot 0 <-> slot 1 on Client, populate the opponent slot with the
// remote player's real MyStatus via PK_BTL_INIT_TR_MYSTATUS (f_70009d5130), and release/clear residual NPC
// trainer class StrBuf* at opp_slot + 0x10.
static void setup_pvp_trainer_info_guest(Cpu *c, uint64_t btl_main) {
    uint8_t *slot0 = (uint8_t *)(uintptr_t)(btl_main + 0x208ull);
    uint8_t *slot1 = (uint8_t *)(uintptr_t)(btl_main + 0x248ull);
    if (!net_is_host()) {
        uint8_t tmp[0x40];
        memcpy(tmp, slot0, 0x40u);
        memcpy(slot0, slot1, 0x40u);
        memcpy(slot1, tmp, 0x40u);
    }

    uint64_t allocator = *(const uint64_t *)(uintptr_t)(btl_main + 0x60ull);
    uint64_t local_ms = *(const uint64_t *)(uintptr_t)(btl_main + 0x128ull);
    if (!valid_guest_ptr(local_ms)) {
        local_ms = *(const uint64_t *)(net_is_host() ? (slot0 + 0x00u) : (slot1 + 0x00u));
    }

    uint8_t peer_ms[MYSTATUS_DATA_SIZE];
    bool has_peer_ms = false;
    pthread_mutex_lock(&g_btl_lock);
    if (g_pvp_peer_mystatus_valid) {
        memcpy(peer_ms, g_pvp_peer_mystatus, MYSTATUS_DATA_SIZE);
        has_peer_ms = true;
    }
    pthread_mutex_unlock(&g_btl_lock);

    if (!valid_guest_ptr(allocator) || (!has_peer_ms && !valid_guest_ptr(local_ms))) {
        LOG("[net/pvp] WARN: cannot populate opponent BTL_TRAINER_INFO (alloc=0x%llx local_ms=0x%llx has_peer=%d)\n",
            (unsigned long long)allocator, (unsigned long long)local_ms, has_peer_ms ? 1 : 0);
        return;
    }

    uint64_t save_x[32];
    __uint128_t save_v[32];
    memcpy(save_x, c->x, sizeof(save_x));
    memcpy(save_v, c->v, sizeof(save_v));
    uint64_t save_sp = c->sp;

    // Temporary stack MyStatus stub (f_70009d5130 only copies src+0x58..+0x1BF via MyStatus::CopyFrom)
    c->sp = (save_sp - 0x200ull) & ~15ull;
    uint64_t ms_slot = c->sp;
    uint64_t src_ms = local_ms;
    if (has_peer_ms) {
        uint64_t fake_ms = c->sp + 0x20ull;
        memset((void *)(uintptr_t)fake_ms, 0, 0x1C8u);
        memcpy((void *)(uintptr_t)(fake_ms + MYSTATUS_DATA_OFF), peer_ms, MYSTATUS_DATA_SIZE);
        src_ms = fake_ms;
    }
    *(uint64_t *)(uintptr_t)ms_slot = src_ms;

    uint64_t opp_slot_addr = net_is_host() ? (btl_main + 0x248ull) : (btl_main + 0x208ull);
    c->x[0] = btl_main;
    c->x[1] = opp_slot_addr;
    c->x[2] = allocator;
    c->x[3] = ms_slot;
    rt_call_original(c, PK_BTL_INIT_TR_MYSTATUS);

    // Release residual NPC Trainer Class StrBuf* at opp_slot + 0x10 (f_70009d5260 sets it; f_70009db910 does not clear it)
    uint64_t cls_str = *(const uint64_t *)(uintptr_t)(opp_slot_addr + 0x10ull);
    if (valid_guest_ptr(cls_str)) {
        *(uint64_t *)(uintptr_t)(opp_slot_addr + 0x10ull) = 0ull;
        uint64_t vtbl = *(const uint64_t *)(uintptr_t)(cls_str + 72ull);
        if (valid_guest_ptr(vtbl)) {
            uint64_t rel_fn = *(const uint64_t *)(uintptr_t)(vtbl + 0x18ull);
            if (rel_fn) {
                c->x[0] = cls_str + 72ull;
                rt_call_original(c, rel_fn);
            }
        }
    }

    memcpy(c->x, save_x, sizeof(save_x));
    memcpy(c->v, save_v, sizeof(save_v));
    c->sp = save_sp;
    LOG("[net/pvp] %s InitTrainers: populated opponent BTL_TRAINER_INFO[%u] with %s MyStatus (local slot=%u ms=0x%llx)\n",
        net_is_host() ? "Host" : "Client",
        net_is_host() ? 1u : 0u,
        has_peer_ms ? "peer" : "fallback",
        net_is_host() ? 0u : 1u,
        (unsigned long long)*(const uint64_t *)(net_is_host() ? (slot0 + 0x00u) : (slot1 + 0x00u)));
}

static int on_btl_init_trainers(Cpu *c, uint64_t addr) {
    uint64_t btl_main = c->x[0];
    rt_call_original(c, addr);
    if (g_in_pvp_battle && valid_guest_ptr(btl_main)) {
        setup_pvp_trainer_info_guest(c, btl_main);
    }
    return 1;
}

// ---- Native Multi Battle (rule=1, multi=3) Hooks: Independent 6-Pokemon Parties ----

// 1. BTL_MAIN::InitPokeCons (f_70009d66d0) pre-observer:
//    Offline story battles populate BTL_TRAINER_INFO[0..3] (0x40 bytes each at btl_main + 0x208, +0x248, +0x288, +0x2C8)
//    via f_70009d6490 (putting Player MyStatus in slot 0 and Ally NPC with MyStatus=NULL in slot 2), then call
//    f_70009d66d0 ONCE before f_70009d6710 (f_70009d5d60) and f_70009d67d0 (f_70009d5ea0) read BTL_TRAINER_INFO.
//    - On Host (myClientID == 0): slot 0 keeps Host's MyStatus; slot 2 gets opposite-gender Support Trainer tr_type
//      (0x20/0x21) and TrainerModel::Load renders view_slot 2 via J2 Support Trainer (f_7000afcb80).
//    - On Client (myClientID == 2): swap slot 0 <-> slot 2 so BTL_TRAINER_INFO[2] holds Client's valid MyStatus,
//      AND populate BTL_TRAINER_INFO[0] (Host's left slot) with a freshly cloned MyStatus via f_70009d5130 so
//      TrainerModel::Load (which takes L_7000a9944c for view_slot != 2) loads a valid 3D Player model instead of
//      falling into the NPC loader (L_7000a995e8 -> NULL -> crash at f_70005ece90+26).
static void on_btl_init_pokecon(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t btl_main = c->x[0];
    if (!valid_guest_ptr(btl_main)) return;
    if (!g_in_coop_battle || g_coop_multi != 3u) return;

    uint8_t *slot0 = (uint8_t *)(uintptr_t)(btl_main + 0x208ull);
    uint8_t *slot2 = (uint8_t *)(uintptr_t)(btl_main + 0x288ull);
    if (net_is_host()) {
        uint16_t my_tr_type = *(const uint16_t *)(slot0 + 0x2Au);
        uint16_t ally_tr_type = (my_tr_type == 0x21u) ? 0x20u : 0x21u;
        *(uint16_t *)(slot2 + 0x2Au) = ally_tr_type;
        return;
    }

    uint8_t tmp[0x40];
    memcpy(tmp, slot0, 0x40u);
    memcpy(slot0, slot2, 0x40u);
    memcpy(slot2, tmp, 0x40u);

    uint64_t allocator = *(const uint64_t *)(uintptr_t)(btl_main + 0x60ull);
    uint64_t my_status = *(const uint64_t *)(uintptr_t)(btl_main + 0x128ull);
    if (!valid_guest_ptr(my_status)) {
        my_status = *(const uint64_t *)(slot2 + 0x00u);
    }

    if (valid_guest_ptr(allocator) && valid_guest_ptr(my_status)) {
        uint64_t save_x[32];
        memcpy(save_x, c->x, sizeof(save_x));
        uint64_t save_sp = c->sp;

        c->sp = (save_sp - 0x20ull) & ~15ull;
        uint64_t ms_slot = c->sp;
        *(uint64_t *)(uintptr_t)ms_slot = my_status;

        c->x[0] = btl_main;
        c->x[1] = btl_main + 0x208ull;  // slot0 (Host's left slot on Client)
        c->x[2] = allocator;
        c->x[3] = ms_slot;
        rt_call_original(c, PK_BTL_INIT_TR_MYSTATUS);

        memcpy(c->x, save_x, sizeof(save_x));
        c->sp = save_sp;
        LOG("[net/btl] Client swapped BTL_TRAINER_INFO[0] <-> [2] and cloned valid MyStatus into slot 0\n");
    } else {
        LOG("[net/btl] WARN: Client swapped BTL_TRAINER_INFO[0] <-> [2], but could not clone MyStatus (alloc=0x%llx ms=0x%llx)\n",
            (unsigned long long)allocator, (unsigned long long)my_status);
    }
}

// 2. BtlUtil::IsAIClient (f_7000a54cf0):
//    Signature: IsAIClient(x0=rule, x1=is_comm, x2=multi_mode, x3=clientID), called at LR=0x70009ef9a0.
//    On Client (myClientID == 2), return 1 for clientID == 0 (x3 == 0) so clients[0] is created as Type 1
//    (AI proxy driven by Host's TCP replies) while clients[2] is natively created as Type 0 (local Human)!
static int on_is_ai_client(Cpu *c, uint64_t addr) {
    (void)addr;
    if (((g_in_coop_battle && g_coop_multi == 3u) || g_in_pvp_battle) && !net_is_host() &&
        (uint32_t)c->x[3] == 0u && c->x[30] == 0x70009ef9a0ull) {
        LOG("[net/btl] Client IsAIClient(cid=0) -> 1 (Host AI proxy, pvp=%u)\n", g_in_pvp_battle ? 1u : 0u);
        c->x[0] = 1u;
        return 1;
    }
    return 0;
}

// 3. BTL_CLIENT::SendReply (f_7000a566d0):
//    Captures EVERY accepted reply from the local Human BTL_CLIENT (req 2=TurnAction, 4=FaintSwitch, 5=MidSwitch)
//    and sends its exact send_buf payload over TCP to the peer's AI proxy.
static int on_client_send_reply(Cpu *c, uint64_t addr) {
    bool sync_active = (g_in_coop_battle && g_coop_multi == 3u) || g_in_pvp_battle;
    if (!sync_active || !net_is_connected()) return 0;

    uint64_t client = c->x[0];
    if (!valid_guest_ptr(client)) return 0;

    uint8_t cid = *(const uint8_t *)(uintptr_t)(client + 0x1FAull);
    uint8_t my_cid = g_in_pvp_battle ? (net_is_host() ? 0u : 1u) : (net_is_host() ? 0u : 2u);
    if (cid != my_cid) return 0;

    uint32_t req_type = *(const uint32_t *)(uintptr_t)(client + 0x21Cull);
    if (req_type != 2u && req_type != 4u && req_type != 5u) return 0;

    // Snapshot reply buffer BEFORE calling original in case SendReply clears send_ptr/send_size on accept
    uint64_t send_ptr = *(const uint64_t *)(uintptr_t)(client + 0x220ull);
    uint32_t send_size = *(const uint32_t *)(uintptr_t)(client + 0x228ull);
    uint8_t snap[BTL_REPLY_MAX_PAYLOAD];
    memset(snap, 0, sizeof(snap));
    uint32_t copy_len = send_size;
    if (copy_len > BTL_REPLY_BUF_LIMIT) copy_len = BTL_REPLY_BUF_LIMIT;
    if (copy_len > 0u && valid_guest_ptr(send_ptr)) {
        memcpy(snap, (const void *)(uintptr_t)send_ptr, copy_len);
    } else {
        copy_len = 0u;
    }

    rt_call_original(c, addr);

    // Bit 0 of return value == 1 means BTL_SERVER accepted the reply!
    if ((c->x[0] & 1u) != 0u && copy_len > 0u) {
        NetBattleReplyPkt pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.seq = g_reply_tx_seq++;
        pkt.req_type = (uint16_t)req_type;
        pkt.payload_len = (uint16_t)copy_len;
        pkt.sender_cid = my_cid;
        memcpy(pkt.payload, snap, copy_len);

        uint32_t w0 = 0, w1 = 0;
        if (copy_len >= 4u) memcpy(&w0, snap + 0, 4u);
        if (copy_len >= 8u) memcpy(&w1, snap + 4, 4u);

        if (net_send_reliable(PKT_BATTLE_ACTION, &pkt, sizeof(pkt)) == 0) {
            LOG("[net/btl] %s TX PKT_BATTLE_ACTION seq=%u cid=%u req=%u len=%u w0=0x%08x w1=0x%08x\n",
                net_is_host() ? "Host" : "Client",
                pkt.seq, (unsigned)my_cid, req_type, copy_len, w0, w1);
        }
    }
    return 1;
}

// 4 & 5. BTL_CLIENT::AI_ActSelect (f_7000a57800, req 2) & AI_PokeIn (f_7000a58010, req 4 & 5):
//        For the remote peer's AI proxy (cid=2 on Host, cid=0 on Client), blocks smoothly (returns 0)
//        until the matching NetBattleReplyPkt arrives over TCP, then copies the exact payload into
//        client + 0x230, sets send_ptr/send_size, and returns 1!
//        Enemy AI clients (cid=1 and cid=3) pass through untouched (return 0 -> run native AI).
static int handle_remote_ai_reply(Cpu *c, const char *fn_name) {
    bool sync_active = (g_in_coop_battle && g_coop_multi == 3u) || g_in_pvp_battle;
    if (!sync_active || !net_is_connected()) return 0;

    uint64_t client = c->x[0];
    if (!valid_guest_ptr(client)) return 0;

    uint8_t cid = *(const uint8_t *)(uintptr_t)(client + 0x1FAull);
    uint8_t remote_cid = g_in_pvp_battle ? (net_is_host() ? 1u : 0u) : (net_is_host() ? 2u : 0u);
    if (cid != remote_cid) return 0;  // Enemy trainer AI (cid 1 or 3 in Multi Co-op) runs natively

    uint32_t req_type = *(const uint32_t *)(uintptr_t)(client + 0x21Cull);

    NetBattleReplyPkt pkt;
    bool got = false;
    pthread_mutex_lock(&g_btl_lock);
    if (g_reply_q_head != g_reply_q_tail) {
        const NetBattleReplyPkt *front = &g_reply_q[g_reply_q_head];
        if (front->sender_cid == remote_cid && front->req_type == (uint16_t)req_type) {
            pkt = *front;
            g_reply_q_head = (g_reply_q_head + 1u) % BTL_REPLY_Q_CAP;
            got = true;
        } else if (!g_wait_logged) {
            LOG("[net/btl] WARN: %s expected (cid=%u req=%u), queue front is (cid=%u req=%u seq=%u)\n",
                fn_name, (unsigned)remote_cid, req_type,
                (unsigned)front->sender_cid, (unsigned)front->req_type, front->seq);
        }
    }
    pthread_mutex_unlock(&g_btl_lock);

    if (!got) {
        pthread_mutex_lock(&g_btl_lock);
        bool peer_ended = g_peer_battle_ended;
        pthread_mutex_unlock(&g_btl_lock);
        if (peer_ended) {
            LOG("[net/btl] %s: peer already finished battle -> letting native AI finish remaining turn (%s req=%u)\n",
                net_is_host() ? "Host" : "Client", fn_name, req_type);
            g_wait_logged = false;
            return 0;
        }
        if (!g_wait_logged) {
            g_wait_logged = true;
            LOG("[net/btl] %s waiting for remote peer (cid=%u, req=%u, %s)...\n",
                net_is_host() ? "Host" : "Client", (unsigned)remote_cid, req_type, fn_name);
        }
        c->x[0] = 0u;
        return 1;
    }

    uint32_t len = pkt.payload_len;
    if (len > BTL_REPLY_BUF_LIMIT) len = BTL_REPLY_BUF_LIMIT;
    uint64_t dst_buf = client + 0x230ull;
    memcpy((void *)(uintptr_t)dst_buf, pkt.payload, len);
    *(uint64_t *)(uintptr_t)(client + 0x220ull) = dst_buf;
    *(uint32_t *)(uintptr_t)(client + 0x228ull) = len;
    g_wait_logged = false;

    uint32_t w0 = 0, w1 = 0;
    if (len >= 4u) memcpy(&w0, pkt.payload + 0, 4u);
    if (len >= 8u) memcpy(&w1, pkt.payload + 4, 4u);
    LOG("[net/btl] %s injected peer reply (%s seq=%u cid=%u req=%u len=%u w0=0x%08x w1=0x%08x)\n",
        net_is_host() ? "Host" : "Client", fn_name, pkt.seq,
        (unsigned)remote_cid, req_type, len, w0, w1);

    c->x[0] = 1u;
    return 1;
}

static int on_ai_act_select(Cpu *c, uint64_t addr) {
    (void)addr;
    return handle_remote_ai_reply(c, "AI_ActSelect");
}

static int on_ai_poke_in(Cpu *c, uint64_t addr) {
    (void)addr;
    return handle_remote_ai_reply(c, "AI_PokeIn");
}

// Helper: invoke BATTLE_START(&proc_mgr, allocator, &desc, out=&handle) safely on the game thread.
static bool launch_battle_desc_guest(Cpu *c, uint64_t field_sys, const uint8_t desc_copy[BTL_DESC_SIZE]) {
    if (!valid_guest_ptr(field_sys)) {
        LOG("[net/btl] WARN: cannot launch battle (invalid field_sys=0x%llx)\n",
            (unsigned long long)field_sys);
        return false;
    }

    uint64_t proc_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FIELDSYS_PROCMGR);
    uint64_t got_alloc = *(const uint64_t *)(uintptr_t)GOT_BTL_ALLOCATOR;
    if (!valid_guest_ptr(proc_mgr) || !valid_guest_ptr(got_alloc)) {
        LOG("[net/btl] WARN: cannot launch battle (proc_mgr=0x%llx got_alloc=0x%llx)\n",
            (unsigned long long)proc_mgr, (unsigned long long)got_alloc);
        return false;
    }

    uint64_t alloc_holder = *(const uint64_t *)(uintptr_t)got_alloc;
    if (!valid_guest_ptr(alloc_holder)) {
        LOG("[net/btl] WARN: cannot launch battle (alloc_holder=0x%llx)\n",
            (unsigned long long)alloc_holder);
        return false;
    }
    uint64_t allocator = *(const uint64_t *)(uintptr_t)(alloc_holder + 0x68);
    if (!valid_guest_ptr(allocator)) {
        LOG("[net/btl] WARN: cannot launch battle (allocator=0x%llx)\n",
            (unsigned long long)allocator);
        return false;
    }

    uint64_t save_x[32];
    memcpy(save_x, c->x, sizeof(save_x));
    uint64_t save_sp = c->sp;

    c->sp = (save_sp - 0x80ull) & ~15ull;
    uint64_t holder_addr = c->sp + 0x00;
    uint64_t out_addr = c->sp + 0x10;
    uint64_t desc_addr = c->sp + 0x20;

    *(uint64_t *)(uintptr_t)holder_addr = proc_mgr;
    *(uint64_t *)(uintptr_t)out_addr = 0;
    *(uint64_t *)(uintptr_t)(out_addr + 8) = 0;
    memcpy((void *)(uintptr_t)desc_addr, desc_copy, BTL_DESC_SIZE);

    c->x[0] = holder_addr;
    c->x[1] = allocator;
    c->x[2] = desc_addr;
    c->x[8] = out_addr;
    rt_call_original(c, BTL_START);

    // Release returned refcounted EventHandle if non-null (matches main_027.c:14334-14339)
    uint64_t handle = *(const uint64_t *)(uintptr_t)out_addr;
    if (valid_guest_ptr(handle)) {
        uint64_t ref_obj = handle + 72ull;
        uint64_t vtbl = *(const uint64_t *)(uintptr_t)ref_obj;
        if (valid_guest_ptr(vtbl)) {
            uint64_t rel_fn = *(const uint64_t *)(uintptr_t)(vtbl + 0x18ull);
            if (rel_fn >= GUEST_LO && rel_fn < GUEST_HI) {
                c->x[0] = ref_obj;
                rt_call_original(c, rel_fn);
            }
        }
    }

    memcpy(c->x, save_x, sizeof(save_x));
    c->sp = save_sp;
    return true;
}

static void build_pvp_battle_desc(uint8_t out_desc[BTL_DESC_SIZE], uint8_t rule) {
    memset(out_desc, 0, BTL_DESC_SIZE);
    // btype: 0=Singles (rule=0), 1=Doubles (rule=1); ally=0; enemy0=1 (allocates enemy PokeParty); enemy1=0
    // flags: 0x16 = bit 1 (no prize money) | bit 2 (no BattleResultReflectEvent) | bit 4 (NO_BLACKOUT / NO_LOSE_PENALTY)
    *(uint32_t *)(out_desc + 0x00) = (rule != 0u) ? 1u : 0u;
    *(uint32_t *)(out_desc + 0x04) = 0u;
    *(uint32_t *)(out_desc + 0x08) = 1u;
    *(uint32_t *)(out_desc + 0x0C) = 0u;
    *(uint32_t *)(out_desc + 0x10) = 0x16u;
}

// Called on game thread inside FIELD_UPDATE: launches remote-triggered trainer battles and Online PvP Duels.
static bool is_known_trainer_flag(uint64_t h) {
    if (h == 0 || h == FNV1A_EMPTY_HASH) return false;
    for (uint32_t i = 0; i < MAX_KNOWN_TR_FLAGS; i++) {
        if (g_known_tr_flags[i] == h) return true;
    }
    return false;
}

static void record_known_trainer_flag(uint64_t h) {
    if (h == 0 || h == FNV1A_EMPTY_HASH) return;
    for (uint32_t i = 0; i < MAX_KNOWN_TR_FLAGS; i++) {
        if (g_known_tr_flags[i] == h) return;
    }
    g_known_tr_flags[g_known_tr_flag_pos] = h;
    g_known_tr_flag_pos = (g_known_tr_flag_pos + 1u) % MAX_KNOWN_TR_FLAGS;
}

static void on_trainer_sight_check(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t actor = c->x[0];
    if (!valid_guest_ptr(actor)) return;
    uint64_t fh = *(const uint64_t *)(uintptr_t)(actor + OFF_TRAINER_FLAGHASH);
    record_known_trainer_flag(fh);
}

static void on_flagwork_set_flag(Cpu *c, uint64_t addr) {
    (void)addr;
    if (g_applying_remote_tr_flag || !net_is_connected()) return;
    uint64_t hash = c->x[1];
    if (!is_known_trainer_flag(hash)) return;
    NetTrainerFlagPkt pkt;
    pkt.flag_hash = hash;
    if (net_send_reliable(PKT_TRAINER_FLAG, &pkt, sizeof(pkt)) == 0) {
        LOG("[net/btl] %s TX PKT_TRAINER_FLAG hash=0x%016llx\n",
            net_is_host() ? "Host" : "Client", (unsigned long long)hash);
    }
}

static void on_pkt_trainer_flag(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len != sizeof(NetTrainerFlagPkt)) return;
    NetTrainerFlagPkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));
    if (pkt.flag_hash == 0 || pkt.flag_hash == FNV1A_EMPTY_HASH) return;

    pthread_mutex_lock(&g_btl_lock);
    bool dup = false;
    for (uint32_t i = 0; i < g_pending_tr_flag_cnt; i++) {
        if (g_pending_tr_flags[i] == pkt.flag_hash) { dup = true; break; }
    }
    if (!dup && g_pending_tr_flag_cnt < MAX_PENDING_TR_FLAGS) {
        g_pending_tr_flags[g_pending_tr_flag_cnt++] = pkt.flag_hash;
    }
    pthread_mutex_unlock(&g_btl_lock);
    LOG("[net/btl] RX PKT_TRAINER_FLAG hash=0x%016llx\n", (unsigned long long)pkt.flag_hash);
}

static void apply_pending_trainer_flags_guest(Cpu *c, uint64_t field_sys) {
    uint64_t local_flags[MAX_PENDING_TR_FLAGS];
    uint32_t n = 0;
    pthread_mutex_lock(&g_btl_lock);
    if (g_pending_tr_flag_cnt > 0) {
        n = g_pending_tr_flag_cnt;
        memcpy(local_flags, g_pending_tr_flags, n * sizeof(uint64_t));
        g_pending_tr_flag_cnt = 0;
    }
    pthread_mutex_unlock(&g_btl_lock);
    if (n == 0 || !valid_guest_ptr(field_sys)) return;

    uint64_t field_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FIELDSYS_MGR);
    if (!valid_guest_ptr(field_mgr)) return;
    uint64_t save_cont = *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FIELDMGR_SAVE);
    if (!valid_guest_ptr(save_cont)) return;
    uint64_t flag_work = *(const uint64_t *)(uintptr_t)(save_cont + OFF_SAVE_FLAGWORK);
    if (!valid_guest_ptr(flag_work)) return;

    uint64_t sx0 = c->x[0], sx1 = c->x[1], slr = c->x[30];
    g_applying_remote_tr_flag = true;
    for (uint32_t i = 0; i < n; i++) {
        c->x[0] = flag_work;
        c->x[1] = local_flags[i];
        rt_call_original(c, BTL_FLAGWORK_SET);
        LOG("[net/btl] Applied remote defeated trainer flag=0x%016llx\n", (unsigned long long)local_flags[i]);
    }
    g_applying_remote_tr_flag = false;
    c->x[0] = sx0; c->x[1] = sx1; c->x[30] = slr;
}

void net_battle_on_field_update(Cpu *c, uint64_t field_sys) {
    if (!net_is_enabled()) return;

    apply_pending_trainer_flags_guest(c, field_sys);

    uint64_t now = btl_now_ms();
    bool connected = net_is_connected();

    // 1. Complete post-PvP full save-party heal once back in the overworld
    bool do_post_heal = false;
    bool need_refresh = false;
    bool need_send_state = false;
    pthread_mutex_lock(&g_btl_lock);
    g_pvp_last_field_ms = now;
    if (g_pvp_post_heal_pending && !g_in_pvp_battle && !g_in_coop_battle) {
        g_pvp_post_heal_pending = false;
        do_post_heal = true;
        g_pvp_need_refresh = true;
    }
    if (connected != g_pvp_was_connected) {
        g_pvp_was_connected = connected;
        if (!connected) {
            g_pvp_peer_open = false;
            g_pvp_peer_ready = false;
            g_pvp_peer_in_battle = false;
            g_pvp_peer_count = 0;
            g_pvp_peer_name[0] = '\0';
            g_pvp_remote_start_pending = false;
            g_pvp_local_ready = false;
        } else if (g_pvp_local_open) {
            g_pvp_need_send_state = true;
            g_pvp_need_refresh = true;
        }
    }
    if (g_pvp_need_refresh || (g_pvp_local_open && (now - g_pvp_last_refresh_ms) >= 300u)) {
        g_pvp_need_refresh = false;
        g_pvp_last_refresh_ms = now;
        need_refresh = true;
    }
    if (g_pvp_need_send_state && connected) {
        g_pvp_need_send_state = false;
        need_send_state = true;
    }
    pthread_mutex_unlock(&g_btl_lock);

    if (do_post_heal && valid_guest_ptr(field_sys)) {
        heal_local_save_party_guest(c, field_sys);
    }
    if (need_refresh && valid_guest_ptr(field_sys) && !g_in_pvp_battle && !g_in_coop_battle) {
        refresh_pvp_local_summary_guest(c, field_sys);
        // Check again if refresh flagged a state update
        pthread_mutex_lock(&g_btl_lock);
        if (g_pvp_need_send_state && connected) {
            g_pvp_need_send_state = false;
            need_send_state = true;
        }
        pthread_mutex_unlock(&g_btl_lock);
    }
    if (need_send_state) {
        pvp_send_state_now();
    }

    // 2. Priority A: Launch pending Co-op Trainer Battle from peer
    // Only inject via FIELD_UPDATE when P1 is truly in free controllable overworld (not in a cutscene)
    // AND after a 400ms grace window so if both players are in the same cutscene ("vamos a la vez"),
    // the local cutscene reaches on_battle_start() naturally and upgrades cleanly via peer_had_pending!
    bool p1_free = net_overworld_is_p1_free();
    bool launch_coop = false;
    uint64_t seed = 0;
    uint8_t desc_copy[BTL_DESC_SIZE];
    uint64_t now_ns = plat_now_ns();
    pthread_mutex_lock(&g_btl_lock);
    if (g_remote_battle_pending && !g_in_pvp_battle) {
        uint64_t age_ns = (g_remote_battle_rx_ns != 0 && now_ns >= g_remote_battle_rx_ns)
            ? (now_ns - g_remote_battle_rx_ns) : 0ull;
        if (age_ns > 55000000000ull) {
            g_remote_battle_pending = false;
            LOG("[net/btl] Expired stale pending remote trainer battle after 55s\n");
        } else if (p1_free && age_ns >= 400000000ull) {
            g_remote_battle_pending = false;
            memcpy(desc_copy, g_remote_desc, BTL_DESC_SIZE);
            seed = g_battle_rng_seed;
            g_launching_remote_battle = true;
            g_launched_via_field_update = true;
            g_in_coop_battle = true;
            g_coop_rule = 0;
            g_coop_multi = 0;
            g_coop_party_merged = false;
            g_last_btl_state = ~0u;
            g_need_fadein_ev = 0;
            reset_turn_sync_locked();
            launch_coop = true;
        }
    }
    pthread_mutex_unlock(&g_btl_lock);

    if (launch_coop) {
        send_client_battle_accept_guest(c, field_sys, seed);
        LOG("[net/btl] %s launching synced trainer battle (type=%u enemy0=%u)...\n",
            net_is_host() ? "Host" : "Client",
            *(const uint32_t *)(desc_copy + 0x00),
            *(const uint32_t *)(desc_copy + 0x08));

        bool ok = launch_battle_desc_guest(c, field_sys, desc_copy);
        pthread_mutex_lock(&g_btl_lock);
        g_launching_remote_battle = false;
        if (!ok) {
            g_launched_via_field_update = false;
            g_in_coop_battle = false;
        }
        pthread_mutex_unlock(&g_btl_lock);
        return;
    }

    if (!connected || g_in_coop_battle || g_in_pvp_battle) return;

    // 3. Priority B: Client launches incoming Online PvP Duel (PKT_PVP_START received from Host)
    bool launch_pvp_client = false;
    NetPvpStartPkt start_copy;
    pthread_mutex_lock(&g_btl_lock);
    if (g_pvp_remote_start_pending && p1_free) {
        g_pvp_remote_start_pending = false;
        start_copy = g_pvp_pending_start;
        g_in_pvp_battle = true;
        g_pvp_battle_rule = (start_copy.rule != 0u) ? 1u : 0u;
        g_pvp_battle_lv50 = (start_copy.level_50 != 0u);
        g_battle_rng_seed = start_copy.rng_seed;
        g_remote_party = start_copy.party;
        g_remote_party_ready = (start_copy.party.count > 0);
        if (start_copy.mystatus_valid) {
            memcpy(g_pvp_peer_mystatus, start_copy.mystatus, MYSTATUS_DATA_SIZE);
            g_pvp_peer_mystatus_valid = true;
        } else {
            g_pvp_peer_mystatus_valid = false;
        }
        g_launching_remote_battle = true;
        g_launched_via_field_update = true;
        g_pvp_local_open = false;
        g_pvp_peer_open = false;
        g_pvp_local_ready = false;
        g_pvp_peer_ready = false;
        g_last_btl_state = ~0u;
    g_need_fadein_ev = 0;
        reset_turn_sync_locked();
        launch_pvp_client = true;
    }
    pthread_mutex_unlock(&g_btl_lock);

    if (launch_pvp_client) {
        NetPvpAcceptPkt acc;
        memset(&acc, 0, sizeof(acc));
        acc.rng_seed = start_copy.rng_seed;
        serialize_local_party_guest(c, field_sys, &acc.party);
        acc.mystatus_valid = serialize_local_mystatus_guest(field_sys, acc.mystatus, NULL) ? 1u : 0u;

        if (net_send_reliable(PKT_PVP_ACCEPT, &acc, sizeof(acc)) == 0) {
            LOG("[net/pvp] Client TX PKT_PVP_ACCEPT party=%u ms=%u\n",
                acc.party.count, (unsigned)acc.mystatus_valid);
        }

        uint8_t pvp_desc[BTL_DESC_SIZE];
        build_pvp_battle_desc(pvp_desc, g_pvp_battle_rule);
        LOG("[net/pvp] Client launching PvP Duel (rule=%u lv50=%u)...\n",
            (unsigned)g_pvp_battle_rule, g_pvp_battle_lv50 ? 1u : 0u);

        bool ok = launch_battle_desc_guest(c, field_sys, pvp_desc);
        pthread_mutex_lock(&g_btl_lock);
        g_launching_remote_battle = false;
        if (!ok) {
            g_launched_via_field_update = false;
            g_in_pvp_battle = false;
            pvp_set_status_locked(true, false, "No se pudo iniciar el duelo. Int\xC3\xA9ntalo de nuevo.");
        }
        pthread_mutex_unlock(&g_btl_lock);
        return;
    }

    // 4. Priority C: Host launches Online PvP Duel once BOTH players clicked Ready
    bool launch_pvp_host = false;
    uint8_t host_rule = 0;
    bool host_lv50 = false;
    pthread_mutex_lock(&g_btl_lock);
    if (net_is_host() && g_pvp_local_open && g_pvp_peer_open &&
        g_pvp_local_ready && g_pvp_peer_ready && !g_pvp_peer_in_battle) {
        int min_cnt = (g_pvp_rule == 1u) ? 2 : 1;
        if (g_pvp_local_count >= min_cnt && g_pvp_peer_count >= min_cnt) {
            host_rule = g_pvp_rule;
            host_lv50 = g_pvp_level_50;
            g_in_pvp_battle = true;
            g_pvp_battle_rule = host_rule;
            g_pvp_battle_lv50 = host_lv50;
            g_battle_rng_seed = plat_now_ns() ^ 0x7171A3A355551919ull;
            if (g_battle_rng_seed == 0) g_battle_rng_seed = 0x5A5A3C3C96961234ull;
            g_battle_wait_start_ns = plat_now_ns();
            g_remote_party_ready = false;
            g_pvp_peer_mystatus_valid = false;
            g_launching_remote_battle = true;
            g_launched_via_field_update = true;
            g_pvp_local_open = false;
            g_pvp_peer_open = false;
            g_pvp_local_ready = false;
            g_pvp_peer_ready = false;
            g_last_btl_state = ~0u;
    g_need_fadein_ev = 0;
            reset_turn_sync_locked();
            launch_pvp_host = true;
        }
    }
    pthread_mutex_unlock(&g_btl_lock);

    if (launch_pvp_host) {
        NetPvpStartPkt pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.rule = host_rule;
        pkt.level_50 = host_lv50 ? 1u : 0u;
        pkt.rng_seed = g_battle_rng_seed;
        serialize_local_party_guest(c, field_sys, &pkt.party);
        pkt.mystatus_valid = serialize_local_mystatus_guest(field_sys, pkt.mystatus, NULL) ? 1u : 0u;

        if (net_send_reliable(PKT_PVP_START, &pkt, sizeof(pkt)) == 0) {
            LOG("[net/pvp] Host TX PKT_PVP_START rule=%u lv50=%u seed=0x%016llx party=%u ms=%u\n",
                (unsigned)pkt.rule, (unsigned)pkt.level_50, (unsigned long long)pkt.rng_seed,
                pkt.party.count, (unsigned)pkt.mystatus_valid);
        }

        uint8_t pvp_desc[BTL_DESC_SIZE];
        build_pvp_battle_desc(pvp_desc, host_rule);
        LOG("[net/pvp] Host launching PvP Duel (rule=%u lv50=%u)...\n",
            (unsigned)host_rule, host_lv50 ? 1u : 0u);

        bool ok = launch_battle_desc_guest(c, field_sys, pvp_desc);
        pthread_mutex_lock(&g_btl_lock);
        g_launching_remote_battle = false;
        if (!ok) {
            g_launched_via_field_update = false;
            g_in_pvp_battle = false;
            pvp_set_status_locked(true, false, "No se pudo iniciar el duelo. Int\xC3\xA9ntalo de nuevo.");
        }
        pthread_mutex_unlock(&g_btl_lock);
    }
}

void net_battle_configure(void) {
    static bool hooked;
    if (hooked) return;
    if (!net_is_enabled()) {
        return;  // Zero battle/input hook overhead in single-player (coop.ini mode=off)
    }
    if (!rt_addr(BTL_START) || !rt_addr(BTL_EVENT_UPDATE) || !rt_addr(BTL_BPP_SETUP) || !rt_addr(BTL_CMD_DECIDE)) {
        LOG("[net/btl] unknown game build: battle hooks disabled\n");
        return;
    }

    hooked = true;
    net_register_handler(PKT_BATTLE_START, on_pkt_battle_start);
    net_register_handler(PKT_BATTLE_ACCEPT, on_pkt_battle_accept);
    net_register_handler(PKT_BATTLE_ACTION, on_pkt_battle_action);
    net_register_handler(PKT_PVP_STATE, on_pkt_pvp_state);
    net_register_handler(PKT_PVP_START, on_pkt_pvp_start);
    net_register_handler(PKT_PVP_ACCEPT, on_pkt_pvp_accept);
    net_register_handler(PKT_TRAINER_FLAG, on_pkt_trainer_flag);

    rt_register_fnhook_observer(BTL_START, on_battle_start);
    rt_register_fnhook(BTL_EVENT_UPDATE, on_battle_event_update_hook);
    rt_register_fnhook_observer(BTL_BPP_SETUP, on_bpp_setup_pre);
    rt_register_fnhook_post_observer(BTL_BPP_SETUP, on_bpp_setup_post);
    rt_register_fnhook_observer(BTL_CMD_DECIDE, on_cmd_decide);
    if (rt_addr(BTL_IS_STARTER)) {
        rt_register_fnhook(BTL_IS_STARTER, on_is_starter);
    }
    if (rt_addr(BTL_MODEL_POKE)) {
        rt_register_fnhook(BTL_MODEL_POKE, on_battle_model_poke);
    }
    if (rt_addr(BTL_MODEL_JOINT)) {
        rt_register_fnhook(BTL_MODEL_JOINT, on_battle_model_joint);
    }
    if (rt_addr(INPUT_GET_PAD)) {
        rt_register_fnhook(INPUT_GET_PAD, on_input_get_pad);
    }
    if (rt_addr(BTL_RNG_INIT)) {
        rt_register_fnhook(BTL_RNG_INIT, on_btl_rng_init);
    }
    if (rt_addr(BTL_AI_DECIDE)) {
        rt_register_fnhook_observer(BTL_AI_DECIDE, on_ai_decide_to_action);
    }
    if (rt_addr(BTL_VIEW_IS_MULTI)) {
        rt_register_fnhook(BTL_VIEW_IS_MULTI, on_battle_view_is_multi);
    }
    if (rt_addr(BTL_VIEW_GET_RULE)) {
        rt_register_fnhook(BTL_VIEW_GET_RULE, on_battle_view_get_rule);
    }
    if (rt_addr(BTL_VIEW_GET_COMM)) {
        rt_register_fnhook(BTL_VIEW_GET_COMM, on_battle_view_get_comm);
    }
    if (rt_addr(BTL_INIT_TRAINERS)) {
        rt_register_fnhook(BTL_INIT_TRAINERS, on_btl_init_trainers);
    }
    if (rt_addr(BTL_INIT_POKECON)) {
        rt_register_fnhook_observer(BTL_INIT_POKECON, on_btl_init_pokecon);
    }
    if (rt_addr(BTL_IS_AI_CLIENT)) {
        rt_register_fnhook(BTL_IS_AI_CLIENT, on_is_ai_client);
    }
    if (rt_addr(BTL_CLIENT_SEND)) {
        rt_register_fnhook(BTL_CLIENT_SEND, on_client_send_reply);
    }
    if (rt_addr(BTL_AI_ACT_SELECT)) {
        rt_register_fnhook(BTL_AI_ACT_SELECT, on_ai_act_select);
    }
    if (rt_addr(BTL_AI_POKE_IN)) {
        rt_register_fnhook(BTL_AI_POKE_IN, on_ai_poke_in);
    }
    if (rt_addr(BTL_TR_SIGHT_CHK)) {
        rt_register_fnhook_observer(BTL_TR_SIGHT_CHK, on_trainer_sight_check);
    }
    if (rt_addr(BTL_FLAGWORK_SET)) {
        rt_register_fnhook_observer(BTL_FLAGWORK_SET, on_flagwork_set_flag);
    }

    LOG("[net/btl] Multi Battle + PvP Duel hooks armed (BATTLE_START=%llx, INIT_TR=%llx, INIT_PC=%llx, GET_COMM=%llx, SEND=%llx, AI_ACT=%llx, AI_IN=%llx)\n",
        (unsigned long long)rt_addr(BTL_START),
        (unsigned long long)rt_addr(BTL_INIT_TRAINERS),
        (unsigned long long)rt_addr(BTL_INIT_POKECON),
        (unsigned long long)rt_addr(BTL_VIEW_GET_COMM),
        (unsigned long long)rt_addr(BTL_CLIENT_SEND),
        (unsigned long long)rt_addr(BTL_AI_ACT_SELECT),
        (unsigned long long)rt_addr(BTL_AI_POKE_IN));
}

bool net_battle_is_active(void) {
    return g_in_coop_battle || g_in_pvp_battle;
}

bool net_battle_has_pending(void) {
    pthread_mutex_lock(&g_btl_lock);
    bool pending = g_remote_battle_pending || g_pvp_remote_start_pending;
    pthread_mutex_unlock(&g_btl_lock);
    return pending;
}

// ---- Thread-safe PvP Duel UI API (called from runtime/ui/menu.mm) ----
void net_pvp_get_snapshot(NetPvpUiSnapshot *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    uint64_t now = btl_now_ms();
    bool connected = net_is_connected();

    pthread_mutex_lock(&g_btl_lock);
    out->connected = connected;
    out->is_host = net_is_host();
    out->in_field = (g_pvp_last_field_ms != 0 && (now - g_pvp_last_field_ms) < 1200u);
    out->in_battle = g_in_coop_battle || g_in_pvp_battle;
    out->peer_in_battle = g_pvp_peer_in_battle;
    out->pvp_active = g_in_pvp_battle;
    out->local_open = g_pvp_local_open;
    out->peer_open = g_pvp_peer_open;
    out->local_ready = g_pvp_local_ready;
    out->peer_ready = g_pvp_peer_ready;
    out->rule = g_pvp_rule;
    out->level_50 = g_pvp_level_50;
    out->local_count = g_pvp_local_count;
    memcpy(out->local_party, g_pvp_local_party, sizeof(out->local_party));
    snprintf(out->local_name, sizeof(out->local_name), "%s", g_pvp_local_name);
    out->peer_count = g_pvp_peer_count;
    snprintf(out->peer_name, sizeof(out->peer_name), "%s", g_pvp_peer_name);
    out->status_is_error = g_pvp_status_is_error;
    out->status_is_success = g_pvp_status_is_success;
    snprintf(out->status_msg, sizeof(out->status_msg), "%s", g_pvp_status_msg);
    pthread_mutex_unlock(&g_btl_lock);
}

void net_pvp_set_open(bool open) {
    pthread_mutex_lock(&g_btl_lock);
    g_pvp_local_open = open;
    g_pvp_local_ready = false;
    g_pvp_need_refresh = true;
    g_pvp_need_send_state = true;
    if (open && g_pvp_status_is_error) {
        pvp_set_status_locked(false, false, "");
    }
    pthread_mutex_unlock(&g_btl_lock);
    pvp_send_state_now();
}

void net_pvp_set_rule(uint8_t rule) {
    uint8_t clamped = (rule != 0u) ? 1u : 0u;
    bool changed = false;
    pthread_mutex_lock(&g_btl_lock);
    if (g_pvp_rule != clamped) {
        g_pvp_rule = clamped;
        g_pvp_settings_rev++;
        g_pvp_local_ready = false;
        g_pvp_peer_ready = false;
        g_pvp_need_send_state = true;
        pvp_set_status_locked(false, false, "");
        changed = true;
    }
    pthread_mutex_unlock(&g_btl_lock);
    if (changed) pvp_send_state_now();
}

void net_pvp_set_level_50(bool level_50) {
    bool changed = false;
    pthread_mutex_lock(&g_btl_lock);
    if (g_pvp_level_50 != level_50) {
        g_pvp_level_50 = level_50;
        g_pvp_settings_rev++;
        g_pvp_local_ready = false;
        g_pvp_peer_ready = false;
        g_pvp_need_send_state = true;
        pvp_set_status_locked(false, false, "");
        changed = true;
    }
    pthread_mutex_unlock(&g_btl_lock);
    if (changed) pvp_send_state_now();
}

void net_pvp_set_ready(bool ready) {
    pthread_mutex_lock(&g_btl_lock);
    if (ready) {
        int min_cnt = (g_pvp_rule == 1u) ? 2 : 1;
        if (g_pvp_local_count < min_cnt) {
            pvp_set_status_locked(true, false,
                (min_cnt == 2)
                    ? "Necesitas al menos 2 Pok\xC3\xA9mon en tu equipo para Duelo Doble 2v2."
                    : "Necesitas al menos 1 Pok\xC3\xA9mon en tu equipo para iniciar el duelo.");
            g_pvp_local_ready = false;
        } else if (g_pvp_peer_open && g_pvp_peer_count > 0 && g_pvp_peer_count < min_cnt) {
            pvp_set_status_locked(true, false,
                "Tu rival necesita al menos 2 Pok\xC3\xA9mon en su equipo para Duelo Doble 2v2.");
            g_pvp_local_ready = false;
        } else {
            g_pvp_local_ready = true;
            pvp_set_status_locked(false, false, "");
        }
    } else {
        g_pvp_local_ready = false;
        if (g_pvp_status_is_error) pvp_set_status_locked(false, false, "");
    }
    g_pvp_need_send_state = true;
    pthread_mutex_unlock(&g_btl_lock);
    pvp_send_state_now();
}

bool net_pvp_has_peer_invite(void) {
    if (!net_is_connected()) return false;
    pthread_mutex_lock(&g_btl_lock);
    bool inv = g_pvp_peer_open && !g_pvp_local_open && !g_in_coop_battle && !g_in_pvp_battle;
    pthread_mutex_unlock(&g_btl_lock);
    return inv;
}

bool net_pvp_is_open(void) {
    pthread_mutex_lock(&g_btl_lock);
    bool open = g_pvp_local_open;
    pthread_mutex_unlock(&g_btl_lock);
    return open;
}

bool net_pvp_is_active(void) {
    return g_in_pvp_battle;
}
