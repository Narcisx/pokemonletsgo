// LAS Recomp entry: load modules, set up the kernel, run nn::init::Start on the main thread.
#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gamebuild.h"
#include "gamelib.h"
#include "gamesetup.h"
#include "mods.h"
#include "paths.h"
#include "romfs_build.h"
#include "settings.h"
#include "hle.h"
#include "kernel.h"
#include "net/net_core.h"

const char *g_romfs_dir;

// rtld normally passes these to nn::init::Start: run every module's init/fini arrays.
static void run_array(Cpu *c, uint64_t arr, uint64_t size) {
    for (uint64_t i = 0; i < size / 8; i++) {
        uint64_t fn = ((uint64_t *)arr)[i];
        if (fn) guest_call(c, fn);
    }
}

// nn::init::Start calls x2 right after nnosInitialize and x3 after nninitStartup, just before
// nnMain: SDK constructors run early, the game's run once nninitStartup has set up its heap.
// rtld runs a module's DT_INIT, which registers it (and its TLS template) with musl via
// __nnmusl_init_dso and then runs its init_array; fall back to the array if there is no DT_INIT.
static void module_init(Cpu *c, Module *m) {
    LOG("init %s (DT_INIT %llx, %llu init_array entries)\n", m->name, m->init, m->init_array_sz / 8);
    if (m->init) guest_call(c, m->init);
    else run_array(c, m->init_array, m->init_array_sz);
}

static void rtld_init_sdk(Cpu *c) {  // the SDK, then the subsdk modules that link against it
    for (int i = 1; i < g_nmodules; i++) module_init(c, &g_modules[i]);
}
static void rtld_init_main(Cpu *c) { module_init(c, &g_modules[0]); }

// Claim the guest address range before anything else can map there. The host allocator places
// regions at random addresses in the same window; on a collision, re-exec for a fresh layout.
__attribute__((constructor(101))) static void reserve_guest_space(void) {
    plat_watch_writes(HEAP_BASE);  // (the heap's written pages: vertex data the GPU ring keeps from one frame to the next, exec.c)
    if (plat_reserve_guest(GUEST_LO, GUEST_HI)) return;
    const char *tries = getenv("LARECOMP_REEXEC");
    int n = tries ? atoi(tries) : 0;
    if (n >= 20) {
        fprintf(stderr, "FATAL: guest address range %llx-%llx is not free\n", GUEST_LO, GUEST_HI);
        exit(1);
    }
    char buf[16];
    snprintf(buf, sizeof buf, "%d", n + 1);
    setenv("LARECOMP_REEXEC", buf, 1);
    plat_exec(NULL);
    perror("re-exec");
    exit(1);
}

// ------------------------------------------------------------------ boot / in-place reboot
// Switching seeds (or vanilla) and going back to the start screen reboot the game inside this process: the window,
// GPU device, settings and shader caches stay. rt_request_reboot (menu, any thread) makes ui_run return on the
// main thread, which then: stops every guest thread (kernel_stop_threads: each unwinds at its next svc / HLE call /
// wait), resets the renderer (textures, address-keyed caches) and all per-boot host state (RT_ON_RESET hooks:
// services, HLE features, seed data, audio), empties the kernel, wipes guest memory, and boots again.
static _Atomic int g_reboot;
void rt_request_reboot(int kind) {
    LOG("[reboot] requested (%s)\n", kind == RT_REBOOT_TITLE ? "start screen" : "boot");
    g_reboot = kind;
}
int rt_reboot_requested(void) { return g_reboot; }

// LARECOMP_REBOOT_AT=<frame>:<seed | vanilla | title>[,...] (test): at that presented frame, switch to the seed /
// vanilla in place, or go back to the start screen (with LARECOMP_LAUNCHER_AUTOPLAY it plays the saved choice).
// Frames count on across reboots. Called by the presenter every frame.
void reboot_test_frame(uint64_t frame) {
    static const char *next;
    static int init;
    if (!init) { init = 1; next = getenv("LARECOMP_REBOOT_AT"); }
    long at;
    char what[128];
    if (!next || !*next || sscanf(next, "%ld:%127[^,]", &at, what) != 2 || (long)frame < at) return;
    next = strchr(next, ',');
    if (next) next++;
    if (!strcmp(what, "title")) { rt_request_reboot(RT_REBOOT_TITLE); return; }
    rt_request_reboot(RT_REBOOT_GAME);
}

#ifdef __APPLE__
extern const ResetFn __start_resets[] __asm__("section$start$__DATA$__rt_reset");
extern const ResetFn __stop_resets[] __asm__("section$end$__DATA$__rt_reset");
#elif defined(__linux__)
extern const ResetFn __start_resets[], __stop_resets[];  // (ELF: defined by the linker)
#else
// PE/COFF: .rst$a < .rst$m (entries, hle.h) < .rst$z (the linker sorts by the text after '$')
__attribute__((section(".rst$a"), used)) static const ResetFn __start_resets[1];
__attribute__((section(".rst$z"), used)) static const ResetFn __stop_resets[1];
#endif

void backend_reset(void);             // renderer: GPU idle, game textures and address-keyed caches dropped
void backend_guest_memory_reset(void);  // renderer: guest memory was replaced (re-wrap the heap)
void backend_clear_window(void);      // a black frame while the game is down

static void reboot_idle(void) {  // (main thread, while guest threads stop) keep the window alive
    SDL_Event e;
    while (SDL_PollEvent(&e))
        if (e.type == SDL_EVENT_QUIT) { LOG("window closed\n"); exit(0); }
}

static void teardown(void) {
    uint64_t t0 = plat_now_ns();
    kernel_stop_threads(reboot_idle);
    backend_clear_window();
    backend_reset();
    const ResetFn *start = __start_resets, *stop = __stop_resets;
    __asm__("" : "+r"(start), "+r"(stop));  // separate objects: keep the compiler from reasoning about them
    int n = 0;
    for (const ResetFn *p = start; p < stop; p++)
        if (*p) { (*p)(); n++; }
    kernel_reset();
    if (!plat_reset_guest(GUEST_LO, GUEST_HI)) FATAL("cannot reset guest memory\n");
    backend_guest_memory_reset();
    g_nmodules = 0;
    g_reboot = RT_REBOOT_NONE;
    LOG("[reboot] game torn down in %llums (%d reset hooks)\n", (unsigned long long)((plat_now_ns() - t0) / 1000000), n);
}

// When a mod overrides bin/app/icon_item/itemdummy.arc (e.g. National Dex with the 32 non-Kanto Mega Stone icons),
// main's .rodata icon lookup table at 0x7000f4ec40 (int32_t[1057], identical in Pikachu/Eevee 1.0.0) still maps
// those 32 item IDs to -1 ("item_dummy^j", the '?' icon). Patch those entries in-place to their own item ID so the
// game resolves "item_%04d^j" from the modded itemdummy.arc in the Battle Bag, Overworld Bag, and Poké Mart.
static void patch_mod_item_icons(void) {
    char mod_path[1024];
    if (!mod_romfs_override("bin/app/icon_item/itemdummy.arc", mod_path, sizeof mod_path)) return;
    const uint64_t tbl_addr = 0x7000f4ec40ull;
    const uint32_t tbl_len = 1057;
    if (g_nmodules <= 0 || tbl_addr < g_modules[0].base ||
        tbl_addr + (uint64_t)tbl_len * 4 > g_modules[0].base + g_modules[0].size) return;
    int32_t *tbl = (int32_t *)tbl_addr;
    if (tbl[656] != 656 || tbl[659] != 659 || tbl[660] != 660 || tbl[661] != 661 || tbl[662] != 662) return;
    static const uint32_t k_mega_stone_ids[32] = {
        657, 658, 664, 665, 666, 667, 668, 669, 670, 673, 674, 677,
        680, 681, 682, 683, 684, 685, 752, 753, 754, 755, 756, 757,
        758, 759, 761, 763, 764, 767, 768, 769
    };
    int patched = 0;
    for (size_t i = 0; i < sizeof(k_mega_stone_ids) / sizeof(k_mega_stone_ids[0]); i++) {
        uint32_t id = k_mega_stone_ids[i];
        if (id < tbl_len && tbl[id] == -1) {
            tbl[id] = (int32_t)id;
            patched++;
        }
    }
    if (patched > 0)
        LOG("[mod] patched %d Mega Stone icon IDs in g_item_icon_table (0x%llx)\n", patched, (unsigned long long)tbl_addr);
}

static void boot(const char *root) {
    char exefs[1024], romfs[1024], npdm_path[1024];
    snprintf(exefs, sizeof exefs, "%s/exefs", root);
    snprintf(romfs, sizeof romfs, "%s/romfs", root);
    snprintf(npdm_path, sizeof npdm_path, "%s/main.npdm", exefs);
    if (!g_romfs_dir) g_romfs_dir = strdup(romfs);

    char why[512];
    if (!gamelib_load(root, why, sizeof why)) FATAL("%s\n", why);
    loader_load(exefs);
    { extern void settings_load(void); settings_load(); }
    patch_mod_item_icons();
    kernel_init();
    dispatch_init();

    uint32_t stack_size = 0x100000;
    int prio = 44;
    FILE *f = fopen(npdm_path, "rb");
    if (f) {
        uint8_t meta[0x80];
        if (fread(meta, 1, sizeof meta, f) == sizeof meta && !memcmp(meta, "META", 4)) {
            prio = meta[0xE];
            stack_size = *(uint32_t *)(meta + 0x1C);
            uint8_t aci[0x18];  // ACI0 (offset at META+0x70): the program id at +0x10 (svcGetInfo 18)
            if (!fseek(f, *(uint32_t *)(meta + 0x70), SEEK_SET) && fread(aci, 1, sizeof aci, f) == sizeof aci &&
                !memcmp(aci, "ACI0", 4))
                g_program_id = *(uint64_t *)(aci + 0x10);
        }
        fclose(f);
    }
    LOG("main thread: prio %d, stack 0x%x, program id %016llx\n", prio, stack_size, (unsigned long long)g_program_id);

    uint64_t start = loader_find_symbol("_ZN2nn4init5StartEmmPFvvES2_");
    if (!start) FATAL("nn::init::Start not found\n");
    uint64_t init_fn = hle_register("<rtld_init_sdk>", rtld_init_sdk);
    uint64_t fini_fn = hle_register("<rtld_init_main>", rtld_init_main);
    KThread *t = kernel_create_main_thread(start, stack_size, prio);
    kernel_run_main(t, t->handle, 0, init_fn, fini_fn);  // nn::init::Start(thread_handle, args_region, init, fini)
}

static int g_build_base_pct = 0;
static int g_build_span_pct = 100;

static void build_only_romfs_progress(uint64_t done, uint64_t total) {
    static int last_pct = -1;
    int pct = total ? (int)((done * 15) / total) : 0;
    if (pct > 15) pct = 15;
    if (pct != last_pct) {
        last_pct = pct;
        fprintf(stdout, "KL_BUILD_PROGRESS %d Packing romfs.bin...\n", pct);
        fflush(stdout);
    }
}

static void build_only_progress(double frac, const char *step) {
    int pct = g_build_base_pct + (int)(frac * (double)g_build_span_pct + 0.5);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    fprintf(stdout, "KL_BUILD_PROGRESS %d %s\n", pct, step ? step : "");
    fflush(stdout);
}

int main(int argc, char **argv) {
    plat_init();
#ifdef _WIN32
    setvbuf(stderr, NULL, _IONBF, 0);  // the Windows CRT treats _IOLBF as full buffering
#else
    setvbuf(stderr, NULL, _IOLBF, 0);
#endif
    const char *root = "extracted";  // (in the data root)
    bool skip_launcher = getenv("LARECOMP_NO_LAUNCHER") || getenv("LARECOMP_INPUT");  // tests boot straight in
    bool build_only = false;
    bool pack_romfs_only = false;
    static char arg_root[1024], arg_game[1024];
    const char *game = NULL;  // --game <folder>: the player's extracted game, given by a launcher (RecompLauncher)
    bool prepare = false;     // --prepare: set the game up without a window, then exit, for a launcher
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--play")) skip_launcher = true;
        else if (!strcmp(argv[i], "--build-only")) build_only = true;
        else if (!strcmp(argv[i], "--pack-romfs-only")) pack_romfs_only = true;
        else if (!strcmp(argv[i], "--prepare")) prepare = true;
        else if (!strncmp(argv[i], "--game=", 7) || (!strcmp(argv[i], "--game") && i + 1 < argc)) {
            const char *v = argv[i][6] == '=' ? argv[i] + 7 : argv[++i];  // (the option's value, not the data folder)
            game = realpath(v, arg_game) ? arg_game : v;
        } else if (argv[i][0] != '-' && !realpath(argv[i], arg_root)) root = argv[i];  // (relative to where we started)
        else if (argv[i][0] != '-') root = arg_root;
    }
    rt_paths_init();  // the data root becomes the working directory (runtime/paths.h)
    if (prepare) return setup_prepare(game);  // (without --game: only when the game files are set up already)
    if (game && !setup_ready()) {  // not set up yet: the start screen shows the setup of that folder
        skip_launcher = false;
        if (!setup_needs_build()) setup_start(game);  // (only the game code is missing: the start screen rebuilds it)
    }
    if (build_only || pack_romfs_only) {
        char why[256] = "";
        char romfs_bin[1100], romfs_dir[1100];
        snprintf(romfs_bin, sizeof romfs_bin, "%s/romfs.bin", root);
        snprintf(romfs_dir, sizeof romfs_dir, "%s/romfs", root);
        if (!romfs_image_ok(romfs_bin, why, sizeof why)) {
            fprintf(stdout, "KL_BUILD_PROGRESS 0 Packing romfs.bin...\n");
            fflush(stdout);
            if (!romfs_build(romfs_dir, romfs_bin, build_only_romfs_progress, why, sizeof why)) {
                fprintf(stdout, "KL_BUILD_ERROR Failed to pack romfs.bin: %s\n", why[0] ? why : "unknown error");
                fflush(stdout);
                return 1;
            }
            g_build_base_pct = 15;
            g_build_span_pct = 85;
        }
        if (pack_romfs_only) {
            fprintf(stdout, "KL_BUILD_PROGRESS 100 Done\n");
            fflush(stdout);
            return 0;
        }
        int cores = SDL_GetNumLogicalCPUCores();
        int ram_gb = SDL_GetSystemRAM() / 1024;
        int jobs = cores < ram_gb - 2 ? cores : (ram_gb - 2 > 1 ? ram_gb - 2 : 1);
        if (jobs < 1) jobs = 1;
        GameBuildOpts opts = { build_only_progress, jobs };
        why[0] = '\0';
        fprintf(stdout, "KL_BUILD_PROGRESS %d Reading game executable...\n", g_build_base_pct);
        fflush(stdout);
        if (!gamebuild_run(root, &opts, why, sizeof why)) {
            fprintf(stdout, "KL_BUILD_ERROR %s\n", why[0] ? why : "Build failed");
            fflush(stdout);
            return 1;
        }
        fprintf(stdout, "KL_BUILD_PROGRESS 100 Done\n");
        fflush(stdout);
        return 0;
    }
    net_core_init();  // online co-op (runtime/net/net_core.c, reads coop.ini)
    atexit(net_core_shutdown);
    for (bool title = !skip_launcher;;) {
        if (title) {  // start screen: resolution, fullscreen, anti-aliasing, translation, keys (runtime/ui/launcher_lg.mm)
            extern void launcher_lg_run(const char *root);
            launcher_lg_run(root);
        }
        {  // (runtime/fnhook.c: the runtime's hooks, in the address tables of the known builds)
            extern void rt_fnhook_set_build(int build);
            char exefs[1100];
            snprintf(exefs, sizeof exefs, "%s/exefs", root);
            int build = game_build(exefs);
            rt_fnhook_set_build(build);
            extern const char *g_game_version;  // (runtime/services/am.c)
            g_game_version = game_version(exefs);
            if (build == GAME_BUILD_OTHER) LOG("[boot] %s: a build without address tables, 60 fps, wild battles and the controller skip stay off\n", exefs);
        }
        { extern void fps60_configure(void); fps60_configure(); }  // (runtime/hle/fps60.c: the launcher's 60 fps option)
        { extern void wildbattle_configure(void); wildbattle_configure(); }  // (runtime/hle/wildbattle.c: the wild battles option)
        { extern void controller_skip_configure(void); controller_skip_configure(); }  // (runtime/hle/controller_skip.c)
        { extern void mouse_ui_configure(void); mouse_ui_configure(); }  // (runtime/hle/mouse_ui.c)
        { extern void cutscene_configure(void); cutscene_configure(); }  // (runtime/hle/cutscene.c)
        { extern void file_heap_configure(void); file_heap_configure(); }  // (runtime/hle/file_heap.c: issue #55)
        { extern void net_overworld_configure(void); net_overworld_configure(); }  // (runtime/net/net_overworld.c)
        { extern void net_battle_configure(void); net_battle_configure(); }  // (runtime/net/net_battle.c)
        { extern void net_trade_configure(void); net_trade_configure(); }  // (runtime/net/net_trade.c)
        boot(root);
        int kind = ui_run();  // window and input on the main thread; returns when a reboot is requested
        teardown();
        title = kind == RT_REBOOT_TITLE;
    }
}
