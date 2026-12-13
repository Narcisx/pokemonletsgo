// Online co-op networking core (Host/Client over Winsock2 / POSIX sockets).
// Reads coop.ini (mode=off|host|client, ip=..., port=7777) and maintains a
// non-blocking reliable TCP connection with 2-second ping/pong heartbeats.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NET_MAGIC   0x4C47u  // 'L','G'
#define NET_VERSION 1u
#define NET_MAX_PAYLOAD 65536u

typedef enum NetMode {
    NET_MODE_OFF = 0,
    NET_MODE_HOST = 1,
    NET_MODE_CLIENT = 2
} NetMode;

typedef enum NetPktType {
    PKT_HELLO          = 1,
    PKT_PING           = 2,
    PKT_PONG           = 3,
    PKT_BATTLE_START   = 10,
    PKT_BATTLE_ACCEPT  = 11,
    PKT_BATTLE_ACTION  = 12,
    PKT_EVENT_START    = 13,
    PKT_DIALOG_ADVANCE = 14,
    PKT_TRADE_STATE    = 15,
    PKT_TRADE_DATA     = 16,
    PKT_TRADE_ACK      = 17,
    PKT_PVP_STATE      = 18,
    PKT_PVP_START      = 19,
    PKT_PVP_ACCEPT     = 20,
    PKT_FOLLOW_POKE    = 21,
    PKT_WILD_SPAWN     = 22,
    PKT_WILD_DESPAWN   = 23,
    PKT_WILD_CLAIM     = 24,
    PKT_WILD_SYNC_REQ  = 25,
    PKT_SEED_CHECK     = 26,
    PKT_DRESSUP        = 27,
    PKT_TRAINER_FLAG   = 28
} NetPktType;

typedef struct NetPktHeader {
    uint16_t magic;        // NET_MAGIC
    uint8_t  version;      // NET_VERSION
    uint8_t  type;         // NetPktType
    uint32_t payload_len;  // bytes following this 8-byte header
} NetPktHeader;

_Static_assert(sizeof(NetPktHeader) == 8, "NetPktHeader must be 8 bytes");

typedef void (*NetPktHandler)(uint8_t type, const uint8_t *payload, uint32_t len);
typedef void (*NetUdpHandler)(const uint8_t *data, uint32_t len);

// Initialize networking from coop.ini (or LARECOMP_COOP_* env overrides).
// Safe to call once at startup; does nothing if mode=off.
void net_core_init(void);

// Stop background thread and close sockets cleanly.
void net_core_shutdown(void);

// Query current state (thread-safe).
NetMode net_get_mode(void);
bool net_is_enabled(void);
bool net_is_host(void);
bool net_is_connected(void);
uint16_t net_get_port(void);
const char *net_get_peer_ip(void);

// Returns true while a Randomizer seed mismatch warning with the co-op peer should be displayed.
bool net_get_seed_mismatch(char *local_out, size_t lcap, char *remote_out, size_t rcap);

// Send a framed packet over the reliable TCP channel.
// Returns 0 on success, -1 if not connected or on send error.
int net_send_reliable(uint8_t type, const void *payload, uint32_t len);

// Register a callback for incoming reliable packets of a given type.
void net_register_handler(uint8_t type, NetPktHandler fn);

// Unreliable UDP channel (20Hz overworld state).
// Returns 0 on success, -1 if peer UDP endpoint is not ready or on error.
int net_send_udp(const void *data, uint32_t len);

// Register a callback for incoming UDP datagrams.
void net_set_udp_handler(NetUdpHandler fn);

#ifdef __cplusplus
}
#endif
