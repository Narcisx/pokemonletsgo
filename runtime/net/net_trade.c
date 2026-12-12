// Online co-op Pokémon Trade subsystem.
// - Two-phase confirmed TCP trade over net_core's reliable channel (PKT_TRADE_*).
// - Anti-bait-and-switch revision guard (offer_rev / ack_peer_rev) ensures both sides
//   confirmed the exact same offered Pokémon before exchanging PB7 payloads.
// - All guest memory reads, PB7 serialization/deserialization, Handling Trainer updates,
//   Pokédex registration, and native trade evolutions execute strictly on the game thread
//   inside FIELD_UPDATE (never during active battle).
// All offsets verified and documented in docs/NET_OFFSETS.md (Section 11).
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../hle.h"
#include "../rt.h"
#include "net_battle.h"
#include "net_core.h"
#include "net_trade.h"

void rt_call_original(Cpu *c, uint64_t addr);

// Verified Pikachu 1.0.0 guest function addresses (docs/NET_OFFSETS.md Section 11)
#define PK_PML_GET_SPECIES_NAME  0x700071fab0ull  // (uint16_t *out_utf16_13, uint32_t species, uint32_t lang)
#define PK_PML_GET_SYSTEM        0x700073b450ull  // () -> PmlSystem * (+0x308 = uint8_t lang)
#define PK_CORE_SERIALIZE        0x7000729a50ull  // (CoreParam *core, void *buf_260)
#define PK_CORE_DESERIALIZE      0x7000729bb0ull  // (CoreParam *core, const void *buf_260)
#define PK_CORE_GET_CP           0x700072a740ull  // (CoreParam *core) -> uint16_t
#define PK_CORE_IS_FEMALE        0x700072d860ull  // (CoreParam *core) -> bool
#define PK_CORE_IS_GENDERLESS    0x700072d990ull  // (CoreParam *core) -> bool
#define PK_PARAM_HEAL_CALC       0x7000724370ull  // (PokemonParam *p)
#define PK_PARAM_GET_SPECIES     0x70007248f0ull  // (PokemonParam *p) -> uint16_t
#define PK_PARAM_GET_STAT        0x7000725d00ull  // (PokemonParam *p, uint32_t idx) -> uint16_t (0=MaxHP)
#define PK_PARAM_GET_HP          0x7000726520ull  // (PokemonParam *p) -> uint16_t
#define PK_PARAM_GET_LEVEL       0x70007266b0ull  // (PokemonParam *p) -> uint8_t
#define PK_PARAM_GET_FORM        0x70007269f0ull  // (PokemonParam *p) -> uint8_t
#define PK_PARAM_IS_NICKNAMED    0x7000727dd0ull  // (PokemonParam *p) -> bool
#define PK_PARAM_GET_NICKNAME    0x7000727df0ull  // (PokemonParam *p, uint16_t *out_utf16, uint32_t max_chars)
#define PK_PARAM_CHECK_TRADE_EVO 0x7000728380ull  // (PokemonParam *p, PokemonParam *other, uint32_t *out_sp, uint32_t *out_rt) -> bool
#define PK_PARAM_EVOLVE          0x70007283f0ull  // (PokemonParam *p, uint32_t new_species, uint32_t evo_route)
#define PK_PARAM_IS_SHINY        0x7000728c30ull  // (PokemonParam *p) -> bool
#define PK_PARAM_ON_TRADE_RECV   0x7000728ed0ull  // (PokemonParam *p)
#define PK_TRADE_UPDATE_HT       0x7000b0c4c0ull  // (PokemonParam *p, MyStatus *my_status)
#define PK_ZUKAN_REGISTER_CAUGHT 0x70001cffb0ull  // (ZukanWork *zukan, PokemonParam *p)

// Verified struct offsets (docs/NET_OFFSETS.md)
#define OFF_FIELDSYS_MGR    0x98ull
#define OFF_FIELDMGR_SAVE   0x58ull
#define OFF_FIELDMGR_PARTY  0x60ull
#define OFF_SAVE_MYSTATUS   0x78ull
#define OFF_SAVE_ZUKAN      0x88ull
#define OFF_PARTY_SLOTS     0x58ull
#define OFF_PARTY_COUNT     0x88ull
#define OFF_PARAM_CORE      0x98ull
#define OFF_PMLSYS_LANG     0x308ull

#define PB7_FULL_SIZE       0x104u  // 260 bytes
#define TRADE_EXCHANGE_TIMEOUT_MS 8000u

typedef struct NetTradeStatePkt {
    uint8_t  open;
    uint8_t  has_offer;
    uint8_t  ready;
    uint8_t  allow_evo;
    uint8_t  in_battle;
    uint8_t  pad0;
    int8_t   slot;
    uint8_t  pad1;
    uint16_t offer_rev;
    uint16_t ack_peer_rev;
    NetTradePokeInfo offer;
} NetTradeStatePkt;

typedef struct NetTradeDataPkt {
    uint16_t sender_rev;
    uint16_t expected_peer_rev;
    uint8_t  pb7[PB7_FULL_SIZE];
    NetTradePokeInfo info;
} NetTradeDataPkt;

typedef struct NetTradeAckPkt {
    uint16_t completed_rev;
    uint16_t peer_rev;
    uint32_t reserved;
} NetTradeAckPkt;

_Static_assert(sizeof(NetTradePokeInfo) == 112, "NetTradePokeInfo must be 112 bytes");
_Static_assert(sizeof(NetTradeStatePkt) == 124, "NetTradeStatePkt must be 124 bytes");
_Static_assert(sizeof(NetTradeDataPkt) == 376, "NetTradeDataPkt must be 376 bytes");
_Static_assert(sizeof(NetTradeAckPkt) == 8, "NetTradeAckPkt must be 8 bytes");

static pthread_mutex_t g_tr_lock = PTHREAD_MUTEX_INITIALIZER;

static bool g_configured = false;
static bool g_was_connected = false;
static uint64_t g_last_field_ms = 0;
static uint64_t g_last_party_refresh_ms = 0;
static bool g_need_party_refresh = true;
static bool g_need_send_state = false;

static NetTradePhase g_phase = NET_TRADE_PHASE_IDLE;
static bool g_local_open = false;
static bool g_local_in_battle = false;
static bool g_local_ready = false;
static bool g_local_allow_evo = true;
static int  g_local_count = 0;
static int  g_local_slot = -1;
static NetTradePokeInfo g_local_party[6];
static uint16_t g_local_offer_rev = 1;
static uint16_t g_local_ack_peer_rev = 0;

static bool g_peer_open = false;
static bool g_peer_in_battle = false;
static bool g_peer_has_offer = false;
static bool g_peer_ready = false;
static uint16_t g_peer_offer_rev = 0;
static uint16_t g_peer_ack_local_rev = 0;
static NetTradePokeInfo g_peer_offer;

// Atomic exchange tracking
static uint64_t g_exchange_start_ms = 0;
static uint16_t g_exchange_local_rev = 0;
static uint16_t g_exchange_peer_rev = 0;
static bool g_local_data_sent = false;
static bool g_remote_data_ready = false;
static uint16_t g_remote_data_rev = 0;
static uint16_t g_remote_expected_rev = 0;
static uint8_t  g_remote_pb7[PB7_FULL_SIZE];
static NetTradePokeInfo g_remote_data_info;

static bool g_status_is_error = false;
static bool g_status_is_success = false;
static char g_status_msg[192];
static NetTradeAnimInfo g_last_trade;

static uint64_t now_ms(void) {
    return plat_now_ns() / 1000000ull;
}

static bool valid_guest_ptr(uint64_t p) {
    return p >= GUEST_LO && p < GUEST_HI && (p & 3ull) == 0;
}

// Call PokeParty::GetMemberPointer virtual method (vtable + 0x50) on game thread,
// with direct slot-array fallback matching net_battle.c.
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

static uint16_t next_rev(uint16_t r) {
    r++;
    if (r == 0) r = 1;
    return r;
}

static void set_status_locked(const char *msg, bool is_err, bool is_ok) {
    g_status_is_error = is_err;
    g_status_is_success = is_ok;
    if (msg) {
        snprintf(g_status_msg, sizeof(g_status_msg), "%s", msg);
    } else {
        g_status_msg[0] = '\0';
    }
}

static void clear_peer_state_locked(void) {
    g_peer_open = false;
    g_peer_in_battle = false;
    g_peer_has_offer = false;
    g_peer_ready = false;
    g_peer_offer_rev = 0;
    g_peer_ack_local_rev = 0;
    memset(&g_peer_offer, 0, sizeof(g_peer_offer));

    g_local_ready = false;
    g_local_ack_peer_rev = 0;
    g_local_data_sent = false;
    g_remote_data_ready = false;
    g_remote_data_rev = 0;
    g_remote_expected_rev = 0;
    g_phase = g_local_open ? NET_TRADE_PHASE_OPEN : NET_TRADE_PHASE_IDLE;
}

static bool local_slot_tradable_locked(void) {
    if (g_local_slot < 0 || g_local_slot >= g_local_count || g_local_slot >= 6) return false;
    const NetTradePokeInfo *p = &g_local_party[g_local_slot];
    return p->valid && p->species != 0 && !p->is_starter;
}

static void build_state_pkt_locked(NetTradeStatePkt *pkt) {
    memset(pkt, 0, sizeof(*pkt));
    pkt->open = g_local_open ? 1u : 0u;
    pkt->in_battle = g_local_in_battle ? 1u : 0u;
    pkt->allow_evo = g_local_allow_evo ? 1u : 0u;
    pkt->slot = (int8_t)g_local_slot;
    pkt->offer_rev = g_local_offer_rev;
    pkt->ack_peer_rev = g_local_ack_peer_rev;
    if (g_local_open && local_slot_tradable_locked()) {
        pkt->has_offer = 1u;
        pkt->ready = g_local_ready ? 1u : 0u;
        pkt->offer = g_local_party[g_local_slot];
    } else {
        pkt->has_offer = 0u;
        pkt->ready = 0u;
    }
}

static void send_state_pkt(const NetTradeStatePkt *pkt) {
    if (!net_is_connected()) return;
    net_send_reliable(PKT_TRADE_STATE, pkt, (uint32_t)sizeof(*pkt));
}

static void maybe_begin_exchange_locked(void) {
    if (g_phase != NET_TRADE_PHASE_OPEN) return;
    if (!g_local_open || !g_peer_open) return;
    if (!g_local_ready || !g_peer_ready) return;
    if (g_local_in_battle || g_peer_in_battle) return;
    if (!local_slot_tradable_locked() || !g_peer_has_offer) return;
    if (g_local_offer_rev == 0 || g_peer_offer_rev == 0) return;
    if (g_local_ack_peer_rev != g_peer_offer_rev) return;
    if (g_peer_ack_local_rev != g_local_offer_rev) return;

    g_phase = NET_TRADE_PHASE_EXCHANGING;
    g_exchange_start_ms = now_ms();
    g_exchange_local_rev = g_local_offer_rev;
    g_exchange_peer_rev = g_peer_offer_rev;
    g_local_data_sent = false;
    set_status_locked("Intercambiando Pokémon...", false, false);
    LOG("[net/trade] Entering EXCHANGING (local_slot=%d local_rev=%u peer_rev=%u)\n",
        g_local_slot, (unsigned)g_exchange_local_rev, (unsigned)g_exchange_peer_rev);
}

// Convert null-terminated UTF-16LE (up to max_u16 code units) to UTF-8.
static void utf16_to_utf8(const uint16_t *src, size_t max_u16, char *dst, size_t dst_cap) {
    size_t out = 0;
    if (dst_cap == 0) return;
    for (size_t i = 0; i < max_u16; i++) {
        uint16_t ch = src[i];
        if (ch == 0) break;
        if (ch < 0x80u) {
            if (out + 1 >= dst_cap) break;
            dst[out++] = (char)ch;
        } else if (ch < 0x800u) {
            if (out + 2 >= dst_cap) break;
            dst[out++] = (char)(0xC0u | (ch >> 6));
            dst[out++] = (char)(0x80u | (ch & 0x3Fu));
        } else {
            if (out + 3 >= dst_cap) break;
            dst[out++] = (char)(0xE0u | (ch >> 12));
            dst[out++] = (char)(0x80u | ((ch >> 6) & 0x3Fu));
            dst[out++] = (char)(0x80u | (ch & 0x3Fu));
        }
    }
    dst[out] = '\0';
}

// Read localized species name from the game's ROM text bank on the game thread.
static void guest_get_species_name(Cpu *c, uint64_t scratch_u16, uint16_t species, char *out, size_t out_cap) {
    if (out_cap == 0) return;
    out[0] = '\0';
    if (species == 0) return;

    // Determine active game language from PmlSystem + 0x308 (default 2 = English if null).
    uint32_t lang = 2;
    rt_call_original(c, PK_PML_GET_SYSTEM);
    uint64_t pml_sys = c->x[0];
    if (valid_guest_ptr(pml_sys)) {
        uint8_t l = *(const uint8_t *)(uintptr_t)(pml_sys + OFF_PMLSYS_LANG);
        if (l >= 1 && l <= 10) lang = l;
    }

    memset((void *)(uintptr_t)scratch_u16, 0, 32);
    c->x[0] = scratch_u16;
    c->x[1] = (uint64_t)species;
    c->x[2] = (uint64_t)lang;
    rt_call_original(c, PK_PML_GET_SPECIES_NAME);

    utf16_to_utf8((const uint16_t *)(uintptr_t)scratch_u16, 13, out, out_cap);
    if (out[0] == '\0') {
        snprintf(out, out_cap, "#%03u", (unsigned)species);
    }
}

// Read full display metadata of one PokemonParam on the game thread.
static bool guest_read_poke_info(Cpu *c, uint64_t scratch_u16, uint64_t param, NetTradePokeInfo *out) {
    memset(out, 0, sizeof(*out));
    if (!valid_guest_ptr(param)) return false;

    uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
    if (!valid_guest_ptr(core)) return false;

    c->x[0] = param;
    rt_call_original(c, PK_PARAM_GET_SPECIES);
    uint16_t species = (uint16_t)(c->x[0] & 0xFFFFu);
    if (species == 0) return false;

    c->x[0] = param;
    rt_call_original(c, PK_PARAM_GET_FORM);
    uint8_t form = (uint8_t)(c->x[0] & 0xFFu);

    c->x[0] = param;
    rt_call_original(c, PK_PARAM_GET_LEVEL);
    uint8_t level = (uint8_t)(c->x[0] & 0xFFu);

    c->x[0] = param;
    rt_call_original(c, PK_PARAM_GET_HP);
    uint16_t hp = (uint16_t)(c->x[0] & 0xFFFFu);

    c->x[0] = param;
    c->x[1] = 0;  // MaxHP
    rt_call_original(c, PK_PARAM_GET_STAT);
    uint16_t max_hp = (uint16_t)(c->x[0] & 0xFFFFu);

    c->x[0] = core;
    rt_call_original(c, PK_CORE_GET_CP);
    uint16_t cp = (uint16_t)(c->x[0] & 0xFFFFu);

    c->x[0] = param;
    rt_call_original(c, PK_PARAM_IS_SHINY);
    uint8_t shiny = (uint8_t)(c->x[0] & 1u);

    c->x[0] = core;
    rt_call_original(c, PK_CORE_IS_GENDERLESS);
    uint8_t genderless = (uint8_t)(c->x[0] & 1u);
    uint8_t gender = 2u;
    if (!genderless) {
        c->x[0] = core;
        rt_call_original(c, PK_CORE_IS_FEMALE);
        gender = (uint8_t)(c->x[0] & 1u);  // 0=male, 1=female
    }

    c->x[0] = param;
    rt_call_original(c, PK_PARAM_IS_NICKNAMED);
    uint8_t is_nick = (uint8_t)(c->x[0] & 1u);

    memset((void *)(uintptr_t)scratch_u16, 0, 32);
    c->x[0] = param;
    c->x[1] = scratch_u16;
    c->x[2] = 13;
    rt_call_original(c, PK_PARAM_GET_NICKNAME);
    utf16_to_utf8((const uint16_t *)(uintptr_t)scratch_u16, 13, out->nickname, sizeof(out->nickname));

    guest_get_species_name(c, scratch_u16, species, out->species_name, sizeof(out->species_name));
    if (out->nickname[0] == '\0') {
        snprintf(out->nickname, sizeof(out->nickname), "%s", out->species_name);
    }

    out->species = species;
    out->form = form;
    out->level = level;
    out->gender = gender;
    out->shiny = shiny;
    out->is_starter = ((species == 25 && form == 8) || (species == 133 && form == 1)) ? 1u : 0u;
    out->valid = 1u;
    out->hp = hp;
    out->max_hp = max_hp;
    out->cp = cp;
    out->is_nicknamed = is_nick;
    return true;
}

static void guest_refresh_local_party(Cpu *c, uint64_t party) {
    static int s_last_logged_count = -1;
    static uint16_t s_last_logged_sp[6] = {0};

    if (!valid_guest_ptr(party)) {
        if (s_last_logged_count != -2) {
            s_last_logged_count = -2;
            LOG("[net/trade] refresh: invalid party=0x%llx\n", (unsigned long long)party);
        }
        return;
    }

    uint8_t raw_count = *(const uint8_t *)(uintptr_t)(party + OFF_PARTY_COUNT);
    if (raw_count > 6) raw_count = 6;

    Cpu saved = *c;
    c->sp = (saved.sp - 0x180ull) & ~15ull;
    uint64_t scratch = c->sp + 0x20ull;

    NetTradePokeInfo snap[6];
    memset(snap, 0, sizeof(snap));
    int count = 0;

    for (int i = 0; i < (int)raw_count; i++) {
        uint64_t param = party_get_member_guest(c, party, (uint32_t)i);
        if (guest_read_poke_info(c, scratch, param, &snap[i])) {
            count = i + 1;
        } else if (s_last_logged_count != count) {
            uint64_t core = valid_guest_ptr(param) ? *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE) : 0;
            LOG("[net/trade] refresh[%d]: failed param=0x%llx core=0x%llx (party=0x%llx raw_count=%u)\n",
                i, (unsigned long long)param, (unsigned long long)core,
                (unsigned long long)party, (unsigned)raw_count);
        }
    }

    *c = saved;

    bool log_diff = (count != s_last_logged_count);
    for (int i = 0; i < 6; i++) {
        if (snap[i].species != s_last_logged_sp[i]) log_diff = true;
    }
    if (log_diff) {
        s_last_logged_count = count;
        for (int i = 0; i < 6; i++) s_last_logged_sp[i] = snap[i].species;
        LOG("[net/trade] Local party refreshed: count=%d (raw=%u party=0x%llx)\n",
            count, (unsigned)raw_count, (unsigned long long)party);
        for (int i = 0; i < count; i++) {
            LOG("[net/trade]   slot[%d]: species=%u form=%u lv=%u cp=%u hp=%u/%u starter=%u name='%s' nick='%s'\n",
                i, (unsigned)snap[i].species, (unsigned)snap[i].form, (unsigned)snap[i].level,
                (unsigned)snap[i].cp, (unsigned)snap[i].hp, (unsigned)snap[i].max_hp,
                (unsigned)snap[i].is_starter, snap[i].species_name, snap[i].nickname);
        }
    }

    bool send_now = false;
    NetTradeStatePkt pkt;

    pthread_mutex_lock(&g_tr_lock);
    bool offer_changed = false;
    if (g_local_slot >= 0 && g_local_slot < 6) {
        if (memcmp(&g_local_party[g_local_slot], &snap[g_local_slot], sizeof(NetTradePokeInfo)) != 0) {
            offer_changed = true;
        }
    }
    g_local_count = count;
    memcpy(g_local_party, snap, sizeof(snap));
    if (g_local_slot >= g_local_count || (g_local_slot >= 0 && !local_slot_tradable_locked())) {
        if (g_local_slot != -1) {
            g_local_slot = -1;
            g_local_ready = false;
            g_local_offer_rev = next_rev(g_local_offer_rev);
            offer_changed = true;
        }
    }
    if (g_local_open && (offer_changed || g_need_send_state)) {
        g_need_send_state = false;
        build_state_pkt_locked(&pkt);
        send_now = true;
    }
    pthread_mutex_unlock(&g_tr_lock);

    if (send_now) send_state_pkt(&pkt);
}

// ============================================================================
// Incoming TCP Packet Handlers (network thread)
// ============================================================================

static void on_pkt_trade_state(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len < sizeof(NetTradeStatePkt)) return;

    NetTradeStatePkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));
    pkt.offer.nickname[sizeof(pkt.offer.nickname) - 1] = '\0';
    pkt.offer.species_name[sizeof(pkt.offer.species_name) - 1] = '\0';

    bool send_state = false;
    NetTradeStatePkt reply;

    pthread_mutex_lock(&g_tr_lock);

    bool peer_rev_changed = (pkt.offer_rev != g_peer_offer_rev);
    bool peer_was_open = g_peer_open;

    g_peer_open = (pkt.open != 0);
    g_peer_in_battle = (pkt.in_battle != 0);
    g_peer_has_offer = (pkt.open != 0 && pkt.has_offer != 0 && pkt.offer.valid != 0 && pkt.offer.species != 0);
    g_peer_ready = (g_peer_has_offer && pkt.ready != 0 && !g_peer_in_battle);
    g_peer_offer_rev = pkt.offer_rev;
    g_peer_ack_local_rev = pkt.ack_peer_rev;
    if (g_peer_has_offer) {
        g_peer_offer = pkt.offer;
    } else {
        memset(&g_peer_offer, 0, sizeof(g_peer_offer));
    }

    // If peer closed menu or changed offer while we were ready, cancel our confirmation
    // (anti-bait-and-switch protection).
    if (g_phase == NET_TRADE_PHASE_OPEN) {
        if (g_local_ready && (!g_peer_open || !g_peer_has_offer || g_peer_in_battle ||
                              peer_rev_changed || g_local_ack_peer_rev != g_peer_offer_rev)) {
            g_local_ready = false;
            g_local_ack_peer_rev = 0;
            if (peer_rev_changed && g_peer_open) {
                set_status_locked("Tu compañero cambió su oferta. Vuelve a confirmar.", false, false);
            }
            build_state_pkt_locked(&reply);
            send_state = true;
        }
    }

    // When peer just opened their trade UI while ours is already open, re-send our current state
    // so they immediately see our offered Pokémon.
    if (!peer_was_open && g_peer_open && g_local_open && !send_state) {
        build_state_pkt_locked(&reply);
        send_state = true;
    }

    maybe_begin_exchange_locked();
    pthread_mutex_unlock(&g_tr_lock);

    if (send_state) send_state_pkt(&reply);
}

static void on_pkt_trade_data(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len < sizeof(NetTradeDataPkt)) return;

    NetTradeDataPkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));
    pkt.info.nickname[sizeof(pkt.info.nickname) - 1] = '\0';
    pkt.info.species_name[sizeof(pkt.info.species_name) - 1] = '\0';

    if (pkt.sender_rev == 0 || pkt.info.species == 0) return;

    pthread_mutex_lock(&g_tr_lock);
    if (pkt.expected_peer_rev == g_local_offer_rev) {
        memcpy(g_remote_pb7, pkt.pb7, PB7_FULL_SIZE);
        g_remote_data_info = pkt.info;
        g_remote_data_rev = pkt.sender_rev;
        g_remote_expected_rev = pkt.expected_peer_rev;
        g_remote_data_ready = true;
        LOG("[net/trade] Received PB7 payload (species=%u lv=%u sender_rev=%u expected_rev=%u)\n",
            (unsigned)pkt.info.species, (unsigned)pkt.info.level,
            (unsigned)pkt.sender_rev, (unsigned)pkt.expected_peer_rev);
    } else {
        LOG("[net/trade] Ignored stale PB7 payload (expected_rev=%u != local_rev=%u)\n",
            (unsigned)pkt.expected_peer_rev, (unsigned)g_local_offer_rev);
    }
    pthread_mutex_unlock(&g_tr_lock);
}

static void on_pkt_trade_ack(uint8_t type, const uint8_t *payload, uint32_t len) {
    (void)type;
    if (len < sizeof(NetTradeAckPkt)) return;
    NetTradeAckPkt pkt;
    memcpy(&pkt, payload, sizeof(pkt));
    LOG("[net/trade] Peer confirmed trade commit (completed_rev=%u peer_rev=%u)\n",
        (unsigned)pkt.completed_rev, (unsigned)pkt.peer_rev);
}

// ============================================================================
// Game-Thread Update & Atomic Swap Execution
// ============================================================================

static void guest_run_exchange_step(Cpu *c, uint64_t field_mgr, uint64_t party) {
    int slot = -1;
    uint16_t expected_species = 0;
    uint16_t ex_local_rev = 0;
    uint16_t ex_peer_rev = 0;
    bool need_send_pb7 = false;
    bool ready_to_commit = false;
    bool allow_evo = true;
    uint8_t remote_pb7[PB7_FULL_SIZE];
    NetTradePokeInfo local_info;
    NetTradePokeInfo remote_info;
    bool timed_out = false;

    uint64_t tnow = now_ms();

    pthread_mutex_lock(&g_tr_lock);
    if (g_phase == NET_TRADE_PHASE_EXCHANGING) {
        if (g_local_in_battle || !net_is_connected()) {
            g_phase = g_local_open ? NET_TRADE_PHASE_OPEN : NET_TRADE_PHASE_IDLE;
            g_local_ready = false;
            g_local_data_sent = false;
            g_remote_data_ready = false;
            set_status_locked("Intercambio cancelado (desconexión o combate).", true, false);
        } else if (tnow - g_exchange_start_ms > TRADE_EXCHANGE_TIMEOUT_MS) {
            timed_out = true;
            g_phase = g_local_open ? NET_TRADE_PHASE_OPEN : NET_TRADE_PHASE_IDLE;
            g_local_ready = false;
            g_local_data_sent = false;
            g_remote_data_ready = false;
            g_local_offer_rev = next_rev(g_local_offer_rev);
            set_status_locked("Tiempo de espera agotado al intercambiar. Inténtalo de nuevo.", true, false);
        } else {
            slot = g_local_slot;
            ex_local_rev = g_exchange_local_rev;
            ex_peer_rev = g_exchange_peer_rev;
            allow_evo = g_local_allow_evo;
            if (slot >= 0 && slot < 6) {
                local_info = g_local_party[slot];
                expected_species = local_info.species;
            }
            if (!g_local_data_sent) {
                need_send_pb7 = true;
            } else if (g_remote_data_ready &&
                       g_remote_data_rev == ex_peer_rev &&
                       g_remote_expected_rev == ex_local_rev) {
                memcpy(remote_pb7, g_remote_pb7, PB7_FULL_SIZE);
                remote_info = g_remote_data_info;
                ready_to_commit = true;
            }
        }
    }
    pthread_mutex_unlock(&g_tr_lock);

    if (timed_out) {
        NetTradeStatePkt st;
        pthread_mutex_lock(&g_tr_lock);
        build_state_pkt_locked(&st);
        pthread_mutex_unlock(&g_tr_lock);
        send_state_pkt(&st);
        return;
    }

    if (!need_send_pb7 && !ready_to_commit) return;
    if (!valid_guest_ptr(party) || slot < 0 || slot >= 6) return;

    uint8_t pcount = *(const uint8_t *)(uintptr_t)(party + OFF_PARTY_COUNT);
    if ((uint8_t)slot >= pcount) return;

    Cpu saved_slot = *c;
    c->sp = (saved_slot.sp - 0x80ull) & ~15ull;
    uint64_t param = party_get_member_guest(c, party, (uint32_t)slot);
    *c = saved_slot;
    if (!valid_guest_ptr(param)) return;
    uint64_t core = *(const uint64_t *)(uintptr_t)(param + OFF_PARAM_CORE);
    if (!valid_guest_ptr(core)) return;

    // Phase A: Serialize local Pokémon and transmit PB7 over reliable TCP.
    if (need_send_pb7) {
        Cpu saved = *c;
        uint64_t buf = (saved.sp - 0x180ull) & ~15ull;
        c->sp = buf;

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_SPECIES);
        uint16_t cur_sp = (uint16_t)(c->x[0] & 0xFFFFu);

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_FORM);
        uint8_t cur_form = (uint8_t)(c->x[0] & 0xFFu);

        bool is_starter = ((cur_sp == 25 && cur_form == 8) || (cur_sp == 133 && cur_form == 1));
        if (cur_sp == 0 || cur_sp != expected_species || is_starter) {
            *c = saved;
            NetTradeStatePkt st;
            pthread_mutex_lock(&g_tr_lock);
            g_phase = g_local_open ? NET_TRADE_PHASE_OPEN : NET_TRADE_PHASE_IDLE;
            g_local_ready = false;
            g_local_offer_rev = next_rev(g_local_offer_rev);
            set_status_locked("El Pokémon seleccionado cambió antes del intercambio.", true, false);
            build_state_pkt_locked(&st);
            pthread_mutex_unlock(&g_tr_lock);
            send_state_pkt(&st);
            return;
        }

        memset((void *)(uintptr_t)buf, 0, PB7_FULL_SIZE);
        c->x[0] = core;
        c->x[1] = buf;
        rt_call_original(c, PK_CORE_SERIALIZE);

        NetTradeDataPkt dpkt;
        memset(&dpkt, 0, sizeof(dpkt));
        dpkt.sender_rev = ex_local_rev;
        dpkt.expected_peer_rev = ex_peer_rev;
        memcpy(dpkt.pb7, (const void *)(uintptr_t)buf, PB7_FULL_SIZE);
        dpkt.info = local_info;

        *c = saved;

        int rc = net_send_reliable(PKT_TRADE_DATA, &dpkt, (uint32_t)sizeof(dpkt));
        if (rc != 0) {
            pthread_mutex_lock(&g_tr_lock);
            g_phase = g_local_open ? NET_TRADE_PHASE_OPEN : NET_TRADE_PHASE_IDLE;
            g_local_ready = false;
            set_status_locked("Error de red al enviar el Pokémon.", true, false);
            pthread_mutex_unlock(&g_tr_lock);
            return;
        }

        pthread_mutex_lock(&g_tr_lock);
        g_local_data_sent = true;
        // Check if peer's PB7 had already arrived!
        if (g_remote_data_ready &&
            g_remote_data_rev == ex_peer_rev &&
            g_remote_expected_rev == ex_local_rev) {
            memcpy(remote_pb7, g_remote_pb7, PB7_FULL_SIZE);
            remote_info = g_remote_data_info;
            ready_to_commit = true;
        }
        pthread_mutex_unlock(&g_tr_lock);

        LOG("[net/trade] Sent PB7 payload (slot=%d species=%u rev=%u -> peer_rev=%u)\n",
            slot, (unsigned)cur_sp, (unsigned)ex_local_rev, (unsigned)ex_peer_rev);
    }

    // Phase B: Both PB7 payloads exchanged — write received Pokémon into local party slot!
    if (ready_to_commit) {
        uint64_t save_cont = valid_guest_ptr(field_mgr)
            ? *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FIELDMGR_SAVE) : 0;
        uint64_t my_status = valid_guest_ptr(save_cont)
            ? *(const uint64_t *)(uintptr_t)(save_cont + OFF_SAVE_MYSTATUS) : 0;
        uint64_t zukan_work = valid_guest_ptr(save_cont)
            ? *(const uint64_t *)(uintptr_t)(save_cont + OFF_SAVE_ZUKAN) : 0;

        Cpu saved = *c;
        uint64_t buf = (saved.sp - 0x1C0ull) & ~15ull;
        uint64_t scratch_u16 = buf + 0x110ull;  // 32 bytes
        uint64_t evo_sp_addr = buf + 0x140ull;  // uint32_t out_species
        uint64_t evo_rt_addr = buf + 0x148ull;  // uint32_t out_route
        c->sp = buf;

        // 1. Deserialize remote PB7 into the traded party slot.
        memcpy((void *)(uintptr_t)buf, remote_pb7, PB7_FULL_SIZE);
        c->x[0] = core;
        c->x[1] = buf;
        rt_call_original(c, PK_CORE_DESERIALIZE);

        // 2. Update Handling Trainer (HT) & memories via game's native trade helper.
        if (valid_guest_ptr(my_status)) {
            c->x[0] = param;
            c->x[1] = my_status;
            rt_call_original(c, PK_TRADE_UPDATE_HT);
        }

        // 3. Register received Pokémon in Pokédex (ZukanWork).
        if (valid_guest_ptr(zukan_work)) {
            c->x[0] = zukan_work;
            c->x[1] = param;
            rt_call_original(c, PK_ZUKAN_REGISTER_CAUGHT);
        }

        // 4. Native post-trade reset + stat/CP recalculation (main_184.c:20883-20885).
        c->x[0] = param;
        rt_call_original(c, PK_PARAM_ON_TRADE_RECV);

        c->x[0] = param;
        rt_call_original(c, PK_PARAM_HEAL_CALC);

        // Read received species & localized name before checking trade evolution.
        c->x[0] = param;
        rt_call_original(c, PK_PARAM_GET_SPECIES);
        uint16_t recv_sp = (uint16_t)(c->x[0] & 0xFFFFu);

        char recv_name[48];
        guest_get_species_name(c, scratch_u16, recv_sp, recv_name, sizeof(recv_name));
        if (recv_name[0] == '\0' && remote_info.species_name[0] != '\0') {
            snprintf(recv_name, sizeof(recv_name), "%s", remote_info.species_name);
        }

        // 5. Optional Trade Evolution (Kadabra, Machoke, Graveler, Haunter).
        bool evolved = false;
        char evo_name[48];
        evo_name[0] = '\0';

        if (allow_evo && recv_sp != 0) {
            *(uint32_t *)(uintptr_t)evo_sp_addr = 0;
            *(uint32_t *)(uintptr_t)evo_rt_addr = 0;
            c->x[0] = param;
            c->x[1] = param;
            c->x[2] = evo_sp_addr;
            c->x[3] = evo_rt_addr;
            rt_call_original(c, PK_PARAM_CHECK_TRADE_EVO);

            uint32_t can_evo = (uint32_t)(c->x[0] & 1u);
            uint32_t new_sp = *(const uint32_t *)(uintptr_t)evo_sp_addr;
            uint32_t evo_rt = *(const uint32_t *)(uintptr_t)evo_rt_addr;
            if (can_evo && new_sp != 0 && new_sp != recv_sp) {
                c->x[0] = param;
                c->x[1] = (uint64_t)new_sp;
                c->x[2] = (uint64_t)evo_rt;
                rt_call_original(c, PK_PARAM_EVOLVE);

                if (valid_guest_ptr(zukan_work)) {
                    c->x[0] = zukan_work;
                    c->x[1] = param;
                    rt_call_original(c, PK_ZUKAN_REGISTER_CAUGHT);
                }

                guest_get_species_name(c, scratch_u16, (uint16_t)new_sp, evo_name, sizeof(evo_name));
                evolved = true;
                LOG("[net/trade] Trade evolution triggered: %u (%s) -> %u (%s)\n",
                    (unsigned)recv_sp, recv_name, (unsigned)new_sp, evo_name);
            }
        }

        *c = saved;

        // Send completion ACK.
        NetTradeAckPkt ack;
        ack.completed_rev = ex_local_rev;
        ack.peer_rev = ex_peer_rev;
        ack.reserved = 0;
        net_send_reliable(PKT_TRADE_ACK, &ack, (uint32_t)sizeof(ack));

        // Reset trade state back to OPEN with fresh revision and success message.
        char done_msg[192];
        if (evolved) {
            snprintf(done_msg, sizeof(done_msg),
                     "¡Intercambio completado! Recibiste a %s y evolucionó a %s.",
                     recv_name, evo_name);
        } else {
            snprintf(done_msg, sizeof(done_msg),
                     "¡Intercambio completado! Recibiste a %s (Nv. %u).",
                     recv_name, (unsigned)remote_info.level);
        }

        pthread_mutex_lock(&g_tr_lock);
        g_phase = g_local_open ? NET_TRADE_PHASE_OPEN : NET_TRADE_PHASE_IDLE;
        g_local_ready = false;
        g_peer_ready = false;
        g_local_ack_peer_rev = 0;
        g_local_data_sent = false;
        g_remote_data_ready = false;
        g_remote_data_rev = 0;
        g_remote_expected_rev = 0;
        g_local_offer_rev = next_rev(g_local_offer_rev);
        g_need_party_refresh = true;
        g_need_send_state = true;
        g_last_trade.seq++;
        snprintf(g_last_trade.sent_name, sizeof(g_last_trade.sent_name), "%s",
                 local_info.nickname[0] ? local_info.nickname : local_info.species_name);
        g_last_trade.sent_level = local_info.level;
        g_last_trade.sent_shiny = local_info.shiny;
        snprintf(g_last_trade.recv_name, sizeof(g_last_trade.recv_name), "%s", recv_name);
        g_last_trade.recv_level = remote_info.level;
        g_last_trade.recv_shiny = remote_info.shiny;
        g_last_trade.recv_form = remote_info.form;
        g_last_trade.evolved = evolved ? 1u : 0u;
        snprintf(g_last_trade.evo_name, sizeof(g_last_trade.evo_name), "%s", evo_name);
        set_status_locked(done_msg, false, true);
        pthread_mutex_unlock(&g_tr_lock);

        LOG("[net/trade] Trade committed in slot %d: %s\n", slot, done_msg);

        // Immediately refresh party snapshot so UI displays the new/evolved Pokémon right away.
        guest_refresh_local_party(c, party);
    }
}

void net_trade_on_field_update(Cpu *c, uint64_t field_sys) {
    if (!g_configured) return;

    uint64_t tnow = now_ms();
    bool connected = net_is_connected();
    bool in_battle = net_battle_is_active() || net_battle_has_pending();

    bool send_state = false;
    NetTradeStatePkt st;
    bool should_refresh = false;
    bool in_exchange = false;

    pthread_mutex_lock(&g_tr_lock);
    g_last_field_ms = tnow;

    if (!connected && g_was_connected) {
        clear_peer_state_locked();
        if (g_local_open) {
            set_status_locked("Compañero desconectado.", true, false);
        }
    } else if (connected && !g_was_connected && g_local_open) {
        g_need_send_state = true;
    }
    g_was_connected = connected;

    if (in_battle != g_local_in_battle) {
        g_local_in_battle = in_battle;
        if (in_battle && g_local_ready) {
            g_local_ready = false;
            g_local_ack_peer_rev = 0;
        }
        if (g_local_open && connected) {
            build_state_pkt_locked(&st);
            send_state = true;
        }
    }

    if (!in_battle) {
        uint64_t interval = g_local_open ? 500u : 1000u;
        if (g_need_party_refresh || (tnow - g_last_party_refresh_ms >= interval)) {
            g_need_party_refresh = false;
            g_last_party_refresh_ms = tnow;
            should_refresh = true;
        }
    }
    in_exchange = (g_phase == NET_TRADE_PHASE_EXCHANGING);

    if (!should_refresh && g_need_send_state && connected) {
        g_need_send_state = false;
        build_state_pkt_locked(&st);
        send_state = true;
    }
    pthread_mutex_unlock(&g_tr_lock);

    if (send_state) send_state_pkt(&st);

    if (!valid_guest_ptr(field_sys)) return;
    uint64_t field_mgr = *(const uint64_t *)(uintptr_t)(field_sys + OFF_FIELDSYS_MGR);
    if (!valid_guest_ptr(field_mgr)) return;
    uint64_t party = *(const uint64_t *)(uintptr_t)(field_mgr + OFF_FIELDMGR_PARTY);
    if (!valid_guest_ptr(party)) return;

    if (should_refresh && !in_exchange) {
        guest_refresh_local_party(c, party);
    }

    if (in_exchange && !in_battle) {
        guest_run_exchange_step(c, field_mgr, party);
    }
}

// ============================================================================
// Thread-Safe UI API (called from runtime/ui/menu.mm)
// ============================================================================

void net_trade_get_snapshot(NetTradeUiSnapshot *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    uint64_t tnow = now_ms();
    bool connected = net_is_connected();

    pthread_mutex_lock(&g_tr_lock);
    if (!connected && g_was_connected) {
        clear_peer_state_locked();
        g_was_connected = false;
    }

    out->connected = connected;
    out->is_host = net_is_host();
    out->in_field = (g_last_field_ms != 0 && (tnow - g_last_field_ms) < 2000u);
    out->in_battle = g_local_in_battle || net_battle_is_active() || net_battle_has_pending();
    out->peer_in_battle = g_peer_in_battle;
    out->phase = g_phase;

    out->local_count = g_local_count;
    memcpy(out->local_party, g_local_party, sizeof(g_local_party));
    out->local_selected_slot = g_local_slot;
    out->local_ready = g_local_ready;
    out->local_allow_evo = g_local_allow_evo;

    out->peer_open = g_peer_open;
    out->peer_has_offer = g_peer_has_offer;
    out->peer_ready = g_peer_ready;
    out->peer_offer = g_peer_offer;

    out->status_is_error = g_status_is_error;
    out->status_is_success = g_status_is_success;
    snprintf(out->status_msg, sizeof(out->status_msg), "%s", g_status_msg);
    out->last_trade = g_last_trade;
    pthread_mutex_unlock(&g_tr_lock);
}

void net_trade_set_open(bool open) {
    NetTradeStatePkt pkt;
    bool should_send = false;

    pthread_mutex_lock(&g_tr_lock);
    if (g_local_open != open) {
        g_local_open = open;
        if (open) {
            g_phase = NET_TRADE_PHASE_OPEN;
            g_local_ready = false;
            g_local_ack_peer_rev = 0;
            g_need_party_refresh = true;
            g_status_is_error = false;
            g_status_is_success = false;
            g_status_msg[0] = '\0';
        } else {
            g_phase = NET_TRADE_PHASE_IDLE;
            g_local_ready = false;
            g_local_ack_peer_rev = 0;
            g_local_data_sent = false;
            g_remote_data_ready = false;
        }
        build_state_pkt_locked(&pkt);
        should_send = true;
    }
    pthread_mutex_unlock(&g_tr_lock);

    if (should_send) send_state_pkt(&pkt);
}

void net_trade_select_slot(int slot) {
    NetTradeStatePkt pkt;
    bool should_send = false;

    pthread_mutex_lock(&g_tr_lock);
    if (g_phase == NET_TRADE_PHASE_OPEN && slot >= 0 && slot < g_local_count && slot < 6) {
        const NetTradePokeInfo *p = &g_local_party[slot];
        if (p->valid && p->species != 0 && !p->is_starter && slot != g_local_slot) {
            g_local_slot = slot;
            g_local_ready = false;
            g_local_ack_peer_rev = 0;
            g_local_offer_rev = next_rev(g_local_offer_rev);
            g_status_is_error = false;
            g_status_is_success = false;
            g_status_msg[0] = '\0';
            build_state_pkt_locked(&pkt);
            should_send = true;
        }
    }
    pthread_mutex_unlock(&g_tr_lock);

    if (should_send) send_state_pkt(&pkt);
}

void net_trade_set_ready(bool ready) {
    NetTradeStatePkt pkt;
    bool should_send = false;

    pthread_mutex_lock(&g_tr_lock);
    if (g_phase == NET_TRADE_PHASE_OPEN && g_local_open) {
        if (ready) {
            if (net_is_connected() && !g_local_in_battle && !g_peer_in_battle &&
                local_slot_tradable_locked() && g_peer_open && g_peer_has_offer && g_peer_offer_rev != 0) {
                g_local_ready = true;
                g_local_ack_peer_rev = g_peer_offer_rev;
                g_status_is_error = false;
                g_status_is_success = false;
                g_status_msg[0] = '\0';
                build_state_pkt_locked(&pkt);
                should_send = true;
                maybe_begin_exchange_locked();
            }
        } else if (g_local_ready) {
            g_local_ready = false;
            g_local_ack_peer_rev = 0;
            build_state_pkt_locked(&pkt);
            should_send = true;
        }
    }
    pthread_mutex_unlock(&g_tr_lock);

    if (should_send) send_state_pkt(&pkt);
}

void net_trade_set_allow_evo(bool allow) {
    NetTradeStatePkt pkt;
    bool should_send = false;

    pthread_mutex_lock(&g_tr_lock);
    if (g_local_allow_evo != allow) {
        g_local_allow_evo = allow;
        if (g_local_open) {
            build_state_pkt_locked(&pkt);
            should_send = true;
        }
    }
    pthread_mutex_unlock(&g_tr_lock);

    if (should_send) send_state_pkt(&pkt);
}

bool net_trade_has_peer_invite(void) {
    if (!net_is_connected()) return false;
    pthread_mutex_lock(&g_tr_lock);
    bool invite = g_peer_open && !g_local_open;
    pthread_mutex_unlock(&g_tr_lock);
    return invite;
}

// ============================================================================
// Lifecycle & Reset
// ============================================================================

static void net_trade_reset(void) {
    pthread_mutex_lock(&g_tr_lock);
    g_was_connected = false;
    g_last_field_ms = 0;
    g_last_party_refresh_ms = 0;
    g_need_party_refresh = true;
    g_need_send_state = false;
    g_phase = NET_TRADE_PHASE_IDLE;
    g_local_open = false;
    g_local_in_battle = false;
    g_local_ready = false;
    g_local_count = 0;
    g_local_slot = -1;
    memset(g_local_party, 0, sizeof(g_local_party));
    g_local_offer_rev = 1;
    g_local_ack_peer_rev = 0;
    clear_peer_state_locked();
    set_status_locked(NULL, false, false);
    memset(&g_last_trade, 0, sizeof(g_last_trade));
    pthread_mutex_unlock(&g_tr_lock);
}
RT_ON_RESET(net_trade_reset);

void net_trade_configure(void) {
    if (g_configured) return;
    g_configured = true;
    net_register_handler(PKT_TRADE_STATE, on_pkt_trade_state);
    net_register_handler(PKT_TRADE_DATA, on_pkt_trade_data);
    net_register_handler(PKT_TRADE_ACK, on_pkt_trade_ack);
    LOG("[net/trade] Online Pokemon trade subsystem configured (toggle with F8)\n");
}
