// Direct mouse & touchscreen interaction with Let's Go's native UIKit menus and battle UIs.
//
// Hooks UIKit::Page::Update (Eevee 1.0.0: 0x70003624f0, Pikachu 1.0.0: 0x7000362490).
// Every verified struct offset below was inspected directly in generated/main/ (main_080.c, main_081.c,
// main_082.c, main_109.c):
//   UIKit::Page:
//     +0x58 : root UIKitWidget *
//     +0x60 : u8 input_enabled
//     +0x62 : u8 suspended
//     +0x68 : Input struct (+0x70 = btn_hold, +0x78 = btn_trigger [bit 57 = Decide / A], +0x80 = release, +0x88 = repeat)
//   UIKitWidget / UIKitSelectable:
//     +0x00 : vtable (+0x50 = SetFocus(widget), +0xb8 = OnInput)
//     +0x68 : parent widget
//     +0x70 : next_sibling widget
//     +0x78 : first_child widget
//     +0x80 : u8 is_focused
//     +0x81 : u8 is_busy
//     +0x82 : u8 is_enabled
//     +0x83 : u8 is_visible
//     +0x88 : u64 pane_hash (invalid if 0 or 0xcbf29ce484222645ull)
//     +0x98 : LayoutAdapter *
//     +0xa0 : u32 decide_state (UIKitSelectable; 0 = idle)
//     +0x142: u8 can_decide (UIKitSelectable)
//   LayoutAdapter -> LayoutController -> Pane table:
//     adapter + 0x58 -> LayoutController *
//     layout + 0x220 -> entry array { u64 hash; u64 pane_ptr; } (stride 0x10)
//     layout + 0x228 -> entry count
//   nn::ui2d::Pane:
//     +0x10 : intrusive next link node (child = node - 0x08)
//     +0x18 : parent Pane *
//     +0x20 : intrusive child list sentinel (+0x28 = first child link node)
//     +0x50 : float width, +0x54 : float height
//     +0x58 : u8 flags (bit 0 = IsVisible)
//     +0x5b : u8 origin (ox = orig & 3, oy = (orig >> 2) & 3)
//     +0x70 : row-major 3x4 global matrix m_glMtx (row0 at +0x70, row1 at +0x80, row2 at +0x90)
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "mouse_ui.h"

void rt_register_fnhook(uint64_t addr, int (*fn)(Cpu *c, uint64_t addr));  // runtime/fnhook.c
uint64_t rt_addr(uint64_t eevee);                                          // runtime/fnhook.c
extern uint64_t renderer_game_frame(void);                                 // runtime/nvn/renderer.h
extern double g_present_rect[4];                                           // runtime/hle/input.c

// Eevee 1.0.0 base addresses (translated automatically by rt_addr / fnhook.c)
#define UIKIT_PAGE_UPDATE_EEVEE          0x70003624f0ull
#define UIKIT_SELECTABLE_FOCUS_EEVEE     0x700034aa00ull
#define UIKIT_SCROLLLIST_ON_DECIDE_EEVEE 0x7000357150ull
#define UIKIT_SCROLLLIST_SET_CUR_EEVEE   0x7000355e40ull

#define FNV1A_EMPTY_HASH              0xcbf29ce484222645ull
#define UIKIT_BTN_DECIDE_BIT          (1ull << 57)

#define MAX_CANDIDATES 128
#define MAX_FOCUS_FNS  8

typedef struct {
    uint64_t widget;
    uint64_t set_focus_fn;
    float min_x, max_x, min_y, max_y;
    float root_w, root_h;
    float area;
} WidgetCandidate;

typedef struct {
    float min_x, max_x, min_y, max_y;
    bool valid;
} Box2D;

static _Atomic float g_ptr_px = -10000.0f;
static _Atomic float g_ptr_py = -10000.0f;
static _Atomic uint64_t g_ptr_move_seq;
static _Atomic uint64_t g_ptr_move_frame;

static _Atomic float g_click_px;
static _Atomic float g_click_py;
static _Atomic uint64_t g_click_seq;
static _Atomic uint64_t g_click_frame;
static _Atomic uint64_t g_click_consumed_seq;

static _Atomic uint64_t g_uikit_active_frame;
static _Atomic uint64_t g_hover_hit_frame;
static _Atomic uint64_t g_wheel_suppress_until;

// Guest-thread state (only touched inside UIKit::Page::Update on the game thread)
static uint64_t g_focus_fns[MAX_FOCUS_FNS];
static int g_nfocus_fns;
static uint64_t g_last_move_seq;
static uint64_t g_last_click_seq;
static uint64_t g_deferred_page;
static uint64_t g_deferred_until_frame;
static bool g_in_hook;
static uint64_t g_scrolllist_on_decide_addr;
static uint64_t g_scrolllist_set_cursor_addr;

RT_ON_RESET(mouse_ui_reset) {
    g_uikit_active_frame = 0;
    g_hover_hit_frame = 0;
    g_wheel_suppress_until = 0;
    g_nfocus_fns = 0;
    g_last_move_seq = g_ptr_move_seq;
    g_last_click_seq = g_click_seq;
    atomic_store_explicit(&g_click_consumed_seq, g_click_seq, memory_order_relaxed);
    g_deferred_page = 0;
    g_deferred_until_frame = 0;
    g_in_hook = false;
}

static bool valid_guest_ptr(uint64_t p) {
    return p >= GUEST_LO && p < GUEST_HI && (p & 7ull) == 0;
}

static bool valid_code_ptr(uint64_t p) {
    return p >= MAIN_BASE && p < MAIN_BASE + 0x02000000ull && (p & 3ull) == 0;
}

// UIKit::ScrollList helpers (verified in generated/main/main_080.c & main_081.c):
//   ScrollList + 0x5d8 -> pool vector ptr { begin (+0x00), end (+0x08) }, stride 0x18:
//     cell + 0x00 : u64 pane_hash
//     cell + 0x08 : u8  is_free (0 = active/bound, 1 = free/recycled)
//     cell + 0x0c : u32 linear_index
//   ScrollList + 0x650 -> Cursor * :
//     cursor + 0x10 : u32 scroll_row
//     cursor + 0x14 : u32 local_idx
//     cursor + 0x20 : u32 stride_h (used when dir == 0)
//     cursor + 0x24 : u32 stride_v (used when dir != 0)
//     cursor + 0x28 : u32 dir
//   ScrollList + 0x698 : u32 cached_local_idx, +0x69c : u32 cached_scroll_row
static bool is_scrolllist_widget(uint64_t w) {
    if (!g_scrolllist_on_decide_addr || !valid_guest_ptr(w)) return false;
    uint64_t vt = *(const uint64_t *)(uintptr_t)(w + 0x00ull);
    if (!valid_guest_ptr(vt)) return false;
    return *(const uint64_t *)(uintptr_t)(vt + 0x58ull) == g_scrolllist_on_decide_addr;
}

static bool scrolllist_find_cell_by_hash(uint64_t sl, uint64_t pane_hash, uint32_t *out_linear) {
    if (pane_hash == 0 || pane_hash == FNV1A_EMPTY_HASH) return false;
    uint64_t vec = *(const uint64_t *)(uintptr_t)(sl + 0x5d8ull);
    if (!valid_guest_ptr(vec)) return false;
    uint64_t begin = *(const uint64_t *)(uintptr_t)(vec + 0x00ull);
    uint64_t end   = *(const uint64_t *)(uintptr_t)(vec + 0x08ull);
    if (!valid_guest_ptr(begin) || end <= begin) return false;
    uint64_t bytes = end - begin;
    if (bytes > 0x18ull * 512ull || (bytes % 0x18ull) != 0) return false;
    for (uint64_t p = begin; p < end; p += 0x18ull) {
        if (*(const uint64_t *)(uintptr_t)(p + 0x00ull) == pane_hash) {
            if (*(const uint8_t *)(uintptr_t)(p + 0x08ull) != 0) return false;  // recycled/free cell
            if (out_linear) *out_linear = *(const uint32_t *)(uintptr_t)(p + 0x0cull);
            return true;
        }
    }
    return false;
}

static bool scrolllist_has_active_index(uint64_t sl, uint32_t linear_idx) {
    uint64_t vec = *(const uint64_t *)(uintptr_t)(sl + 0x5d8ull);
    if (!valid_guest_ptr(vec)) return false;
    uint64_t begin = *(const uint64_t *)(uintptr_t)(vec + 0x00ull);
    uint64_t end   = *(const uint64_t *)(uintptr_t)(vec + 0x08ull);
    if (!valid_guest_ptr(begin) || end <= begin) return false;
    uint64_t bytes = end - begin;
    if (bytes > 0x18ull * 512ull || (bytes % 0x18ull) != 0) return false;
    for (uint64_t p = begin; p < end; p += 0x18ull) {
        if (*(const uint8_t *)(uintptr_t)(p + 0x08ull) == 0 &&
            *(const uint32_t *)(uintptr_t)(p + 0x0cull) == linear_idx) {
            return true;
        }
    }
    return false;
}

static bool scrolllist_sync_cursor(Cpu *c, uint64_t sl, uint32_t linear_idx, bool invoke_native) {
    uint64_t cursor = *(const uint64_t *)(uintptr_t)(sl + 0x650ull);
    if (!valid_guest_ptr(cursor)) return false;
    uint32_t cur_scroll = *(const uint32_t *)(uintptr_t)(cursor + 0x10ull);
    uint32_t dir        = *(const uint32_t *)(uintptr_t)(cursor + 0x28ull);
    uint32_t stride     = *(const uint32_t *)(uintptr_t)(cursor + (dir == 0 ? 0x20ull : 0x24ull));
    if (stride == 0) stride = 1;
    uint32_t new_scroll, new_local;
    if (linear_idx >= cur_scroll * stride) {
        new_scroll = cur_scroll;
        new_local  = linear_idx - cur_scroll * stride;
    } else {
        new_scroll = linear_idx / stride;
        new_local  = linear_idx % stride;
    }
    if (invoke_native && c && g_scrolllist_set_cursor_addr) {
        Cpu saved = *c;
        c->x[0] = sl;
        c->x[1] = new_local;
        c->x[2] = new_scroll;
        g_in_hook = true;
        guest_call(c, g_scrolllist_set_cursor_addr);
        g_in_hook = false;
        *c = saved;
    }
    // Always ensure cursor fields match linear_idx (guards against early-outs)
    *(uint32_t *)(uintptr_t)(cursor + 0x14ull) = new_local;
    *(uint32_t *)(uintptr_t)(cursor + 0x10ull) = new_scroll;
    *(uint32_t *)(uintptr_t)(sl + 0x698ull)    = new_local;
    *(uint32_t *)(uintptr_t)(sl + 0x69cull)    = new_scroll;
    return true;
}

static int scrolllist_on_child_decided_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t sl    = c->x[0];
    uint64_t child = c->x[1];
    uint32_t reason = (uint32_t)c->x[2];
    if (reason != 0 || !valid_guest_ptr(sl)) return 0;

    uint64_t cursor = *(const uint64_t *)(uintptr_t)(sl + 0x650ull);
    if (!valid_guest_ptr(cursor)) return 1;
    uint32_t scroll = *(const uint32_t *)(uintptr_t)(cursor + 0x10ull);
    uint32_t local  = *(const uint32_t *)(uintptr_t)(cursor + 0x14ull);
    uint32_t dir    = *(const uint32_t *)(uintptr_t)(cursor + 0x28ull);
    uint32_t stride = *(const uint32_t *)(uintptr_t)(cursor + (dir == 0 ? 0x20ull : 0x24ull));
    uint32_t idx    = local + stride * scroll;

    if (scrolllist_has_active_index(sl, idx)) return 0;

    // Cursor was stale/out-of-sync with the pooled visible cells — recover from the decided child widget!
    if (valid_guest_ptr(child)) {
        uint64_t hash = *(const uint64_t *)(uintptr_t)(child + 0x88ull);
        uint32_t lin_idx = 0;
        if (scrolllist_find_cell_by_hash(sl, hash, &lin_idx)) {
            scrolllist_sync_cursor(NULL, sl, lin_idx, false);
            if (scrolllist_has_active_index(sl, lin_idx)) return 0;
        }
    }
    LOG("[mouse_ui] prevented NULL ScrollList cell deref (sl=%llx cursor_idx=%u child=%llx)\n",
        (unsigned long long)sl, idx, (unsigned long long)child);
    return 1;
}

static void learn_focus_fn(uint64_t fn) {
    if (!valid_code_ptr(fn)) return;
    for (int i = 0; i < g_nfocus_fns; i++)
        if (g_focus_fns[i] == fn) return;
    if (g_nfocus_fns < MAX_FOCUS_FNS) g_focus_fns[g_nfocus_fns++] = fn;
}

static bool is_known_focus_fn(uint64_t fn) {
    for (int i = 0; i < g_nfocus_fns; i++)
        if (g_focus_fns[i] == fn) return true;
    return false;
}

void mouse_ui_on_pointer_move(float px, float py) {
    float old_x = atomic_load_explicit(&g_ptr_px, memory_order_relaxed);
    float old_y = atomic_load_explicit(&g_ptr_py, memory_order_relaxed);
    atomic_store_explicit(&g_ptr_px, px, memory_order_relaxed);
    atomic_store_explicit(&g_ptr_py, py, memory_order_relaxed);
    uint64_t f = renderer_game_frame();
    uint64_t sup = atomic_load_explicit(&g_wheel_suppress_until, memory_order_relaxed);
    float min_sq = (f < sup) ? (24.0f * 24.0f) : 2.25f;  // ignore small mouse twitches while spinning wheel
    float dx = px - old_x, dy = py - old_y;
    if (dx * dx + dy * dy >= min_sq) {
        atomic_store_explicit(&g_ptr_move_frame, f, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_ptr_move_seq, 1, memory_order_release);
    }
}

void mouse_ui_notify_wheel(void) {
    atomic_store_explicit(&g_wheel_suppress_until, renderer_game_frame() + 20, memory_order_relaxed);
}

void mouse_ui_on_pointer_click(float px, float py) {
    atomic_store_explicit(&g_ptr_px, px, memory_order_relaxed);
    atomic_store_explicit(&g_ptr_py, py, memory_order_relaxed);
    atomic_store_explicit(&g_click_px, px, memory_order_relaxed);
    atomic_store_explicit(&g_click_py, py, memory_order_relaxed);
    atomic_store_explicit(&g_click_frame, renderer_game_frame(), memory_order_relaxed);
    atomic_fetch_add_explicit(&g_click_seq, 1, memory_order_release);
}

bool mouse_ui_poll_unconsumed_click(void) {
    uint64_t seq = atomic_load_explicit(&g_click_seq, memory_order_acquire);
    uint64_t done = atomic_load_explicit(&g_click_consumed_seq, memory_order_acquire);
    if (seq == done) return false;
    uint64_t f = renderer_game_frame();
    uint64_t cf = atomic_load_explicit(&g_click_frame, memory_order_relaxed);
    if (f < cf + 2) return false;  // give active UIKit::Page::Update 2 frames to match an exact widget first
    if (atomic_compare_exchange_strong(&g_click_consumed_seq, &done, seq)) return true;
    return false;
}

bool mouse_ui_is_active(void) {
    uint64_t f = renderer_game_frame();
    uint64_t seen = atomic_load_explicit(&g_uikit_active_frame, memory_order_relaxed);
    return seen != 0 && f >= seen && (f - seen) <= 4;
}

bool mouse_ui_is_hovering_widget(void) {
    uint64_t f = renderer_game_frame();
    uint64_t seen = atomic_load_explicit(&g_hover_hit_frame, memory_order_relaxed);
    return seen != 0 && f >= seen && (f - seen) <= 3;
}

static bool pane_is_visible_and_root(uint64_t pane, float *root_w, float *root_h) {
    uint64_t cur = pane;
    uint64_t root = pane;
    for (int depth = 0; depth < 32; depth++) {
        if (!valid_guest_ptr(cur)) return false;
        uint8_t flags = *(const uint8_t *)(uintptr_t)(cur + 0x58ull);
        if ((flags & 1u) == 0) return false;
        root = cur;
        uint64_t parent = *(const uint64_t *)(uintptr_t)(cur + 0x18ull);
        if (parent == 0) break;
        if (parent == cur) return false;
        cur = parent;
    }
    float rw = *(const float *)(uintptr_t)(root + 0x50ull);
    float rh = *(const float *)(uintptr_t)(root + 0x54ull);
    if (isfinite(rw) && isfinite(rh) && rw >= 640.0f && rw <= 3840.0f && rh >= 360.0f && rh <= 2160.0f) {
        *root_w = rw;
        *root_h = rh;
    } else {
        *root_w = 1280.0f;
        *root_h = 720.0f;
    }
    return true;
}

static void box_expand_pane_own(uint64_t pane, float root_w, float root_h, Box2D *out) {
    float w = *(const float *)(uintptr_t)(pane + 0x50ull);
    float h = *(const float *)(uintptr_t)(pane + 0x54ull);
    if (!isfinite(w) || !isfinite(h) || w <= 0.5f || h <= 0.5f) return;

    uint8_t orig = *(const uint8_t *)(uintptr_t)(pane + 0x5bull);
    unsigned ox = orig & 3u;
    unsigned oy = (orig >> 2) & 3u;
    float l = (ox == 1u) ? 0.0f : (ox == 2u) ? -w : -0.5f * w;
    float t = (oy == 1u) ? 0.0f : (oy == 2u) ?  h :  0.5f * h;
    float r = l + w;
    float b = t - h;

    const float *m0 = (const float *)(uintptr_t)(pane + 0x70ull);
    const float *m1 = (const float *)(uintptr_t)(pane + 0x80ull);
    if (!isfinite(m0[0]) || !isfinite(m0[1]) || !isfinite(m0[3]) ||
        !isfinite(m1[0]) || !isfinite(m1[1]) || !isfinite(m1[3])) return;

    float lx[4] = { l, r, l, r };
    float ly[4] = { b, b, t, t };
    float min_x = 1e30f, max_x = -1e30f, min_y = 1e30f, max_y = -1e30f;
    for (int i = 0; i < 4; i++) {
        float gx = m0[0] * lx[i] + m0[1] * ly[i] + m0[3];
        float gy = m1[0] * lx[i] + m1[1] * ly[i] + m1[3];
        if (gx < min_x) min_x = gx;
        if (gx > max_x) max_x = gx;
        if (gy < min_y) min_y = gy;
        if (gy > max_y) max_y = gy;
    }
    float bw = max_x - min_x, bh = max_y - min_y;
    if (bw < 4.0f || bh < 4.0f) return;
    if (bw > root_w * 0.90f && bh > root_h * 0.90f) return;  // ignore full-screen backdrops

    if (!out->valid) {
        out->min_x = min_x; out->max_x = max_x;
        out->min_y = min_y; out->max_y = max_y;
        out->valid = true;
    } else {
        if (min_x < out->min_x) out->min_x = min_x;
        if (max_x > out->max_x) out->max_x = max_x;
        if (min_y < out->min_y) out->min_y = min_y;
        if (max_y > out->max_y) out->max_y = max_y;
    }
}

static void box_collect_children(uint64_t pane, float root_w, float root_h, Box2D *out, int depth, int *budget) {
    if (depth > 6 || *budget <= 0 || !valid_guest_ptr(pane)) return;
    uint64_t head = pane + 0x20ull;
    uint64_t node = *(const uint64_t *)(uintptr_t)(pane + 0x28ull);
    int steps = 0;
    while (node != head && valid_guest_ptr(node) && steps++ < 64 && *budget > 0) {
        (*budget)--;
        uint64_t child = node - 0x08ull;
        if (!valid_guest_ptr(child)) break;
        uint8_t flags = *(const uint8_t *)(uintptr_t)(child + 0x58ull);
        if (flags & 1u) {
            box_expand_pane_own(child, root_w, root_h, out);
            box_collect_children(child, root_w, root_h, out, depth + 1, budget);
        }
        uint64_t next = *(const uint64_t *)(uintptr_t)(child + 0x10ull);
        if (next == node) break;
        node = next;
    }
}

static uint64_t lookup_widget_pane(uint64_t widget) {
    uint64_t hash = *(const uint64_t *)(uintptr_t)(widget + 0x88ull);
    if (hash == 0 || hash == FNV1A_EMPTY_HASH) return 0;
    uint64_t adapter = *(const uint64_t *)(uintptr_t)(widget + 0x98ull);
    if (!valid_guest_ptr(adapter)) return 0;
    uint64_t layout = *(const uint64_t *)(uintptr_t)(adapter + 0x58ull);
    if (!valid_guest_ptr(layout)) return 0;
    uint64_t table = *(const uint64_t *)(uintptr_t)(layout + 0x220ull);
    uint64_t count = *(const uint64_t *)(uintptr_t)(layout + 0x228ull);
    if (!valid_guest_ptr(table) || count == 0 || count > 4096) return 0;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t entry = table + i * 16ull;
        if (*(const uint64_t *)(uintptr_t)entry == hash) {
            uint64_t pane = *(const uint64_t *)(uintptr_t)(entry + 8ull);
            return valid_guest_ptr(pane) ? pane : 0;
        }
    }
    return 0;
}

typedef struct {
    WidgetCandidate list[MAX_CANDIDATES];
    int count;
    bool any_busy;
    bool any_selectable;
    int visited;
} TreeScan;

static void scan_tree(uint64_t w, TreeScan *s, int depth) {
    if (!valid_guest_ptr(w) || depth > 32 || s->visited >= 512) return;
    s->visited++;

    if (*(const uint8_t *)(uintptr_t)(w + 0x81ull) != 0) s->any_busy = true;

    uint64_t vtable = *(const uint64_t *)(uintptr_t)(w + 0x00ull);
    uint64_t set_focus_fn = 0;
    if (valid_guest_ptr(vtable)) {
        set_focus_fn = *(const uint64_t *)(uintptr_t)(vtable + 0x50ull);
        if (*(const uint8_t *)(uintptr_t)(w + 0x80ull) != 0) learn_focus_fn(set_focus_fn);
    }

    uint8_t enabled = *(const uint8_t *)(uintptr_t)(w + 0x82ull);
    uint8_t visible = *(const uint8_t *)(uintptr_t)(w + 0x83ull);

    if (enabled && visible && is_known_focus_fn(set_focus_fn)) {
        uint32_t decide_state = *(const uint32_t *)(uintptr_t)(w + 0xa0ull);
        uint8_t can_decide = *(const uint8_t *)(uintptr_t)(w + 0x142ull);
        s->any_selectable = true;
        bool sl_ok = true;
        uint64_t parent = *(const uint64_t *)(uintptr_t)(w + 0x68ull);
        if (is_scrolllist_widget(parent)) {
            uint64_t hash = *(const uint64_t *)(uintptr_t)(w + 0x88ull);
            sl_ok = scrolllist_find_cell_by_hash(parent, hash, NULL);
        }
        if (sl_ok && decide_state == 0 && can_decide != 0 && s->count < MAX_CANDIDATES) {
            uint64_t pane = lookup_widget_pane(w);
            float rw = 1280.0f, rh = 720.0f;
            if (pane && pane_is_visible_and_root(pane, &rw, &rh)) {
                Box2D box = { 0, 0, 0, 0, false };
                box_expand_pane_own(pane, rw, rh, &box);
                if (!box.valid) {
                    int budget = 96;
                    box_collect_children(pane, rw, rh, &box, 0, &budget);
                }
                if (box.valid) {
                    float bw = box.max_x - box.min_x;
                    float bh = box.max_y - box.min_y;
                    if (bw >= 4.0f && bh >= 4.0f && !(bw > rw * 0.90f && bh > rh * 0.90f)) {
                        WidgetCandidate *cand = &s->list[s->count++];
                        cand->widget = w;
                        cand->set_focus_fn = set_focus_fn;
                        cand->min_x = box.min_x;
                        cand->max_x = box.max_x;
                        cand->min_y = box.min_y;
                        cand->max_y = box.max_y;
                        cand->root_w = rw;
                        cand->root_h = rh;
                        cand->area = bw * bh;
                    }
                }
            }
        }
    }

    if (visible) {
        uint64_t child = *(const uint64_t *)(uintptr_t)(w + 0x78ull);
        int sib_guard = 0;
        while (valid_guest_ptr(child) && sib_guard++ < 128 && s->visited < 512) {
            scan_tree(child, s, depth + 1);
            uint64_t next = *(const uint64_t *)(uintptr_t)(child + 0x70ull);
            if (next == child) break;
            child = next;
        }
    }
}

static bool pixel_to_layout(float px, float py, float root_w, float root_h, float *lx, float *ly) {
    double r0 = g_present_rect[0], r1 = g_present_rect[1];
    double r2 = g_present_rect[2], r3 = g_present_rect[3];
    if (r2 <= 1.0 || r3 <= 1.0) return false;
    double u = (px - r0) / r2;
    double v = (py - r1) / r3;
    if (u < -0.02 || u > 1.02 || v < -0.02 || v > 1.02) return false;
    *lx = (float)((u - 0.5) * (double)root_w);
    *ly = (float)((0.5 - v) * (double)root_h);
    return true;
}

static const WidgetCandidate *hit_test(const TreeScan *s, float px, float py) {
    const WidgetCandidate *best = NULL;
    for (int i = 0; i < s->count; i++) {
        const WidgetCandidate *cand = &s->list[i];
        float lx, ly;
        if (!pixel_to_layout(px, py, cand->root_w, cand->root_h, &lx, &ly)) continue;
        // Small 2-unit tolerance helps thin list rows feel responsive
        if (lx >= cand->min_x - 2.0f && lx <= cand->max_x + 2.0f &&
            ly >= cand->min_y - 2.0f && ly <= cand->max_y + 2.0f) {
            if (!best || cand->area < best->area) best = cand;
        }
    }
    return best;
}

static void invoke_set_focus(Cpu *c, uint64_t widget, uint64_t set_focus_fn) {
    if (!valid_guest_ptr(widget) || !valid_code_ptr(set_focus_fn)) return;
    // If this widget is a pooled cell inside a UIKit::ScrollList, keep the ScrollList cursor in sync!
    uint64_t parent = *(const uint64_t *)(uintptr_t)(widget + 0x68ull);
    if (is_scrolllist_widget(parent)) {
        uint64_t hash = *(const uint64_t *)(uintptr_t)(widget + 0x88ull);
        uint32_t lin_idx = 0;
        if (scrolllist_find_cell_by_hash(parent, hash, &lin_idx)) {
            scrolllist_sync_cursor(c, parent, lin_idx, true);
        }
    }
    if (*(const uint8_t *)(uintptr_t)(widget + 0x80ull) != 0) return;  // already focused
    Cpu saved = *c;
    c->x[0] = widget;
    g_in_hook = true;
    guest_call(c, set_focus_fn);
    g_in_hook = false;
    *c = saved;
}

static bool tree_is_busy(uint64_t w, int depth, int *budget) {
    if (!valid_guest_ptr(w) || depth > 32 || *budget <= 0) return false;
    (*budget)--;
    if (*(const uint8_t *)(uintptr_t)(w + 0x81ull) != 0) return true;
    uint64_t child = *(const uint64_t *)(uintptr_t)(w + 0x78ull);
    int sib_guard = 0;
    while (valid_guest_ptr(child) && sib_guard++ < 128 && *budget > 0) {
        if (tree_is_busy(child, depth + 1, budget)) return true;
        uint64_t next = *(const uint64_t *)(uintptr_t)(child + 0x70ull);
        if (next == child) break;
        child = next;
    }
    return false;
}

static int page_update_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    if (g_in_hook) return 0;

    uint64_t page = c->x[0];
    if (!valid_guest_ptr(page)) return 0;
    if (*(const uint8_t *)(uintptr_t)(page + 0x62ull) != 0) return 0;  // suspended
    if (*(const uint8_t *)(uintptr_t)(page + 0x60ull) == 0) return 0;  // input disabled
    uint64_t root = *(const uint64_t *)(uintptr_t)(page + 0x58ull);
    if (!valid_guest_ptr(root)) return 0;

    uint64_t frame = renderer_game_frame();

    TreeScan scan;
    memset(&scan, 0, sizeof scan);
    scan_tree(root, &scan, 0);

    if (scan.count == 0) return 0;
    atomic_store_explicit(&g_uikit_active_frame, frame, memory_order_relaxed);

    // Deferred decide pulse if SetFocus briefly marked the tree busy on the previous frame
    if (g_deferred_page == page) {
        if (frame > g_deferred_until_frame) {
            g_deferred_page = 0;
        } else if (!scan.any_busy) {
            *(uint64_t *)(uintptr_t)(page + 0x70ull) |= UIKIT_BTN_DECIDE_BIT;  // hold
            *(uint64_t *)(uintptr_t)(page + 0x78ull) |= UIKIT_BTN_DECIDE_BIT;  // trigger
            g_deferred_page = 0;
            return 0;
        }
    }

    if (scan.any_busy) return 0;

    float ptr_px = atomic_load_explicit(&g_ptr_px, memory_order_relaxed);
    float ptr_py = atomic_load_explicit(&g_ptr_py, memory_order_relaxed);
    const WidgetCandidate *hover = hit_test(&scan, ptr_px, ptr_py);
    if (hover) atomic_store_explicit(&g_hover_hit_frame, frame, memory_order_relaxed);

    // Hover focus: ONLY when the pointer recently moved (never fights keyboard / gamepad navigation)
    uint64_t move_seq = atomic_load_explicit(&g_ptr_move_seq, memory_order_acquire);
    uint64_t move_frame = atomic_load_explicit(&g_ptr_move_frame, memory_order_relaxed);
    if (move_seq != g_last_move_seq && hover && frame >= move_frame && (frame - move_frame) <= 6) {
        g_last_move_seq = move_seq;
        if (*(const uint8_t *)(uintptr_t)(hover->widget + 0x80ull) == 0) {
            invoke_set_focus(c, hover->widget, hover->set_focus_fn);
            if (ENV("LARECOMP_MOUSE_UI_DEBUG")) {
                LOG("[mouse_ui] hover focus widget=%llx box=[%.0f..%.0f, %.0f..%.0f] root=%.0fx%.0f\n",
                    (unsigned long long)hover->widget, hover->min_x, hover->max_x, hover->min_y, hover->max_y,
                    hover->root_w, hover->root_h);
            }
        }
    }

    // Pending click / tap: focus the exact widget under the click and trigger native Decide (A)
    uint64_t click_seq = atomic_load_explicit(&g_click_seq, memory_order_acquire);
    uint64_t consumed = atomic_load_explicit(&g_click_consumed_seq, memory_order_acquire);
    if (click_seq != g_last_click_seq && click_seq != consumed) {
        uint64_t cframe = atomic_load_explicit(&g_click_frame, memory_order_relaxed);
        if (frame > cframe + 8) {
            g_last_click_seq = click_seq;
        } else {
            float cpx = atomic_load_explicit(&g_click_px, memory_order_relaxed);
            float cpy = atomic_load_explicit(&g_click_py, memory_order_relaxed);
            const WidgetCandidate *hit = hit_test(&scan, cpx, cpy);
            if (hit) {
                g_last_click_seq = click_seq;
                atomic_store_explicit(&g_click_consumed_seq, click_seq, memory_order_release);
                atomic_store_explicit(&g_hover_hit_frame, frame, memory_order_relaxed);
                if (*(const uint8_t *)(uintptr_t)(hit->widget + 0x80ull) == 0) {
                    invoke_set_focus(c, hit->widget, hit->set_focus_fn);
                }
                int budget = 512;
                if (tree_is_busy(root, 0, &budget)) {
                    g_deferred_page = page;
                    g_deferred_until_frame = frame + 8;
                } else {
                    *(uint64_t *)(uintptr_t)(page + 0x70ull) |= UIKIT_BTN_DECIDE_BIT;  // hold
                    *(uint64_t *)(uintptr_t)(page + 0x78ull) |= UIKIT_BTN_DECIDE_BIT;  // trigger
                }
                if (ENV("LARECOMP_MOUSE_UI_DEBUG")) {
                    LOG("[mouse_ui] click widget=%llx box=[%.0f..%.0f, %.0f..%.0f] (cands=%d)\n",
                        (unsigned long long)hit->widget, hit->min_x, hit->max_x, hit->min_y, hit->max_y, scan.count);
                }
            }
        }
    }

    return 0;  // let original UIKit::Page::Update dispatch input & animations
}

void mouse_ui_configure(void) {
    static bool hooked;
    uint64_t page_update = rt_addr(UIKIT_PAGE_UPDATE_EEVEE);
    uint64_t focus_fn = rt_addr(UIKIT_SELECTABLE_FOCUS_EEVEE);
    g_scrolllist_on_decide_addr = rt_addr(UIKIT_SCROLLLIST_ON_DECIDE_EEVEE);
    g_scrolllist_set_cursor_addr = rt_addr(UIKIT_SCROLLLIST_SET_CUR_EEVEE);
    if (focus_fn) learn_focus_fn(focus_fn);
    if (!page_update || hooked) return;
    hooked = true;
    rt_register_fnhook(UIKIT_PAGE_UPDATE_EEVEE, page_update_hook);
    if (g_scrolllist_on_decide_addr) {
        rt_register_fnhook(UIKIT_SCROLLLIST_ON_DECIDE_EEVEE, scrolllist_on_child_decided_hook);
    }
    LOG("[mouse_ui] direct UIKit mouse/touch hooks armed (PAGE_UPDATE=%llx, SET_FOCUS=%llx, SL_DECIDE=%llx)\n",
        (unsigned long long)page_update, (unsigned long long)focus_fn,
        (unsigned long long)g_scrolllist_on_decide_addr);
}
