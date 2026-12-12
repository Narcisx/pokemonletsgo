// Host-authoritative overworld wild Pokemon (SymbolEncount) synchronization.
#pragma once

#include <stdint.h>

#include "../hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WILD_UDP_MAGIC 0x574C4447u  // 'G','D','L','W'

// Register wild-Pokemon sync packet handlers and guest function hooks.
void net_wild_configure(void);

// Called every frame from net_overworld's FIELD_UPDATE observer on the game thread.
void net_wild_on_field_update(Cpu *c, uint64_t field_sys);

// Called from net_overworld's UDP receive callback when magic == WILD_UDP_MAGIC.
void net_wild_on_udp(const uint8_t *data, uint32_t len);

#ifdef __cplusplus
}
#endif
