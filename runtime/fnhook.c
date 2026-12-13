// Guest function hooks. Every generated function starts with FN_ENTER (runtime/cpu.h); while g_fnhook is set it
// calls rt_fnhook first, and a hook that returns 1 has handled the call - the guest function returns at once (the
// hook sets x0 etc. as the function would). rt_call_original runs the game's own function from inside a hook
// (wrapping). Cost when no hook is registered: one predictable branch per call.
//
// Investigation (docs/MODO-BATALHA.md): LARECOMP_HOOK_DUMP="<addr>:<arg>,<arg>...[;<addr>:...]" logs, the first
// LARECOMP_HOOK_DUMP_MAX (default 4) times each function is entered, the registers x0..x7 and the memory the args
// name: "x2:30" = 0x30 bytes at x2, "*x0:400" = 0x400 bytes at the pointer stored at x0 ("*x0+8:400": at x0 + 8). LARECOMP_HOOK_DUMP_FRAMES=
// <first>-<last> limits it to those presents (the count then starts there).
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "gamesetup.h"
#include "hle.h"
#include "mods.h"
#include "natdex_legendaries.h"

volatile int g_fnhook;

typedef int (*FnHook)(Cpu *c, uint64_t addr);
typedef void (*FnObserver)(Cpu *c, uint64_t addr);
#define NHOOK 1024
#define MAX_HOOK_CHAIN 4
static struct {
    uint64_t addr;
    FnHook fns[MAX_HOOK_CHAIN];
    int nfns;
    FnObserver obs[MAX_HOOK_CHAIN];
    int nobs;
    FnObserver post_obs[MAX_HOOK_CHAIN];
    int npost;
} hooks[NHOOK];
static __thread uint64_t bypass;  // rt_call_original: the next entry of this function is the original running

// The runtime's hooks are written with addresses of Let's Go Eevee 1.0.0's main (the build the research was done on,
// docs/). The same functions in the other known builds, found by tools/addrmap.py (the code matches instruction by
// instruction, struct offsets included): each registration is kept as written and the hook table is rebuilt for the
// running build (rt_fnhook_set_build, before each boot; an unknown build gets none). Hooks at addresses the user gave
// (LARECOMP_HOOK_DUMP) are taken as they are.
static const uint64_t k_pikachu_100[][2] = {
    {0x700011ece0, 0x700011ecb0}, {0x700011ee50, 0x700011ee20}, {0x700017f0a0, 0x700017f070},
    {0x70002185d0, 0x70002185a0}, {0x70002186a0, 0x7000218670}, {0x7000289ac0, 0x7000289a90},
    {0x7000289b40, 0x7000289b10}, {0x7000289f60, 0x7000289f30}, {0x7000289fd0, 0x7000289fa0},
    {0x700028bb60, 0x700028bb30}, {0x700028ef70, 0x700028ef40}, {0x70002bad00, 0x70002bacd0},
    {0x70002f60c0, 0x70002f6090}, {0x70002f65d0, 0x70002f65a0}, {0x70002f78d0, 0x70002f78a0},
    {0x70002f8bb0, 0x70002f8b80}, {0x70003058f0, 0x70003058c0}, {0x7000305a98, 0x7000305a68},
    {0x7000305ad0, 0x7000305aa0}, {0x70006237b0, 0x7000623750}, {0x7000641190, 0x7000641130},
    {0x7000663660, 0x7000663600}, {0x7000664cd0, 0x7000664c70},
    {0x70002462e0, 0x70002462b0}, {0x7000197e90, 0x7000197e60}, {0x7000198b20, 0x7000198af0},
    {0x700021b720, 0x700021b6f0}, {0x700020b810, 0x700020b7e0},  // (fps60.c: the walking at 60 / 120 fps)
    {0x70000395f0, 0x70000395f0}, {0x7000039600, 0x7000039600}, {0x700004eb50, 0x700004eb50},  // (same place)
    {0x7000180a20, 0x70001809f0}, {0x7000180a70, 0x7000180a40},  // (cutscene.c: the natives EvCameraStart / End)
    // (wildbattle.c: catching during the battle)
    {0x700028be80, 0x700028be50}, {0x70001afc00, 0x70001afbd0}, {0x700031a0e0, 0x700031a0b0}, {0x7000368330, 0x70003682d0},
    {0x70006786b0, 0x7000678650}, {0x700071dfd0, 0x700071df70}, {0x70007dcb00, 0x70007dcb30}, {0x7000919970, 0x70009199a0},
    {0x70009e2490, 0x70009e24a0}, {0x70009e4280, 0x70009e4290}, {0x7000ab1670, 0x7000ab1680}, {0x7000ab1af0, 0x7000ab1b00},
    {0x7000ab1e80, 0x7000ab1e90}, {0x7000ab2730, 0x7000ab2740}, {0x7000ab49f0, 0x7000ab4a00}, {0x7000ab4a20, 0x7000ab4a30},
    {0x7000ab4a30, 0x7000ab4a40}, {0x7000ab4a50, 0x7000ab4a60}, {0x700028c770, 0x700028c740}, {0x70009d8ae0, 0x70009d8af0},
    {0x70007de080, 0x70007de0b0}, {0x7000a5c350, 0x7000a5c360}, {0x7000aaf230, 0x7000aaf240}, {0x7000319bc0, 0x7000319b90}, {0x70007de440, 0x70007de470}, {0x70009f7300, 0x70009f7310},
    {0x7000a7e090, 0x7000a7e0a0}, {0x7000a99b40, 0x7000a99b50}, {0x7000a9c700, 0x7000a9c710}, {0x700016d060, 0x700016d030}, {0x700017f280, 0x700017f250},
    {0x700001b420, 0x700001b420}, {0x700001b910, 0x700001b910}, {0x700001b970, 0x700001b970}, {0x7000032260, 0x7000032260}, {0x700002664c, 0x700002664c},  // (file_heap.c: the game's heaps, file reads)
    {0x700017a7f0, 0x700017a7c0},  // (net_overworld.c: EventSystem::StartScript — NPC talks & cutscenes)
    {0x7000a5a180, 0x7000a5a190}, {0x7000a5ab70, 0x7000a5ab80},  // (net_battle.c: BTL_CLIENT::actSelect_Root & actSelect_NextPos)
    {0x700013f2a0, 0x700013f270},  // (net_battle.c: InputManager::GetPad — routes J2 battle UI input to P1 keyboard/pad on Client)
    {0x70009e8a50, 0x70009e8a60},  // (net_battle.c: BtlRandom::Initialize() — deterministic co-op battle & AI RNG seed)
    {0x7000a5c9a0, 0x7000a5c9b0},  // (net_battle.c: BTL_CLIENT::aiDecisionToAction — blocks enemy friendly fire in 2v2 co-op)
    {0x7000a7e130, 0x7000a7e140},  // (net_battle.c: BattleView::GetRule — returns rule=3 (2P Co-op) for 2-trainer battle view in 2v2)
    {0x7000a6e7a0, 0x7000a6e7b0},  // (net_battle.c: BattleView::GetCommMode vtable+0x700 — flips Client PvP 3D trainer avatars via ViewPosToBtlPos)
    {0x7000a6e860, 0x7000a6e870},  // (net_battle.c: BattleView::IsMultiBattle vtable+0x718 — enables trainer loop slot 2 for J2 in 2v2)
    {0x70009d4d60, 0x70009d4d70},  // (net_battle.c: BTL_MAIN::InitTrainers — populates BTL_TRAINER_INFO[0..1] in 1v1/2v2 trainer battles; PvP MyStatus + swap)
    {0x70009d66c0, 0x70009d66d0},  // (net_battle.c: BTL_MAIN::InitPokeCons — runs after f_70009d6490; swaps slot 0/2 trainer info on Client + sets Support Trainer ally)
    {0x7000a54ce0, 0x7000a54cf0},  // (net_battle.c: BtlUtil::IsAIClient — marks clientID=0 as AI proxy on Client in Multi Battle)
    {0x7000a566c0, 0x7000a566d0},  // (net_battle.c: BTL_CLIENT::SendReply — captures local human turn/switch replies for TCP sync)
    {0x7000a577f0, 0x7000a57800},  // (net_battle.c: BTL_CLIENT::AI_ActSelect — injects remote peer's turn action (req 2) into AI proxy)
    {0x7000a58000, 0x7000a58010},  // (net_battle.c: BTL_CLIENT::AI_PokeIn — injects remote peer's switch-in (req 4/5) into AI proxy)
    {0x7000288da0, 0x7000288d70},  // (net_overworld.c: 2P Drop-Out Event OnUpdate — skips beam-up animation & freeze)
    {0x70003180a0, 0x7000318070},  // (net_overworld.c: 2P Drop-In Event OnUpdate — skips sky-drop animation & freeze)
    {0x70002901a0, 0x7000290170},  // (net_overworld.c: Field::RequestMapChange — native Case A & Case B co-op warp)
    {0x7000245020, 0x7000244ff0},  // (net_overworld.c: GetFollowPokemonParam — syncs P2's actual following Pokemon)
    {0x70002fe0f0, 0x70002fe0c0},  // (net_wild.c: WildSpawnGround — suppress local random ground/water wilds on Client)
    {0x7000300fa0, 0x7000300f70},  // (net_wild.c: WildSpawnSky — suppress local random sky wilds on Client)
    {0x7000237e50, 0x7000237e20},  // (net_wild.c: EncountPokemon alert AI — suppress on Client-mirrored wilds)
    {0x70002383f0, 0x70002383c0},  // (net_wild.c: EncountPokemon proximity AI — suppress on Client-mirrored wilds)
    {0x7000238910, 0x70002388e0},  // (net_wild.c: EncountPokemon idle wander AI — suppress on Client-mirrored wilds)
    {0x70003624f0, 0x7000362490},  // (mouse_ui.c: UIKit::Page::Update — direct mouse/touch hover & click on native UI)
    {0x700034aa00, 0x700034a9a0},  // (mouse_ui.c: UIKitSelectable::SetFocus — focus clicked/hovered UI widget)
    {0x7000357150, 0x70003570f0},  // (mouse_ui.c: UIKit::ScrollList::OnChildDecided — sync ScrollList cursor & guard NULL cell)
    {0x7000355e40, 0x7000355de0},  // (mouse_ui.c: UIKit::ScrollList::SetCursor — sync ScrollList cursor on hover/click)
    {0x70001c41e0, 0x70001c41b0},  // (net_battle.c: FlagWork::SetFlag — sync defeated trainer flags across co-op peers)
    {0x70002768e0, 0x70002768b0},  // (net_battle.c: FieldTrainerObject::IsPlayerInSight — discover map trainer defeated flag hashes)
};
// Let's Go Eevee 1.0.2 (the update: the code moved by up to -0x130; the data, globals and GOT slots are where they
// were). The four not unique by addrmap (two destructors, the factory, the frame constructor) by their neighbours' offset,
// checked instruction by instruction.
static const uint64_t k_eevee_102[][2] = {
    {0x70000395f0, 0x70000395f0}, {0x7000039600, 0x7000039600}, {0x700004eb50, 0x700004eb50}, {0x700011ece0, 0x700011ece0},
    {0x700011ee50, 0x700011ee50}, {0x700016d060, 0x700016cff0}, {0x700017f0a0, 0x700017f030}, {0x700017f280, 0x700017f210},
    {0x70001809f0, 0x7000180980}, {0x7000180a20, 0x70001809b0}, {0x7000180a40, 0x70001809d0}, {0x7000180a70, 0x7000180a00},
    {0x7000197e90, 0x7000197e20}, {0x7000198b20, 0x7000198ab0}, {0x70001afc00, 0x70001afb90}, {0x700020b810, 0x700020b6e0},
    {0x70002185d0, 0x70002184a0}, {0x70002186a0, 0x7000218570}, {0x700021b720, 0x700021b5f0}, {0x7000245020, 0x7000244ef0}, {0x70002462e0, 0x70002461b0},
    {0x7000289ac0, 0x7000289990}, {0x7000289b40, 0x7000289a10}, {0x7000289f60, 0x7000289e30}, {0x7000289fd0, 0x7000289ea0},
    {0x700028bb60, 0x700028ba30}, {0x700028be80, 0x700028bd50}, {0x700028c770, 0x700028c640}, {0x700028ef70, 0x700028ee40},
    {0x70002901a0, 0x7000290070},  // (net_overworld.c: Field::RequestMapChange — native Case A & Case B co-op warp)
    {0x70002bad00, 0x70002babd0}, {0x70002f60c0, 0x70002f5f90}, {0x70002f65d0, 0x70002f64a0}, {0x70002f78d0, 0x70002f77a0},
    {0x70002f8bb0, 0x70002f8a80}, {0x70003058f0, 0x70003057c0}, {0x7000305a98, 0x7000305968}, {0x7000305ad0, 0x70003059a0},
    {0x7000319bc0, 0x7000319a90}, {0x700031a0e0, 0x7000319fb0}, {0x7000368330, 0x7000368200}, {0x70006237b0, 0x7000623680},
    {0x7000641190, 0x7000641060}, {0x7000663660, 0x7000663530}, {0x7000664cd0, 0x7000664ba0}, {0x70006786b0, 0x7000678580},
    {0x700071dfd0, 0x700071dea0}, {0x70007dcb00, 0x70007dc9d0}, {0x70007de080, 0x70007ddf50}, {0x70007de440, 0x70007de310},
    {0x70009114b0, 0x7000911380}, {0x7000912640, 0x7000912510}, {0x7000919970, 0x7000919840}, {0x70009d8ae0, 0x70009d8a20},
    {0x70009e2490, 0x70009e23d0}, {0x70009e4280, 0x70009e41c0}, {0x70009f7300, 0x70009f7240}, {0x7000a5c350, 0x7000a5c290},
    {0x7000a7e090, 0x7000a7dfd0}, {0x7000a99b40, 0x7000a99a80}, {0x7000a9c700, 0x7000a9c640}, {0x7000aaac10, 0x7000aaab50},
    {0x7000aaf230, 0x7000aaf170}, {0x7000ab1670, 0x7000ab15b0}, {0x7000ab1af0, 0x7000ab1a30}, {0x7000ab1e80, 0x7000ab1dc0},
    {0x7000ab2730, 0x7000ab2670}, {0x7000ab49f0, 0x7000ab4930}, {0x7000ab4a20, 0x7000ab4960}, {0x7000ab4a30, 0x7000ab4970},
    {0x7000ab4a50, 0x7000ab4990},
};
static int g_build = -1;  // GAME_BUILD_* (runtime/gamesetup.h); -1 before the first boot

// The running build's table (NULL: Eevee 1.0.0 itself, or a build without one)
static const uint64_t (*build_table(size_t *n))[2] {
#define TABLE(t) (*n = sizeof t / sizeof *t, t)
    if (g_build == GAME_BUILD_PIKACHU_100) return TABLE(k_pikachu_100);
    if (g_build == GAME_BUILD_EEVEE_102) return TABLE(k_eevee_102);
#undef TABLE
    *n = 0;
    return NULL;
}

uint64_t rt_addr(uint64_t eevee) {
    if (g_build == GAME_BUILD_EEVEE_100 || g_build < 0) return eevee;
    size_t n;
    const uint64_t (*t)[2] = build_table(&n);
    for (size_t i = 0; i < n; i++)
        if (t[i][0] == eevee) return t[i][1];
    return 0;
}

#define NREG 256
static struct {
    uint64_t addr;
    FnHook fns[MAX_HOOK_CHAIN];
    int nfns;
    FnObserver obs[MAX_HOOK_CHAIN];
    int nobs;
    FnObserver post_obs[MAX_HOOK_CHAIN];
    int npost;
    bool user;
} regs[NREG];
static int nregs;

static void chain_add_fn(FnHook *arr, int *cnt, FnHook fn) {
    if (!fn) return;
    for (int i = 0; i < *cnt; i++) if (arr[i] == fn) return;
    if (*cnt >= MAX_HOOK_CHAIN) { LOG("[fnhook] hook chain full\n"); return; }
    arr[*cnt] = fn;
    atomic_thread_fence(memory_order_release);
    (*cnt)++;
}

static void chain_add_obs(FnObserver *arr, int *cnt, FnObserver ob) {
    if (!ob) return;
    for (int i = 0; i < *cnt; i++) if (arr[i] == ob) return;
    if (*cnt >= MAX_HOOK_CHAIN) { LOG("[fnhook] observer chain full\n"); return; }
    arr[*cnt] = ob;
    atomic_thread_fence(memory_order_release);
    (*cnt)++;
}

static void add_hook_entry(uint64_t addr, FnHook fn, FnObserver obs, FnObserver post_obs) {
    if (!addr) return;
    uint32_t s = (uint32_t)((addr >> 2) * 0x9E3779B1u) & (NHOOK - 1);
    while (hooks[s].addr && hooks[s].addr != addr) s = (s + 1) & (NHOOK - 1);
    // (the function before the address: hooks are also added while the game runs - the F12 menu's frame rate - and a
    // thread looking the slot up must not find the address without its function)
    chain_add_fn(hooks[s].fns, &hooks[s].nfns, fn);
    chain_add_obs(hooks[s].obs, &hooks[s].nobs, obs);
    chain_add_obs(hooks[s].post_obs, &hooks[s].npost, post_obs);
    atomic_thread_fence(memory_order_release);
    hooks[s].addr = addr;
    g_fnhook = 1;
}

static void reg(uint64_t addr, FnHook fn, FnObserver obs, FnObserver post_obs, bool user) {
    for (int i = 0; i < nregs; i++) {
        if (regs[i].addr == addr && regs[i].user == user) {
            chain_add_fn(regs[i].fns, &regs[i].nfns, fn);
            chain_add_obs(regs[i].obs, &regs[i].nobs, obs);
            chain_add_obs(regs[i].post_obs, &regs[i].npost, post_obs);
            goto add;
        }
    }
    if (nregs == NREG) { LOG("[fnhook] too many hooks\n"); return; }
    memset(&regs[nregs], 0, sizeof regs[nregs]);
    regs[nregs].addr = addr;
    chain_add_fn(regs[nregs].fns, &regs[nregs].nfns, fn);
    chain_add_obs(regs[nregs].obs, &regs[nregs].nobs, obs);
    chain_add_obs(regs[nregs].post_obs, &regs[nregs].npost, post_obs);
    regs[nregs].user = user;
    nregs++;
add:
    if (user) add_hook_entry(addr, fn, obs, post_obs);
    else if (g_build >= 0) {
        uint64_t a = rt_addr(addr);
        if (!a) LOG("[fnhook] %llx: no such function in this build\n", (unsigned long long)addr);
        add_hook_entry(a, fn, obs, post_obs);
    }
}

void rt_register_fnhook(uint64_t addr, FnHook fn) { reg(addr, fn, NULL, NULL, false); }
void rt_register_fnhook_observer(uint64_t addr, FnObserver obs) { reg(addr, NULL, obs, NULL, false); }
void rt_register_fnhook_post_observer(uint64_t addr, FnObserver post_obs) { reg(addr, NULL, NULL, post_obs, false); }
// A hook at an address of the running build as it is (research: LARECOMP_STEP_SCALE, as LARECOMP_HOOK_DUMP's)
void rt_register_fnhook_raw(uint64_t addr, FnHook fn) { reg(addr, fn, NULL, NULL, true); }

void rt_call_original(Cpu *c, uint64_t addr);

static int diag_catalog_find(Cpu *c, uint64_t addr) {
    uint64_t q = c->x[1];
    uint16_t sp = 0; uint8_t fm = 0, rare = 0, ex = 0; uint32_t gen = 0;
    if (q >= 0x7000000000ull && q < 0x7800000000ull) {
        sp = *(const uint16_t *)(uintptr_t)(q + 0);
        fm = *(const uint8_t *)(uintptr_t)(q + 4);
        gen = *(const uint32_t *)(uintptr_t)(q + 8);
        rare = *(const uint8_t *)(uintptr_t)(q + 12);
        ex = *(const uint8_t *)(uintptr_t)(q + 13);
    }
    rt_call_original(c, addr);
    uint64_t key = c->x[0];
    uint16_t rsp = (uint16_t)(key & 0xFFFFu);
    uint8_t rfm = (uint8_t)((key >> 16) & 0xFFu);
    static int nlog;
    if (nlog < 60 && (sp > 151 || rsp == 105 || nlog < 20)) {
        nlog++;
        LOG("[diag] Catalog::Find(sp=%u fm=%u gen=%u rare=%u ex=%u) -> key=0x%llx (sp=%u fm=%u) lr=0x%llx\n",
            sp, fm, gen, rare, ex, (unsigned long long)key, rsp, rfm, (unsigned long long)c->x[30]);
    }
    return 1;
}

static int natdex_display_hook(Cpu *c, uint64_t addr) {
    uint32_t sp = (uint32_t)c->x[0];
    uint32_t dex_type = (uint32_t)c->x[1];
    uint64_t lr = c->x[30];
    rt_call_original(c, addr);
    // Only override Kanto Dex # -> National Dex # for the 4 audited UI display callers
    // (Summary, Box/Party list, Catch/Info) when the Kanto table returned 0 (non-Kanto species).
    // All other 12 callers index 153-slot Kanto save/record arrays and must stay 0!
    if ((uint32_t)c->x[0] == 0 && dex_type == 1 && sp >= 1 && sp <= 809 &&
        (lr == 0x700087e978ull || lr == 0x70008df4d0ull ||
         lr == 0x70008e2290ull || lr == 0x7000b34d60ull)) {
        c->x[0] = sp;
    }
    return 1;
}

static int waza_oboe_load_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t self = c->x[0];
    uint32_t sp = (uint32_t)c->x[1];
    uint32_t fm = (uint32_t)c->x[2] & 0xFFu;
    if (!self) return 0;
    if (*(const uint32_t *)(uintptr_t)(self + 0x00) == sp &&
        *(const uint8_t *)(uintptr_t)(self + 0x04) == (uint8_t)fm) {
        return 1;  // Already loaded in this WazaOboe instance
    }
    uint32_t wot_idx = sp;
    if (fm != 0) {
        uint64_t s0 = c->x[0], s1 = c->x[1], s2 = c->x[2];
        c->x[0] = sp;
        c->x[1] = fm;
        rt_call_original(c, 0x700071df00ull);
        wot_idx = (uint32_t)c->x[0];
        c->x[0] = s0; c->x[1] = s1; c->x[2] = s2;
    }
    char rel[128], host[1200];
    snprintf(rel, sizeof rel, "bin/pokelib/waza_oboe/wot_%03u.bin", wot_idx);
    if (!mod_romfs_override(rel, host, sizeof host)) return 0;
    FILE *f = fopen(host, "rb");
    if (!f) return 0;
    uint8_t tmp[0xDC];
    size_t n = fread(tmp, 1, sizeof tmp, f);
    fclose(f);
    uint64_t dst_addr = *(const uint64_t *)(uintptr_t)(self + 0x08);
    if (!dst_addr || n < 4) return 0;
    memcpy((void *)(uintptr_t)dst_addr, tmp, n);
    uint8_t cnt = 0;
    for (size_t i = 0; i + 4 <= n && cnt < 0x36; i += 4) {
        uint16_t mv, lv;
        memcpy(&mv, tmp + i, 2);
        memcpy(&lv, tmp + i + 2, 2);
        if (mv == 0xFFFFu && lv == 0xFFFFu) break;
        cnt++;
    }
    *(uint8_t *)(uintptr_t)(self + 0x28) = cnt;
    *(uint32_t *)(uintptr_t)(self + 0x00) = sp;
    *(uint8_t *)(uintptr_t)(self + 0x04) = (uint8_t)fm;
    static uint32_t last_logged_idx = 0xFFFFFFFFu;
    if (wot_idx != last_logged_idx) {
        last_logged_idx = wot_idx;
        LOG("[natdex] WazaOboe::Load(sp=%u fm=%u idx=%u) -> %u moves from %s\n", sp, fm, wot_idx, cnt, rel);
    }
    return 1;
}

static bool guest_ptr(uint64_t p);
void rt_call_original(Cpu *c, uint64_t addr);

// Pikachu 1.0.0: SaveData::ValidatePokeList(self, dry_run) @ 0x7000131d30
// Stock function marks any Pokemon outside Kanto (1..151, 808..809) or with non-LGPE form/moves
// as a fainted Bad Egg (via f_7000728250 SetBadEgg) on save load. Skip it for National Dex!
static int save_validate_pokelist_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    static int logged;
    if (!logged) {
        logged = 1;
        LOG("[natdex] SaveData::ValidatePokeList skipped (allowing National Dex Pokemon)\n");
    }
    c->x[0] = 0;
    return 1;
}

typedef struct { uint16_t sp; uint16_t stone_id; } NonKantoMegaEntry;
static const NonKantoMegaEntry k_non_kanto_megas[] = {
    {181, 658}, // Ampharos -> Ampharosita
    {208, 761}, // Steelix -> Steelixita
    {212, 670}, // Scizor -> Scizorita
    {214, 680}, // Heracross -> Heracrossita
    {229, 666}, // Houndoom -> Houndoomita
    {248, 669}, // Tyranitar -> Tyranitarita
    {254, 753}, // Sceptile -> Sceptilita
    {257, 664}, // Blaziken -> Blazikenita
    {260, 752}, // Swampert -> Swampertita
    {282, 657}, // Gardevoir -> Gardevoirita
    {302, 754}, // Sableye -> Sableynita
    {303, 681}, // Mawile -> Mawilita
    {306, 667}, // Aggron -> Aggronita
    {308, 665}, // Medicham -> Medichamita
    {310, 682}, // Manectric -> Manectricita
    {319, 759}, // Sharpedo -> Sharpedonita
    {323, 767}, // Camerupt -> Cameruptita
    {334, 755}, // Altaria -> Altarianita
    {354, 668}, // Banette -> Banettita
    {359, 677}, // Absol -> Absolita
    {362, 763}, // Glalie -> Glalita
    {373, 769}, // Salamence -> Salamencita
    {376, 758}, // Metagross -> Metagrossita
    {380, 684}, // Latias -> Latiasita
    {381, 685}, // Latios -> Latiosita
    {384,   0}, // Rayquaza (no Mega Stone)
    {428, 768}, // Lopunny -> Lopunnita
    {445, 683}, // Garchomp -> Garchompita
    {448, 673}, // Lucario -> Lucarita
    {460, 674}, // Abomasnow -> Abomasnowita
    {475, 756}, // Gallade -> Galladita
    {531, 757}, // Audino -> Audinita
    {719, 764}, // Diancie -> Diancita
};

static int find_non_kanto_mega_stone(uint32_t sp, uint16_t *stone_out) {
    for (size_t i = 0; i < sizeof(k_non_kanto_megas) / sizeof(k_non_kanto_megas[0]); i++) {
        if (k_non_kanto_megas[i].sp == sp) {
            if (stone_out) *stone_out = k_non_kanto_megas[i].stone_id;
            return 1;
        }
    }
    return 0;
}

static const uint16_t k_kanto_mega_stones[] = {
    656, 659, 660, 661, 662, 663, 671, 672,
    675, 676, 678, 679, 760, 762, 770
};

static int is_any_mega_stone_item(uint32_t item_id) {
    if (!item_id) return 0;
    for (size_t i = 0; i < sizeof(k_kanto_mega_stones) / sizeof(k_kanto_mega_stones[0]); i++) {
        if (k_kanto_mega_stones[i] == item_id) return 1;
    }
    for (size_t i = 0; i < sizeof(k_non_kanto_megas) / sizeof(k_non_kanto_megas[0]); i++) {
        if (k_non_kanto_megas[i].stone_id == item_id) return 1;
    }
    return 0;
}

// Pikachu 1.0.0: query local player's Bag::HasItem(bag, item_id, 1) via global SaveData singleton
// (same pointer chain as BattleUI::GetMegaButtonType @ main_233.c:18978-19005).
static int player_has_bag_item(Cpu *c, uint32_t item_id) {
    uint64_t g0 = *(const uint64_t *)(uintptr_t)(0x70015fa000ull + 0xd08ull);
    if (!guest_ptr(g0)) return 0;
    uint64_t g1 = *(const uint64_t *)(uintptr_t)(g0 + 0x0ull);
    if (!guest_ptr(g1)) return 0;
    uint64_t save = *(const uint64_t *)(uintptr_t)(g1 + 0x98ull);
    if (!guest_ptr(save)) return 0;
    uint64_t sub = *(const uint64_t *)(uintptr_t)(save + 0x58ull);
    if (!guest_ptr(sub)) return 0;
    uint64_t bag = *(const uint64_t *)(uintptr_t)(sub + 0x68ull);
    if (!guest_ptr(bag)) return 0;

    uint64_t s0 = c->x[0], s1 = c->x[1], s2 = c->x[2], s30 = c->x[30];
    c->x[0] = bag;
    c->x[1] = item_id;
    c->x[2] = 1u;
    rt_call_original(c, 0x70001c95d0ull);  // Bag::HasItem
    int has = (int)(c->x[0] & 1u);
    c->x[0] = s0; c->x[1] = s1; c->x[2] = s2; c->x[30] = s30;
    return has;
}

// Pikachu 1.0.0: Bag::GetItemCount(bag, item_id) @ 0x70001c9720
// In Shop Buy item-selection (lr 0x70008a0ce4 / 0x70008a0d08), items with price == 0 would divide
// by zero in udiv32(money, price) -> max_buyable = 0. For non-Kanto Mega Stones, return 998 when
// unowned (999 - 998 = 1 -> triggers LGPE's direct 1-item buy path, skipping udiv32!) and 999
// when already owned (prevents buying duplicates!).
static int bag_get_count_shop_hook(Cpu *c, uint64_t addr) {
    uint64_t lr = c->x[30];
    uint32_t item_id = (uint32_t)c->x[1] & 0xFFFFu;
    if ((lr == 0x70008a0ce4ull || lr == 0x70008a0d08ull) && is_any_mega_stone_item(item_id)) {
        rt_call_original(c, addr);
        uint32_t real_cnt = (uint32_t)c->x[0];
        c->x[0] = (real_cnt >= 1u) ? 999u : 998u;
        c->x[30] = lr;
        LOG("[natdex] Shop single-buy MegaStone item=%u real_cnt=%u -> report=%u\n",
            item_id, real_cnt, (uint32_t)c->x[0]);
        return 1;
    }
    return 0;
}

// Pikachu 1.0.0: Battle::CanTrainerUseMegaStone(btl, client, species, target_form) @ 0x7000a69840
// Stock function hardcodes only the 15 Kanto Mega species; check Bag::HasItem for non-Kanto Mega Stones.
static int mega_stone_check_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    uint32_t sp = (uint32_t)c->x[2] & 0xFFFFu;
    uint32_t tf = (uint32_t)c->x[3] & 0xFFu;
    if (sp <= 151u) return 0;  // Keep stock Kanto Mega Stone checks untouched
    uint16_t stone_id = 0;
    if (find_non_kanto_mega_stone(sp, &stone_id) && (tf == 0u || tf == 1u)) {
        int ok = (stone_id == 0u) ? 1 : player_has_bag_item(c, stone_id);
        LOG("[natdex] CanTrainerUseMegaStone(sp=%u tf=%u stone=%u) -> %d\n", sp, tf, stone_id, ok);
        c->x[0] = (uint32_t)ok;
        return 1;
    }
    return 0;
}

// Pikachu 1.0.0: BattleUI::GetMegaButtonType(ui_self) @ 0x7000acaa20
// Stock function hardcodes only Kanto species + Bag::HasItem; enable Mega button (1) for non-Kanto Megas
// when the player owns the corresponding Mega Stone in their Bag.
static int mega_ui_btn_hook(Cpu *c, uint64_t addr) {
    uint64_t ui_self = c->x[0];
    uint64_t saved_lr = c->x[30];
    rt_call_original(c, addr);
    if ((uint32_t)c->x[0] != 0u) {
        c->x[30] = saved_lr;
        return 1;
    }
    // Check if active BattlePoke is an eligible non-Kanto Mega species
    c->x[0] = ui_self;
    rt_call_original(c, 0x7000aca540ull);
    uint64_t holder = c->x[0];
    if (!guest_ptr(holder)) { c->x[0] = 0; c->x[30] = saved_lr; return 1; }
    uint64_t st = *(const uint64_t *)(uintptr_t)(holder + 0x78ull);
    if (!guest_ptr(st)) { c->x[0] = 0; c->x[30] = saved_lr; return 1; }
    uint64_t ctrl = *(const uint64_t *)(uintptr_t)(st + 0x00ull);
    uint64_t bpp  = *(const uint64_t *)(uintptr_t)(st + 0x10ull);
    uint8_t  slot = *(const uint8_t  *)(uintptr_t)(st + 0x18ull);
    if (!guest_ptr(ctrl) || !guest_ptr(bpp)) { c->x[0] = 0; c->x[30] = saved_lr; return 1; }

    // Species & Mega Stone ownership check
    c->x[0] = bpp;
    rt_call_original(c, 0x70009e3730ull);
    uint32_t sp = (uint32_t)c->x[0] & 0xFFFFu;
    uint16_t stone_id = 0;
    if (sp <= 151u || !find_non_kanto_mega_stone(sp, &stone_id)) {
        c->x[0] = 0; c->x[30] = saved_lr; return 1;
    }
    if (stone_id != 0u && !player_has_bag_item(c, stone_id)) {
        c->x[0] = 0; c->x[30] = saved_lr; return 1;
    }

    // CanSpeciesMegaEvolve(bpp) -> checks mega_XXX.bin & current form == 0
    c->x[0] = bpp;
    rt_call_original(c, 0x70009e7c50ull);
    if ((c->x[0] & 1u) == 0u) {
        c->x[0] = 0; c->x[30] = saved_lr; return 1;
    }

    // Check ally hasn't already queued Mega Evolution this turn
    c->x[0] = ctrl;
    c->x[1] = slot;
    rt_call_original(c, 0x7000ac0a50ull);
    if ((c->x[0] & 1u) != 0u) {
        c->x[0] = 0; c->x[30] = saved_lr; return 1;
    }

    // Check client hasn't already Mega Evolved in this battle
    uint64_t btl_ctx = *(const uint64_t *)(uintptr_t)(ctrl + 0x58ull);
    if (guest_ptr(btl_ctx)) {
        c->x[0] = btl_ctx;
        rt_call_original(c, 0x7000a6e660ull);
        uint64_t btl_mgr = c->x[0];
        uint64_t vtbl = *(const uint64_t *)(uintptr_t)btl_ctx;
        if (guest_ptr(btl_mgr) && guest_ptr(vtbl)) {
            uint64_t get_cid = *(const uint64_t *)(uintptr_t)(vtbl + 0x740ull);
            if (guest_ptr(get_cid)) {
                c->x[0] = btl_ctx;
                rt_call_original(c, get_cid);
                uint32_t cid = (uint32_t)c->x[0];
                c->x[0] = btl_mgr;
                c->x[1] = cid;
                rt_call_original(c, 0x70009db010ull);
                if ((c->x[0] & 1u) != 0u) {
                    c->x[0] = 0; c->x[30] = saved_lr; return 1;
                }
            }
        }
    }

    LOG("[natdex] BattleUI::GetMegaButtonType(sp=%u stone=%u) -> 1\n", sp, stone_id);
    c->x[0] = 1u;
    c->x[30] = saved_lr;
    return 1;
}

static void add_natdex_leg_hook(uint64_t addr, NatDexLegHookFn fn) {
    add_hook_entry(addr, fn, NULL, NULL);
}

void rt_fnhook_set_build(int build) {
    if (build == g_build) return;
    g_build = build;
    memset(hooks, 0, sizeof hooks);
    g_fnhook = 0;
    for (int i = 0; i < nregs; i++) {
        uint64_t a = regs[i].user ? regs[i].addr : rt_addr(regs[i].addr);
        if (!a && !regs[i].user) {
            LOG("[fnhook] %llx: no such function in this build\n", (unsigned long long)regs[i].addr);
            continue;
        }
        for (int k = 0; k < regs[i].nfns; k++) add_hook_entry(a, regs[i].fns[k], NULL, NULL);
        for (int k = 0; k < regs[i].nobs; k++) add_hook_entry(a, NULL, regs[i].obs[k], NULL);
        for (int k = 0; k < regs[i].npost; k++) add_hook_entry(a, NULL, NULL, regs[i].post_obs[k]);
    }
    if (g_build == GAME_BUILD_PIKACHU_100) {
        add_hook_entry(0x7000131d30ull, save_validate_pokelist_hook, NULL, NULL);
        add_hook_entry(0x7000173fc0ull, diag_catalog_find, NULL, NULL);
        add_hook_entry(0x7000176c50ull, natdex_display_hook, NULL, NULL);
        add_hook_entry(0x70001c9720ull, bag_get_count_shop_hook, NULL, NULL);
        add_hook_entry(0x7000720510ull, waza_oboe_load_hook, NULL, NULL);
        add_hook_entry(0x7000acaa20ull, mega_ui_btn_hook, NULL, NULL);
        add_hook_entry(0x7000a69840ull, mega_stone_check_hook, NULL, NULL);
        natdex_legendaries_register_pikachu_100(add_natdex_leg_hook);
        LOG("[diag] NatDex hooks active (SaveValidate + Catalog + Dex + ShopMega + WazaOboe + MegaEvo + PostE4Leg, Pikachu 1.0.0)\n");
    }
}

// (Every game function's entry passes here: the table first - bypass only ever names a hooked function, and the
// thread-local read cost every call)
int rt_fnhook(Cpu *c, uint64_t addr) {
    uint32_t s = (uint32_t)((addr >> 2) * 0x9E3779B1u) & (NHOOK - 1);
    while (hooks[s].addr) {
        if (hooks[s].addr == addr) {
            if (bypass == addr) { bypass = 0; return 0; }
            int nobs = hooks[s].nobs;
            for (int i = 0; i < nobs; i++) hooks[s].obs[i](c, addr);
            int nfns = hooks[s].nfns;
            int handled = 0;
            for (int i = 0; i < nfns; i++) {
                if (hooks[s].fns[i](c, addr)) { handled = 1; break; }
            }
            int npost = hooks[s].npost;
            if (npost > 0) {
                if (!handled) rt_call_original(c, addr);
                for (int i = 0; i < npost; i++) hooks[s].post_obs[i](c, addr);
                return 1;
            }
            return handled;
        }
        s = (s + 1) & (NHOOK - 1);
    }
    return 0;
}

// The game's function at addr (gamelib tables), run as if called: x0.. as set by the caller of the hook.
// addr: the hooked function (as the hook received it) or an Eevee 1.0.0 address from the runtime's code (translated).
void rt_call_original(Cpu *c, uint64_t addr) {
    size_t n;
    const uint64_t (*bt)[2] = build_table(&n);
    for (size_t i = 0; i < n; i++)
        if (bt[i][0] == addr) { addr = bt[i][1]; break; }
    const GameLibTables *t = gamelib_tables();
    for (uint32_t m = 0; t && m < t->nmods; m++) {
        const GameLibModule *md = &t->mods[m];
        uint64_t lo = 0, hi = *md->count;
        while (lo < hi) {
            uint64_t mid = (lo + hi) / 2;
            if (md->addrs[mid] < addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo < *md->count && md->addrs[lo] == addr) {
            bypass = addr;
            md->fns[lo](c);
            bypass = 0;  // (a function with no hook never took it: rt_fnhook reads it only on a hooked address)
            return;
        }
    }
    LOG("[fnhook] no game function at %llx\n", (unsigned long long)addr);
}

// ---- LARECOMP_HOOK_DUMP
typedef struct { uint64_t addr; int nargs; struct { int reg, deref; uint32_t off, len; } arg[8]; _Atomic int hits; } Dump;
static Dump dumps[32];
static int ndumps, dump_max = 4;

static bool guest_ptr(uint64_t p) { return p >= 0x7000000000ull && p < 0x7800000000ull; }

static void hexdump(const char *what, uint64_t p, uint32_t len) {
    LOG("[hook]   %s @%llx (%u bytes):\n", what, (unsigned long long)p, len);
    if (!guest_ptr(p)) { LOG("[hook]     (not guest memory)\n"); return; }
    const uint8_t *b = (const uint8_t *)(uintptr_t)p;
    for (uint32_t o = 0; o < len; o += 16) {
        char line[128];
        int n = snprintf(line, sizeof line, "[hook]     +%03x:", o);
        for (uint32_t k = 0; k < 16 && o + k < len; k += 4) n += snprintf(line + n, sizeof line - n, " %08x", *(const uint32_t *)(b + o + k));
        LOG("%s\n", line);
    }
}

static long dump_from = -1, dump_to = -1;  // LARECOMP_HOOK_DUMP_FRAMES=<first>-<last>: only during those presents

static int dump_hook(Cpu *c, uint64_t addr) {
    extern uint64_t renderer_present_count(void);
    uint64_t frame = renderer_present_count();
    if (dump_from >= 0 && ((long)frame < dump_from || (long)frame > dump_to)) return 0;
    for (int i = 0; i < ndumps; i++) {
        Dump *d = &dumps[i];
        if (d->addr != addr || atomic_fetch_add(&d->hits, 1) >= dump_max) continue;
        LOG("[hook] f%llu %llx entered (#%d) from lr %llx: x0 %llx x1 %llx x2 %llx x3 %llx x4 %llx x5 %llx x6 %llx x7 %llx\n",
            (unsigned long long)frame, (unsigned long long)addr, d->hits, (unsigned long long)c->x[30], (unsigned long long)c->x[0], (unsigned long long)c->x[1],
            (unsigned long long)c->x[2], (unsigned long long)c->x[3], (unsigned long long)c->x[4], (unsigned long long)c->x[5],
            (unsigned long long)c->x[6], (unsigned long long)c->x[7]);
        for (int k = 0; k < d->nargs; k++) {
            uint64_t p = c->x[d->arg[k].reg];
            char what[16];
            snprintf(what, sizeof what, "%sx%d", d->arg[k].deref ? "*" : "", d->arg[k].reg);
            if (d->arg[k].deref) p = guest_ptr(p + d->arg[k].off) ? *(const uint64_t *)(uintptr_t)(p + d->arg[k].off) : 0;
            hexdump(what, p, d->arg[k].len);
        }
    }
    return 0;  // (the game's function runs as usual)
}

__attribute__((constructor)) static void hook_dump_init(void) {
    const char *e = getenv("LARECOMP_HOOK_DUMP");
    if (!e) return;
    if (getenv("LARECOMP_HOOK_DUMP_MAX")) dump_max = atoi(getenv("LARECOMP_HOOK_DUMP_MAX"));
    if (getenv("LARECOMP_HOOK_DUMP_FRAMES")) {
        const char *f = getenv("LARECOMP_HOOK_DUMP_FRAMES");
        dump_from = atol(f);
        dump_to = strchr(f, '-') ? atol(strchr(f, '-') + 1) : dump_from;
    }
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", e);
    for (char *fn = strtok(buf, ";"); fn && ndumps < 32; fn = strtok(NULL, ";")) {
        Dump *d = &dumps[ndumps];
        char *colon = strchr(fn, ':');
        d->addr = strtoull(fn, NULL, 16);
        for (char *a = colon ? colon + 1 : NULL; a && *a && d->nargs < 8;) {
            int deref = *a == '*';
            if (deref) a++;
            if (*a != 'x') break;
            int reg = (int)strtol(a + 1, &a, 10);
            uint32_t off = *a == '+' ? (uint32_t)strtoul(a + 1, &a, 16) : 0;  // "*x0+8": the pointer stored at x0 + 8
            uint32_t len = *a == ':' ? (uint32_t)strtoul(a + 1, &a, 16) : 0x40;
            d->arg[d->nargs].reg = reg;
            d->arg[d->nargs].deref = deref;
            d->arg[d->nargs].off = off;
            d->arg[d->nargs].len = len;
            d->nargs++;
            while (*a == ',') a++;
        }
        ndumps++;
    }
    for (int i = 0; i < ndumps; i++) reg(dumps[i].addr, dump_hook, NULL, NULL, true);
}
