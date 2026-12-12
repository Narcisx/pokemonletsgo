// Post-Elite Four Static Legendary, Mythical & Ultra Beast Rotation (National Dex).
// After capturing Articuno/Zapdos/Moltres/Mewtwo, each subsequent Elite Four clear
// respawns their 4 static shrines with the next uncaptured Legendary/Mythical/UB (151..807).
#pragma once
#include <stdint.h>
#include "cpu.h"

typedef int (*NatDexLegHookFn)(Cpu *c, uint64_t addr);

// Registers the 3 Pikachu 1.0.0 hooks via the caller's add_hook_entry callback.
void natdex_legendaries_register_pikachu_100(void (*add_hook)(uint64_t addr, NatDexLegHookFn fn));
