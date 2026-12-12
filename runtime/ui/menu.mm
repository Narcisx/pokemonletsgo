// In-game overlay (Dear ImGui on the Vulkan renderer; input fed from SDL events): the "close the game?" question
// (Esc, F1 or Minus + Plus on a controller), the F12 settings (tabs: graphics, image and sound, advanced - the same
// pages as the start screen's, runtime/ui/settings_ui.mm), the name entry the game asks for (runtime/hle/swkbd.c), the
// FPS counter and the controller's finger on the touch screen (runtime/hle/input.c).
// LARECOMP_MENU_KEY=<SDL scancode name> ("F10", "Insert"...): another key for the F12 settings (Steam takes F12 for
// screenshots by default).
//
// Threads: SDL events arrive on the main thread and are queued; the overlay is laid out and drawn on the render
// thread inside backend_present, after the game image, into the same window image.
#include <SDL3/SDL.h>
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <atomic>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_vulkan.h"
#include "osk.h"
#include "settings_ui.h"
extern "C" bool vk_imgui_backend_init(void);  // runtime/nvn/vulkan/imgui_glue.cpp

extern "C" {
#include "../hle.h"
#include "../input_bind.h"
#include "../settings.h"
#include "menu.h"
#include "../paths.h"
#include "../net/net_core.h"
#include "../net/net_battle.h"
#include "../net/net_trade.h"
void input_reset(void);
uint64_t rt_addr(uint64_t eevee);  // runtime/fnhook.c (0: a build without the tables the frame rate modes need)
bool input_finger_cursor(float *x, float *y, bool *down);  // runtime/hle/input.c
extern double g_present_rect[4];                           // runtime/hle/input.c
bool input_get_drag_stick(float *ox, float *oy, float *cx, float *cy);  // runtime/hle/input.c
bool input_is_gyro_aiming(void);                           // runtime/hle/input.c
}

// ------------------------------------------------------------------ language
// English, Portuguese or Russian (issue #1), from the system's language (runtime/ui/settings_ui.h)
#define M UI_T

// ------------------------------------------------------------------ state shared with the main thread
static std::atomic<bool> g_open{false};   // the "close the game?" question is up
static std::atomic<bool> g_cfg{false};    // the F12 settings are up
static std::atomic<bool> g_trade{false};  // the F8 online trade window is up
static std::atomic<bool> g_pvp{false};    // the F9 online PvP duel window is up
static uint32_t g_trade_anim_seen_seq = 0;
static bool g_trade_anim_active = false;
static float g_trade_anim_t = 0.0f;
static NetTradeAnimInfo g_trade_anim_info = {};
static int g_cfg_tab;                    // the F12 settings' tab: graphics, image and sound, advanced (render thread)
// Ctrl (the controller's top face button: Y on Xbox, X on Nintendo) in the F12 settings: half the size, in the bottom
// right corner, no darkening of the game - to tune the effects seeing most of the image. Hidden: not in the prompts.
// (LARECOMP_MENU_SMALL=1: so from the start, for screenshots)
static bool g_cfg_small = getenv("LARECOMP_MENU_SMALL") != NULL;
static std::atomic<bool> g_want_fullscreen_apply{false};
static SDL_Window *g_menu_win = NULL;

static void finger_to_px(const SDL_TouchFingerEvent &tf, float *px, float *py) {
    SDL_Window *w = SDL_GetWindowFromID(tf.windowID);
    if (!w) w = g_menu_win;
    int pw = 0, ph = 0;
    if (w) SDL_GetWindowSizeInPixels(w, &pw, &ph);
    if (pw <= 0 || ph <= 0) {
        pw = (int)(g_present_rect[0] * 2.0 + g_present_rect[2]);
        ph = (int)(g_present_rect[1] * 2.0 + g_present_rect[3]);
    }
    *px = tf.x * (float)pw;
    *py = tf.y * (float)ph;
}

struct QEvent {
    enum { KEY, ANALOG, MOUSE_POS, MOUSE_BUTTON, WHEEL, TEXT } kind;
    ImGuiKey key;
    bool down;
    float value, x, y;
    int button;
    char text[32];
};
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static std::vector<QEvent> q_events;
static float g_pixel_density = 1;

static void push(const QEvent &e) {
    pthread_mutex_lock(&q_lock);
    q_events.push_back(e);
    pthread_mutex_unlock(&q_lock);
}

static void set_trade(bool open);
static void set_pvp(bool open);
bool menu_is_open(void) { return g_open.load(); }
static void set_open(bool open) {
    if (open == g_open.load()) return;
    if (open) { set_trade(false); set_pvp(false); }
    g_open.store(open);
    input_reset();  // nothing held while the question had focus leaks into the game
    if (!open) settings_save();
}
static void set_cfg(bool open) {
    if (open == g_cfg.load()) return;
    if (open) { set_open(false); set_trade(false); set_pvp(false); }
    g_cfg.store(open);
    input_reset();
    if (!open) settings_save();
}
static void set_trade(bool open) {
    if (open == g_trade.load()) return;
    if (open) { set_open(false); set_cfg(false); set_pvp(false); }
    else { g_trade_anim_active = false; }
    g_trade.store(open);
    net_trade_set_open(open);
    input_reset();
}
static void set_pvp(bool open) {
    if (open == g_pvp.load()) return;
    if (open) { set_open(false); set_cfg(false); set_trade(false); }
    g_pvp.store(open);
    net_pvp_set_open(open);
    input_reset();
}
// (LARECOMP_MENU_AT: runtime/nvn/vulkan/device.c; LARECOMP_MENU_PAGE=cfg / adv / <tab number>: the F12 settings on that
// tab instead - cfg the first, adv the advanced one)
extern "C" void menu_test_open(void) {
    const char *pg = getenv("LARECOMP_MENU_PAGE");
    if (!pg) { set_open(true); return; }
    g_cfg_tab = !strcmp(pg, "adv") ? 2 : atoi(pg);
    set_cfg(true);
}

static ImGuiKey key_from_scancode(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_UP: return ImGuiKey_UpArrow;
    case SDL_SCANCODE_DOWN: return ImGuiKey_DownArrow;
    case SDL_SCANCODE_LEFT: return ImGuiKey_LeftArrow;
    case SDL_SCANCODE_RIGHT: return ImGuiKey_RightArrow;
    case SDL_SCANCODE_RETURN: return ImGuiKey_Enter;
    case SDL_SCANCODE_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDL_SCANCODE_SPACE: return ImGuiKey_Space;
    case SDL_SCANCODE_TAB: return ImGuiKey_Tab;
    case SDL_SCANCODE_BACKSPACE: return ImGuiKey_Backspace;
    case SDL_SCANCODE_DELETE: return ImGuiKey_Delete;
    case SDL_SCANCODE_HOME: return ImGuiKey_Home;
    case SDL_SCANCODE_END: return ImGuiKey_End;
    case SDL_SCANCODE_LSHIFT: return ImGuiKey_LeftShift;
    case SDL_SCANCODE_RSHIFT: return ImGuiKey_RightShift;
    case SDL_SCANCODE_LCTRL: return ImGuiKey_LeftCtrl;
    case SDL_SCANCODE_RCTRL: return ImGuiKey_RightCtrl;
    case SDL_SCANCODE_A: return ImGuiKey_A;
    case SDL_SCANCODE_C: return ImGuiKey_C;
    case SDL_SCANCODE_V: return ImGuiKey_V;
    case SDL_SCANCODE_X: return ImGuiKey_X;
    case SDL_SCANCODE_Z: return ImGuiKey_Z;
    default: return ImGuiKey_None;
    }
}

// A confirms, B goes back, as in the game: by the controller layout (runtime/hle/bindings.c) - Nintendo: A the right
// face button, B the bottom one; Xbox and Nintendo with A / B swapped: A the bottom one, B the right one.
static ImGuiKey key_from_pad(Uint8 b) {
    bool xbox = bind_layout() != BIND_LAYOUT_NINTENDO;  // (A on the bottom button)
    switch (b) {
    case SDL_GAMEPAD_BUTTON_EAST: return xbox ? ImGuiKey_GamepadFaceRight : ImGuiKey_GamepadFaceDown;   // activate (Nintendo)
    case SDL_GAMEPAD_BUTTON_SOUTH: return xbox ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight;  // cancel / back (Nintendo)
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

// ---- software keyboard (runtime/hle/swkbd.c: the game's name entry) ------------------------------------------
// The game thread waits in menu_keyboard_run (re-presenting the last frame); this dialog takes the text: typed
// directly when the player last used a keyboard, an on-screen keyboard (d-pad + A, B deletes, Start / + OK) when
// they last used a controller.
static std::atomic<int> g_kbd{0};  // 1 open, 2 confirmed, 3 cancelled
static std::atomic<bool> g_last_pad{false};
static char g_kbd_text[96];
static int g_kbd_max = 8;
static bool capturing() { return g_open.load() || g_cfg.load() || g_trade.load() || g_pvp.load() || g_kbd.load() == 1; }
// The game gets no input while this is true (runtime/hle/input.c): the question, the settings or the name entry is up.
extern "C" bool menu_input_captured(void) { return capturing(); }

static SDL_Scancode cfg_key(void) {
    static SDL_Scancode k = SDL_SCANCODE_UNKNOWN;
    if (k == SDL_SCANCODE_UNKNOWN) {
        const char *e = getenv("LARECOMP_MENU_KEY");
        k = e && *e ? SDL_GetScancodeFromName(e) : SDL_SCANCODE_UNKNOWN;
        if (k == SDL_SCANCODE_UNKNOWN) k = SDL_SCANCODE_F12;
    }
    return k;
}

bool menu_handle_event(const SDL_Event *e) {
    static bool back_down, start_down;
    if (e->type == SDL_EVENT_KEY_DOWN) g_last_pad = false;
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) g_last_pad = true;
    bool typing = g_kbd.load() == 1;  // (the name entry: keys are text, not shortcuts)
    if (typing && e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {  // Enter confirms, Esc cancels
        if (e->key.scancode == SDL_SCANCODE_RETURN || e->key.scancode == SDL_SCANCODE_KP_ENTER) { g_kbd = 2; return true; }
        if (e->key.scancode == SDL_SCANCODE_ESCAPE) { g_kbd = 3; return true; }
    }
    if (typing && e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e->gbutton.button == SDL_GAMEPAD_BUTTON_START) {
        g_kbd = 2;
        return true;
    }
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        if (!e->key.repeat && !typing && (e->key.scancode == SDL_SCANCODE_F9 || (e->key.scancode == SDL_SCANCODE_ESCAPE && g_pvp.load()))) {
            set_pvp(e->key.scancode == SDL_SCANCODE_ESCAPE ? false : !g_pvp.load());
            return true;
        }
        if (!e->key.repeat && !typing && (e->key.scancode == SDL_SCANCODE_F8 || (e->key.scancode == SDL_SCANCODE_ESCAPE && g_trade.load()))) {
            set_trade(e->key.scancode == SDL_SCANCODE_ESCAPE ? false : !g_trade.load());
            return true;
        }
        if (!e->key.repeat && !typing && (e->key.scancode == cfg_key() || (e->key.scancode == SDL_SCANCODE_ESCAPE && g_cfg.load()))) {
            set_cfg(e->key.scancode == SDL_SCANCODE_ESCAPE ? false : !g_cfg.load());  // (Esc closes the settings)
            return true;
        }
        if (!e->key.repeat && (e->key.scancode == SDL_SCANCODE_F1 ||
                               (e->key.scancode == SDL_SCANCODE_ESCAPE && !g_open.load()))) {
            if (!typing) { set_cfg(false); set_open(!g_open.load()); }  // (Esc with the question up goes to it below: "Não")
            return true;
        }
        if (!e->key.repeat && (e->key.scancode == SDL_SCANCODE_F11 ||
                               (e->key.scancode == SDL_SCANCODE_RETURN && (e->key.mod & (SDL_KMOD_ALT | SDL_KMOD_GUI))))) {
            g_settings.fullscreen = !g_settings.fullscreen;
            g_want_fullscreen_apply.store(true);
            settings_save();
            return true;
        }
        /* fallthrough */
    case SDL_EVENT_KEY_UP: {
        if (!capturing()) return false;
        bool down = e->type == SDL_EVENT_KEY_DOWN;
        if (down && e->key.scancode == SDL_SCANCODE_ESCAPE) {
            QEvent q = {};
            q.kind = QEvent::KEY; q.key = ImGuiKey_Escape; q.down = true; push(q);
            q.down = false; push(q);
            return true;
        }
        ImGuiKey k = key_from_scancode(e->key.scancode);
        if (k != ImGuiKey_None) { QEvent q = {}; q.kind = QEvent::KEY; q.key = k; q.down = down; push(q); }
        return true;
    }
    case SDL_EVENT_TEXT_INPUT:
        if (!capturing()) return false;
        { QEvent q = {}; q.kind = QEvent::TEXT; strlcpy(q.text, e->text.text, sizeof q.text); push(q); }
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        bool down = e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_BACK) back_down = down;
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_START) start_down = down;
        if (down && !typing && ((back_down && start_down) || e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE)) {
            set_cfg(false);
            set_open(!g_open.load());
            return true;
        }
        if (!capturing()) return false;
        ImGuiKey k = key_from_pad(e->gbutton.button);
        if (k != ImGuiKey_None) { QEvent q = {}; q.kind = QEvent::KEY; q.key = k; q.down = down; push(q); }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        if (!capturing()) return false;
        float v = e->gaxis.value / 32767.0f;
        QEvent q = {};
        q.kind = QEvent::ANALOG;
        switch (e->gaxis.axis) {
        case SDL_GAMEPAD_AXIS_LEFTX:
            q.key = ImGuiKey_GamepadLStickLeft; q.value = v < -0.3f ? -v : 0; push(q);
            q.key = ImGuiKey_GamepadLStickRight; q.value = v > 0.3f ? v : 0; push(q);
            break;
        case SDL_GAMEPAD_AXIS_LEFTY:
            q.key = ImGuiKey_GamepadLStickUp; q.value = v < -0.3f ? -v : 0; push(q);
            q.key = ImGuiKey_GamepadLStickDown; q.value = v > 0.3f ? v : 0; push(q);
            break;
        default: break;
        }
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION:
        if (!capturing() || e->motion.which == SDL_TOUCH_MOUSEID) return false;
        { QEvent q = {}; q.kind = QEvent::MOUSE_POS; q.x = e->motion.x * g_pixel_density; q.y = e->motion.y * g_pixel_density; push(q); }
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        if (!capturing() || e->button.which == SDL_TOUCH_MOUSEID) return false;
        {
            QEvent q = {};
            q.kind = QEvent::MOUSE_BUTTON;
            q.button = e->button.button == SDL_BUTTON_LEFT ? 0 : e->button.button == SDL_BUTTON_RIGHT ? 1 : 2;
            q.down = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            push(q);
        }
        return true;
    case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_MOTION: case SDL_EVENT_FINGER_UP: {
        if (!capturing()) return false;
        float px, py;
        finger_to_px(e->tfinger, &px, &py);
        QEvent qp = {}; qp.kind = QEvent::MOUSE_POS; qp.x = px; qp.y = py; push(qp);
        if (e->type != SDL_EVENT_FINGER_MOTION) {
            QEvent qb = {}; qb.kind = QEvent::MOUSE_BUTTON; qb.button = 0;
            qb.down = e->type == SDL_EVENT_FINGER_DOWN;
            push(qb);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (!capturing()) return false;
        { QEvent q = {}; q.kind = QEvent::WHEEL; q.x = e->wheel.x; q.y = e->wheel.y; push(q); }
        return true;
    default:
        return false;
    }
}

void menu_apply_window_requests(void *win) {
    SDL_Window *w = (SDL_Window *)win;
    g_menu_win = w;
    g_pixel_density = SDL_GetWindowPixelDensity(w);
    static bool text_input;
    bool want_text = capturing();
    if (want_text != text_input) {
        if (want_text) SDL_StartTextInput(w);
        else SDL_StopTextInput(w);
        text_input = want_text;
    }
    // F11 / Alt+Enter only: the setting itself is applied where the window is made (ui_window_init) and handed to the game
    // (runtime/ui/launcher_lg.mm window_as_game) - applied here on the first call too, the start screen (which calls this
    // each frame) went back to full screen right after taking its own size
    if (g_want_fullscreen_apply.exchange(false)) SDL_SetWindowFullscreen(w, g_settings.fullscreen);
}

// ------------------------------------------------------------------ render thread
static bool g_inited;
static ImGuiContext *g_ctx;  // ours: the start screen has its own context
static ImFont *g_font, *g_font_big;  // the FPS counter and the name entry
static ImFont *g_menu_font;          // the "close the game?" question (Baloo 2, as on the start screen)

static void init(void) {
    IMGUI_CHECKVERSION();
    ui_pick_language();
    g_ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.IniFilename = NULL;
    UiFonts f = ui_load_fonts();
    g_font = f.body, g_font_big = f.big, g_menu_font = f.title;
    ui_style();
    g_ui_tips_in_box = true;  // (the settings show the descriptions in their box)
    vk_imgui_backend_init();
    g_inited = true;
}

static void drain_events(ImGuiIO &io) {
    pthread_mutex_lock(&q_lock);
    std::vector<QEvent> ev;
    ev.swap(q_events);
    pthread_mutex_unlock(&q_lock);
    for (const QEvent &q : ev) {
        switch (q.kind) {
        case QEvent::KEY: io.AddKeyEvent(q.key, q.down); break;
        case QEvent::ANALOG: io.AddKeyAnalogEvent(q.key, q.value > 0.1f, q.value); break;
        case QEvent::MOUSE_POS: io.AddMousePosEvent(q.x, q.y); break;
        case QEvent::MOUSE_BUTTON: io.AddMouseButtonEvent(q.button, q.down); break;
        case QEvent::WHEEL: io.AddMouseWheelEvent(q.x, q.y); break;
        case QEvent::TEXT: io.AddInputCharactersUTF8(q.text); break;
        }
    }
}

// Reboot (runtime/main.c): the game is gone - the question and the name entry close; the ImGui context stays.
RT_ON_RESET(menu_reset) {
    set_open(false);
    set_cfg(false);
    set_trade(false);
    g_trade_anim_seen_seq = 0;
    g_trade_anim_active = false;
    g_trade_anim_t = 0.0f;
    memset(&g_trade_anim_info, 0, sizeof(g_trade_anim_info));
    g_kbd = 0;
    osk_cancel();
    pthread_mutex_lock(&q_lock);
    q_events.clear();
    pthread_mutex_unlock(&q_lock);
}

static void keyboard_draw(ImGuiIO &io, float scale) {
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 120));
    float w = fminf(io.DisplaySize.x * 0.9f, 1100 * scale);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, 0), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, 0);
    ImGui::Begin("##kbd", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor();
    ui_window_backdrop();
    ImGui::PushFont(g_font_big);
    ImGui::TextColored(UI_TEXT, "%s", M("Enter a name", "Digite o nome", "Введите имя"));
    ImGui::PopFont();
    static bool was_open, was_pad;
    bool pad = g_last_pad.load(), appearing = !was_open || pad != was_pad;  // (switching device: focus the new one)
    was_open = true, was_pad = pad;
    if (!pad) {  // keyboard: type straight into the field
        if (appearing) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        ImGui::PushFont(g_font_big);
        ImGui::InputText("##name", g_kbd_text, (size_t)(g_kbd_max * 4 + 1 < (int)sizeof g_kbd_text ? g_kbd_max * 4 + 1 : sizeof g_kbd_text),
                         ImGuiInputTextFlags_CallbackCharFilter,
                         [](ImGuiInputTextCallbackData *d) -> int { return d->EventChar < 0x20 ? 1 : 0; });
        ImGui::PopFont();
        if ((int)strlen(g_kbd_text) > g_kbd_max) g_kbd_text[g_kbd_max] = 0;
        ImGui::TextDisabled("%s      (%d / %d)", M("Enter  confirms      Esc  cancels", "Enter  confirma      Esc  cancela",
                                                   "Enter  готово      Esc  отмена"),
                            (int)strlen(g_kbd_text), g_kbd_max);
    } else {  // controller: on-screen keyboard (osk.mm)
        int r = osk_keys(g_kbd_text, sizeof g_kbd_text, g_kbd_max, appearing, scale, g_font_big);
        if (r) g_kbd = r > 0 ? 2 : 3;  // (Start / + confirms in menu_handle_event too)
    }
    ImGui::End();
    if (g_kbd.load() != 1) was_open = false;
}

// Game thread (runtime/hle/swkbd.c): show the dialog, re-present the last frame until it's answered.
// Returns 1 confirmed (out = text, UTF-8), 0 cancelled.
extern "C" int menu_keyboard_run(const char *initial, int max_len, char *out, int cap) {
    extern void backend_represent(void);
    snprintf(g_kbd_text, sizeof g_kbd_text, "%s", initial ? initial : "");
    g_kbd_max = max_len > 0 && max_len < (int)sizeof g_kbd_text / 4 ? max_len : 8;
    input_reset();
    g_kbd = 1;
    // (test) LARECOMP_KBD_AUTO=<text>: answer at once
    if (getenv("LARECOMP_KBD_AUTO")) { snprintf(g_kbd_text, sizeof g_kbd_text, "%s", getenv("LARECOMP_KBD_AUTO")); g_kbd = 2; }
    while (g_kbd.load() == 1 && !g_rt_unwind) {  // ~60 Hz (a reboot cancels)
        uint64_t t0 = SDL_GetTicks();
        backend_represent();
        uint64_t dt = SDL_GetTicks() - t0;
        if (dt < 16) SDL_Delay((uint32_t)(16 - dt));
    }
    bool ok = g_kbd.load() == 2 && g_kbd_text[0];
    if (ok) snprintf(out, cap, "%s", g_kbd_text);
    g_kbd = 0;
    input_reset();
    return ok;
}

// "Close the game?" - Não has the focus first (Enter / A by reflex keeps playing); B / Esc answer Não.
static void quit_draw(ImGuiIO &io, float scale) {
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 110));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, 0);
    ImGui::Begin("##quit", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor();
    ui_window_backdrop();
    ui_title(g_menu_font, M("Close the game?", "Deseja fechar o jogo?", "Закрыть игру?"));
    const char *lost = M("Progress since the last save will be lost.", "O progresso desde o último save será perdido.",
                         "Прогресс после последнего сохранения будет потерян.");
    ImGui::TextDisabled("%s", lost);
    ImGui::Spacing();
    // the two answers side by side, Settings under them: together as wide as the text (at least 2 x 240 px)
    float sp = ImGui::GetStyle().ItemSpacing.x, w = fmaxf(ImGui::CalcTextSize(lost).x, 480 * scale + sp), bw = (w - sp) / 2;
    static bool focus_no;
    if (!focus_no) { ImGui::SetKeyboardFocusHere(1); focus_no = true; }
    if (ImGui::Button(M("Yes", "Sim", "Да"), ImVec2(bw, 0))) {
        settings_save();
        SDL_Event q = {};
        q.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&q);
    }
    ImGui::SameLine();
    bool no = ImGui::Button(M("No", "Não", "Нет"), ImVec2(bw, 0));
    if (ImGui::Button(M("Settings (F12)", "Configurações (F12)", "Настройки (F12)"), ImVec2(w, 0))) {
        focus_no = false;
        set_cfg(true);  // (closes the question: the way in from a controller)
    } else if (no || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        set_open(false);
        focus_no = false;
    }
    ImGui::End();
}

// A button prompt as in the game's bottom strip: the button (a coloured circle with its letter, or a key's name on a
// pill) then what it does, from x on the line centred at y. Returns its width; draw = false only measures it.
static float prompt(ImDrawList *dl, float x, float y, const char *key, ImU32 col, const char *text, bool draw) {
    float h = ImGui::GetFrameHeight() * 0.78f, gap = h * 0.25f;
    ImVec2 ks = ImGui::CalcTextSize(key), ts = ImGui::CalcTextSize(text);
    float kw = strlen(key) == 1 ? h : ks.x + h * 0.7f;
    if (draw) {
        ImVec2 a(x, y - h * 0.5f), b(x + kw, y + h * 0.5f);
        dl->AddRectFilled(a, b, col, h * 0.5f);
        dl->AddRect(a, b, IM_COL32(255, 255, 255, 255), h * 0.5f, 0, h * 0.07f);
        dl->AddText(ImVec2(x + (kw - ks.x) * 0.5f, y - ks.y * 0.5f), IM_COL32(255, 255, 255, 255), key);
        dl->AddText(ImVec2(x + kw + gap, y - ts.y * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), text);
    }
    return kw + gap + ts.x;
}

// The description box: the text of the setting under the cursor (ui_tip), else the page's, on the rows' text column
// with as much room above it as at its left; at the text's size unless it is longer than the box (smaller then)
static void description(ImDrawList *dl, ImVec2 a, ImVec2 b, float pad_y, const char *text) {
    ui_info_box(dl, a, b);
    float in = ui_inset(), ww = b.x - a.x - in * 2, hh = b.y - a.y - pad_y * 2;
    ImFont *font = ImGui::GetFont();
    float size = ImGui::GetFontSize();
    for (float f = 1.0f; f >= 0.6f; f -= 0.05f) {
        size = ImGui::GetFontSize() * f;
        if (font->CalcTextSizeA(size, FLT_MAX, ww, text).y <= hh) break;
    }
    dl->AddText(font, size, ImVec2(a.x + in, a.y + pad_y), ImGui::GetColorU32(ImGuiCol_Text), text, NULL, ww);
}

// F12: the settings, applied live (runtime/ui/settings_ui.mm: the start screen's pages); saved to larecomp.ini on closing.
// B / Esc / F12 close; L / R on a controller change the tab. The look of the game's Options screen: the title and the
// tabs, the description box, the settings as pills, the button prompts on a white strip at the bottom.
static void cfg_draw(ImGuiIO &io, float scale) {
    // (small: scale is already half the window's - menu_render; the margin a fortieth of the window's height)
    float margin = roundf(io.DisplaySize.y * 0.025f);
    if (!g_cfg_small) {
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 70));
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    } else {
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - margin, io.DisplaySize.y - margin), ImGuiCond_Always, ImVec2(1, 1));
    }
    // one size for every tab (a page taller than it scrolls; pad navigation follows)
    float ww = fminf(io.DisplaySize.x * 0.92f, 1120 * scale), wh = fminf(io.DisplaySize.y * 0.92f, 900 * scale);
    if (g_cfg_small) ww = fminf(ww, io.DisplaySize.x * 0.5f - margin), wh = fminf(wh, io.DisplaySize.y * 0.5f - margin);
    ImGui::SetNextWindowSize(ImVec2(ww, wh), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, 0);
    ImGui::Begin("##cfg", NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                                    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    ui_window_backdrop();
    const ImGuiStyle &st = ImGui::GetStyle();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    float fh = ImGui::GetFrameHeight();
    bool popup = ImGui::IsPopupOpen((const char *)NULL, ImGuiPopupFlags_AnyPopupId);

    // the title, and the tabs at its right as pills between L and R (a click picks one too)
    ui_title(g_menu_font, M("Settings", "Configurações", "Настройки"));
    ImVec2 t0 = ImGui::GetItemRectMin(), t1 = ImGui::GetItemRectMax();
    if (!popup) ui_tabs_begin(&g_cfg_tab, 3);
    {
        const char *names[] = {M("Graphics", "Gráficos", "Графика"), M("Image and sound", "Imagem e som", "Изображение и звук"),
                               M("Advanced", "Avançado", "Дополнительно")};
        float pad = fh * 0.55f, gap = st.ItemSpacing.x, chip = fh * 0.95f, w[3], total = chip * 2 + gap * 4;
        for (int t = 0; t < 3; t++) total += w[t] = ImGui::CalcTextSize(names[t]).x + pad * 2;
        float x = wp.x + ws.x - st.WindowPadding.x - total, y = (t0.y + t1.y) * 0.5f;
        auto shoulder = [&](float cx, const char *k) {  // L / R: a dark rounded chip
            ImVec2 a(cx, y - fh * 0.36f), b(cx + chip, y + fh * 0.36f), ks = ImGui::CalcTextSize(k);
            dl->AddRectFilled(a, b, IM_COL32(70, 76, 66, 255), fh * 0.2f);
            dl->AddText(ImVec2(cx + (chip - ks.x) * 0.5f, y - ks.y * 0.5f), IM_COL32(255, 255, 255, 255), k);
        };
        shoulder(x, "L");
        x += chip + gap;
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        for (int t = 0; t < 3; t++) {
            ImVec2 a(x, y - fh * 0.5f), b(x + w[t], y + fh * 0.5f);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(t);
            if (ImGui::InvisibleButton("##tab", ImVec2(w[t], fh))) g_cfg_tab = t;
            ImGui::PopID();
            bool sel = g_cfg_tab == t;
            ui_pill(dl, a, b, sel);
            if (!sel && ImGui::IsItemHovered()) dl->AddRect(a, b, ImGui::GetColorU32(ImGuiCol_Border), fh * 0.5f, 0, 2.5f * scale);
            ImVec2 ts = ImGui::CalcTextSize(names[t]);
            dl->AddText(ImVec2(a.x + (w[t] - ts.x) * 0.5f, y - ts.y * 0.5f), ImGui::GetColorU32(sel ? ImGuiCol_Text : ImGuiCol_TextDisabled), names[t]);
            x += w[t] + gap;
        }
        ImGui::PopItemFlag();
        shoulder(x, "R");  // (the row ends on the box's right edge)
        ImGui::SetCursorScreenPos(ImVec2(t0.x, fmaxf(t1.y, y + fh * 0.5f) + 16 * scale));
    }

    // the description box: two lines of text
    {
        float pad_y = ui_inset() * 0.75f;
        ImVec2 a = ImGui::GetCursorScreenPos(), b(wp.x + ws.x - st.WindowPadding.x, a.y + ImGui::GetTextLineHeight() * 2 + pad_y * 2);
        const char *d = ui_tip_last();
        description(dl, a, b, pad_y, d ? d : M("Changes apply at once and are saved when this menu closes. Left / right change the highlighted setting.",
                                        "As mudanças valem na hora e são salvas ao fechar este menu. Esquerda / direita mudam a opção destacada.",
                                        "Изменения применяются сразу и сохраняются при закрытии меню. Влево / вправо — изменить выбранный параметр."));
        ImGui::Dummy(ImVec2(b.x - a.x, b.y - a.y + 16 * scale - st.ItemSpacing.y));  // (16 px to the page, as above the box)
    }

    // the page, above the strip at the bottom: as wide as the box (the cursor's arrow in the window's margin)
    float strip = fh * 1.45f, page_h = wp.y + ws.y - strip - st.ItemSpacing.y - ImGui::GetCursorScreenPos().y;
    bool known = rt_addr(0x70002f8bb0ull) != 0;
    ImGui::PushID(g_cfg_tab);  // (each page its own scroll)
    ui_page_begin("##page", ImVec2(0, page_h));
    static int shown = -1;  // (another page: the cursor on its first setting)
    if (shown != g_cfg_tab && shown >= 0 && GImGui->NavCursorVisible) ImGui::SetKeyboardFocusHere();
    shown = g_cfg_tab;
    if (g_cfg_tab == 0) ui_page_graphics(ui_graphics_x(NULL, 0), known);
    else if (g_cfg_tab == 1) ui_page_image_sound();
    else ui_page_advanced();
    ui_page_end();
    ImGui::PopID();

    // the strip: L / R change the tab, B closes (Esc / F12 on a keyboard); a click on Close closes too
    bool close = !popup && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    if (!popup && (ImGui::IsKeyPressed(ImGuiKey_LeftCtrl, false) || ImGui::IsKeyPressed(ImGuiKey_RightCtrl, false) ||
                   ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false)))
        g_cfg_small = !g_cfg_small;
    {
        ImVec2 a(wp.x, wp.y + ws.y - strip), b(wp.x + ws.x, wp.y + ws.y);
        dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 245), st.WindowRounding, ImDrawFlags_RoundCornersBottom);
        float y = (a.y + b.y) * 0.5f, x = b.x - st.WindowPadding.x, sp = fh * 0.7f;
        bool pad = g_last_pad.load();
        const char *l_close = M("Close", "Fechar", "Закрыть"), *l_tab = M("Tabs", "Abas", "Вкладки");
        char k_close[48];
        snprintf(k_close, sizeof k_close, pad ? "B" : "Esc / %s", SDL_GetScancodeName(cfg_key()));
        ImU32 orange = IM_COL32(240, 160, 36, 255), grey = IM_COL32(70, 76, 66, 255);
        float wc = prompt(dl, 0, 0, k_close, orange, l_close, false);
        x -= wc;
        prompt(dl, x, y, k_close, pad ? orange : grey, l_close, true);
        ImGui::SetCursorScreenPos(ImVec2(x, y - fh * 0.5f));
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        if (ImGui::InvisibleButton("##close", ImVec2(wc, fh))) close = true;
        ImGui::PopItemFlag();
        if (pad) {  // (L R  Tabs)
            float wl = prompt(dl, 0, 0, "L", grey, "", false), wt = wl + prompt(dl, 0, 0, "R", grey, l_tab, false);
            x -= sp + wt;
            prompt(dl, x, y, "L", grey, "", true);
            prompt(dl, x + wl, y, "R", grey, l_tab, true);
        }
    }
    ImGui::End();
    if (close) set_cfg(false);
}

static void trade_poke_title(const NetTradePokeInfo &p, char *buf, size_t cap) {
    const char *base = p.nickname[0] ? p.nickname : (p.species_name[0] ? p.species_name : "Pokemon");
    if (p.is_nicknamed && p.species_name[0] && strcmp(base, p.species_name) != 0) {
        snprintf(buf, cap, "%s (%s)", base, p.species_name);
    } else {
        snprintf(buf, cap, "%s", base);
    }
}

static float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

static ImU32 rgba_f(float r, float g, float b, float a) {
    return IM_COL32((int)(clamp01(r) * 255.0f), (int)(clamp01(g) * 255.0f),
                    (int)(clamp01(b) * 255.0f), (int)(clamp01(a) * 255.0f));
}

static void draw_star_4pt(ImDrawList *dl, ImVec2 c, float r, ImU32 col) {
    float ri = r * 0.28f;
    ImVec2 pts[8] = {
        ImVec2(c.x, c.y - r),
        ImVec2(c.x + ri, c.y - ri),
        ImVec2(c.x + r, c.y),
        ImVec2(c.x + ri, c.y + ri),
        ImVec2(c.x, c.y + r),
        ImVec2(c.x - ri, c.y + ri),
        ImVec2(c.x - r, c.y),
        ImVec2(c.x - ri, c.y - ri),
    };
    dl->AddConvexPolyFilled(pts, 8, col);
}

static void draw_pokeball(ImDrawList *dl, ImVec2 c, float r, float alpha, float glow, float white_mix) {
    if (r <= 1.0f || alpha <= 0.01f) return;
    const float kPi = 3.14159265f;

    // Soft outer energy halo
    if (glow > 0.01f) {
        dl->AddCircleFilled(c, r * (1.85f + glow * 0.35f), rgba_f(0.38f, 0.80f, 1.0f, 0.14f * glow * alpha), 40);
        dl->AddCircleFilled(c, r * (1.35f + glow * 0.15f), rgba_f(0.75f, 0.94f, 1.0f, 0.26f * glow * alpha), 40);
    }

    // Bottom pearl-white hemisphere
    dl->PathClear();
    dl->PathArcTo(c, r, 0.0f, kPi, 32);
    dl->PathFillConvex(rgba_f(0.96f + 0.04f * white_mix, 0.97f + 0.03f * white_mix, 0.99f, alpha));

    // Top crimson hemisphere (blended to bright white when absorbing energy)
    float tr = 0.91f + (1.0f - 0.91f) * white_mix;
    float tg = 0.20f + (1.0f - 0.20f) * white_mix;
    float tb = 0.22f + (1.0f - 0.22f) * white_mix;
    dl->PathClear();
    dl->PathArcTo(c, r, -kPi, 0.0f, 32);
    dl->PathFillConvex(rgba_f(tr, tg, tb, alpha));

    // Glossy specular highlight on top-left
    dl->AddCircleFilled(ImVec2(c.x - r * 0.34f, c.y - r * 0.38f), r * 0.20f, rgba_f(1.0f, 1.0f, 1.0f, 0.30f * alpha), 20);

    // Dark center band & outer rim (fade toward white during flash)
    float dr = 0.12f + 0.88f * white_mix;
    ImU32 dark_col = rgba_f(dr, dr, dr + 0.03f * (1.0f - white_mix), alpha);
    float band = r * 0.14f;
    dl->AddRectFilled(ImVec2(c.x - r * 0.98f, c.y - band * 0.5f),
                      ImVec2(c.x + r * 0.98f, c.y + band * 0.5f), dark_col);
    dl->AddCircle(c, r, dark_col, 40, r * 0.10f);

    // Center button ring + luminous core
    dl->AddCircleFilled(c, r * 0.30f, dark_col, 28);
    dl->AddCircleFilled(c, r * 0.19f, rgba_f(1.0f, 1.0f, 1.0f, alpha), 24);
    if (glow > 0.05f) {
        dl->AddCircleFilled(c, r * 0.13f, rgba_f(0.45f, 0.92f, 1.0f, clamp01(glow) * alpha), 20);
    }
}

static void draw_anim_caption(ImDrawList *dl, ImVec2 disp, float scale, float alpha,
                              const char *main_txt, const char *sub_txt) {
    if (!main_txt || !main_txt[0] || alpha <= 0.01f) return;
    ImVec2 ms = ImGui::CalcTextSize(main_txt);
    ImVec2 ss = (sub_txt && sub_txt[0]) ? ImGui::CalcTextSize(sub_txt) : ImVec2(0, 0);
    float box_w = fmaxf(fmaxf(ms.x, ss.x) + 72 * scale, 460 * scale);
    float box_h = (sub_txt && sub_txt[0]) ? (ms.y + ss.y + 38 * scale) : (ms.y + 30 * scale);
    float cx = disp.x * 0.5f;
    float by = disp.y - 46 * scale;
    ImVec2 tl(cx - box_w * 0.5f, by - box_h);
    ImVec2 br(cx + box_w * 0.5f, by);

    dl->AddRectFilled(tl, br, rgba_f(0.06f, 0.10f, 0.22f, 0.86f * alpha), 18 * scale);
    dl->AddRect(tl, br, rgba_f(0.55f, 0.82f, 1.0f, 0.65f * alpha), 18 * scale, 0, 2.2f * scale);
    dl->AddText(ImVec2(cx - ms.x * 0.5f, tl.y + 14 * scale), rgba_f(1.0f, 1.0f, 1.0f, alpha), main_txt);
    if (sub_txt && sub_txt[0]) {
        dl->AddText(ImVec2(cx - ss.x * 0.5f, tl.y + 22 * scale + ms.y), rgba_f(0.74f, 0.88f, 1.0f, 0.85f * alpha), sub_txt);
    }
}

static void draw_reveal_card(ImDrawList *dl, ImVec2 center, float scale, float alpha, float pop,
                             const char *eyebrow, const char *big_name, const char *sub1, const char *sub2,
                             bool golden, bool shiny_badge) {
    if (alpha <= 0.01f) return;
    float s = 0.82f + 0.18f * pop;
    float cw = 540 * scale * s;
    float ch = 220 * scale * s;
    ImVec2 tl(center.x - cw * 0.5f, center.y - ch * 0.5f);
    ImVec2 br(center.x + cw * 0.5f, center.y + ch * 0.5f);

    // Outer glow & glass card
    dl->AddRectFilled(ImVec2(tl.x - 10 * scale, tl.y - 10 * scale),
                      ImVec2(br.x + 10 * scale, br.y + 10 * scale),
                      golden ? rgba_f(1.0f, 0.82f, 0.22f, 0.24f * alpha)
                             : rgba_f(0.40f, 0.82f, 1.0f, 0.22f * alpha), 28 * scale);
    dl->AddRectFilled(tl, br, rgba_f(0.98f, 0.99f, 1.0f, 0.96f * alpha), 22 * scale);
    dl->AddRect(tl, br,
                golden ? rgba_f(0.95f, 0.70f, 0.10f, alpha)
                       : rgba_f(0.28f, 0.68f, 0.24f, alpha),
                22 * scale, 0, 3.5f * scale);

    float y = tl.y + 20 * scale;
    if (eyebrow && eyebrow[0]) {
        ImVec2 es = ImGui::CalcTextSize(eyebrow);
        ImU32 ecol = golden ? rgba_f(0.76f, 0.48f, 0.02f, alpha) : rgba_f(0.22f, 0.54f, 0.16f, alpha);
        dl->AddText(ImVec2(center.x - es.x * 0.5f, y), ecol, eyebrow);
        y += es.y + 8 * scale;
    }

    ImGui::PushFont(g_menu_font);
    ImVec2 ns = ImGui::CalcTextSize(big_name);
    dl->AddText(g_menu_font, g_menu_font->FontSize, ImVec2(center.x - ns.x * 0.5f, y),
                rgba_f(0.16f, 0.18f, 0.16f, alpha), big_name);
    ImGui::PopFont();
    y += ns.y + 8 * scale;

    if (sub1 && sub1[0]) {
        ImVec2 s1 = ImGui::CalcTextSize(sub1);
        dl->AddText(ImVec2(center.x - s1.x * 0.5f, y), rgba_f(0.32f, 0.36f, 0.32f, alpha), sub1);
        y += s1.y + 6 * scale;
    }

    if (shiny_badge) {
        const char *stxt = "* SHINY (VARIOCOLOR) *";
        ImVec2 ss = ImGui::CalcTextSize(stxt);
        float px = 14 * scale, py = 4 * scale;
        ImVec2 ptl(center.x - ss.x * 0.5f - px, y);
        ImVec2 pbr(center.x + ss.x * 0.5f + px, y + ss.y + py * 2);
        dl->AddRectFilled(ptl, pbr, rgba_f(0.94f, 0.68f, 0.08f, alpha), (pbr.y - ptl.y) * 0.5f);
        dl->AddText(ImVec2(ptl.x + px, ptl.y + py), rgba_f(1.0f, 1.0f, 1.0f, alpha), stxt);
        y += ss.y + py * 2 + 6 * scale;
    } else if (sub2 && sub2[0]) {
        ImVec2 s2 = ImGui::CalcTextSize(sub2);
        dl->AddText(ImVec2(center.x - s2.x * 0.5f, y), rgba_f(0.24f, 0.56f, 0.20f, alpha), sub2);
    }
}

static void trade_anim_draw(ImGuiIO &io, float scale) {
    if (!g_trade_anim_active) return;

    const NetTradeAnimInfo &info = g_trade_anim_info;
    const bool evo = (info.evolved != 0 && info.evo_name[0] != '\0');
    const float total_dur = evo ? 9.4f : 5.3f;
    const float skip_after = evo ? 7.0f : 3.7f;

    float dt = io.DeltaTime;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.05f) dt = 0.05f;
    g_trade_anim_t += dt;
    float t = g_trade_anim_t;

    // Fade in / out envelope
    float fade_in = clamp01(t / 0.25f);
    float fade_out = clamp01((total_dur - t) / 0.38f);
    float master_a = fade_in * fade_out;

    // Fullscreen transparent window to capture click/tap/confirm during animation
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##trade_anim_overlay", NULL,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    bool clicked = ImGui::InvisibleButton("##trade_anim_skip", io.DisplaySize);
    bool key_skip = ImGui::IsKeyPressed(ImGuiKey_Space, false) ||
                    ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                    ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
                    ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false);
    if ((clicked || key_skip) && t >= skip_after) {
        g_trade_anim_active = false;
        ImGui::End();
        return;
    }

    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImVec2 disp = io.DisplaySize;
    ImVec2 ctr(disp.x * 0.5f, disp.y * 0.48f);

    // Cosmic starry backdrop
    dl->AddRectFilled(ImVec2(0, 0), disp, rgba_f(0.04f, 0.07f, 0.17f, 0.92f * master_a));
    dl->AddCircleFilled(ctr, fmaxf(disp.x, disp.y) * 0.48f, rgba_f(0.10f, 0.22f, 0.46f, 0.35f * master_a), 48);

    // Deterministic twinkling stars
    for (int i = 0; i < 48; i++) {
        float sx = fmodf((float)(i * 197 + 31) * 0.6180339f, 1.0f) * disp.x;
        float sy = fmodf((float)(i * 353 + 73) * 0.3819660f, 1.0f) * disp.y;
        float tw = 0.35f + 0.65f * (0.5f + 0.5f * sinf(t * (2.2f + (i % 5) * 0.6f) + (float)i));
        float sr = (1.6f + (float)(i % 3) * 0.9f) * scale;
        dl->AddCircleFilled(ImVec2(sx, sy), sr, rgba_f(0.84f, 0.93f, 1.0f, 0.72f * tw * master_a), 10);
    }

    char cap_main[160] = "";
    char cap_sub[128] = "";

    // =========================================================================
    // PHASE 1 (0.00s .. 1.45s): Poké Ball launches upward into energy beam
    // =========================================================================
    if (t < 1.45f) {
        snprintf(cap_main, sizeof(cap_main), "\xC2\xA1""Adi\xC3\xB3s, %s!", info.sent_name);
        snprintf(cap_sub, sizeof(cap_sub), "Enviando Pok\xC3\xA9mon a tu compa\xC3\xB1""ero...");

        float p = clamp01(t / 1.45f);
        float beam_p = clamp01((t - 0.35f) / 0.35f);
        float fly_p = clamp01((t - 0.45f) / 0.95f);
        float fly_ease = fly_p * fly_p * fly_p;

        if (beam_p > 0.01f) {
            float bw = (22.0f + 56.0f * beam_p) * scale * (1.0f - 0.25f * fly_p);
            dl->AddRectFilled(ImVec2(ctr.x - bw, 0), ImVec2(ctr.x + bw, ctr.y + 40 * scale),
                              rgba_f(0.28f, 0.76f, 1.0f, 0.28f * beam_p * master_a));
            dl->AddRectFilled(ImVec2(ctr.x - bw * 0.42f, 0), ImVec2(ctr.x + bw * 0.42f, ctr.y + 30 * scale),
                              rgba_f(0.82f, 0.96f, 1.0f, 0.55f * beam_p * master_a));
        }

        // Rising light particles
        for (int i = 0; i < 20; i++) {
            float phase = fmodf(t * (1.2f + (i % 4) * 0.25f) + (float)i * 0.17f, 1.0f);
            float ox = sinf((float)i * 2.3f + t * 3.0f) * 62.0f * scale;
            float py = ctr.y + 40.0f * scale - phase * (ctr.y + 120.0f * scale);
            float pa = sinf(phase * 3.14159f) * beam_p * master_a;
            dl->AddCircleFilled(ImVec2(ctr.x + ox, py), (3.5f + (i % 3) * 1.4f) * scale,
                                rgba_f(0.65f, 0.94f, 1.0f, 0.85f * pa), 10);
        }

        // Expanding launch pulse ring
        if (t > 0.35f && t < 1.15f) {
            float rp = clamp01((t - 0.35f) / 0.80f);
            dl->AddCircle(ctr, (55.0f + rp * 220.0f) * scale,
                          rgba_f(0.55f, 0.90f, 1.0f, (1.0f - rp) * 0.85f * master_a), 48, 4.0f * scale);
        }

        float pop_in = clamp01(t / 0.28f);
        float r = 64.0f * scale * (0.75f + 0.25f * pop_in) * (1.0f - 0.30f * fly_ease);
        float by = ctr.y - fly_ease * (ctr.y + 180.0f * scale) - sinf(p * 3.14159f * 2.0f) * 8.0f * scale * (1.0f - fly_p);
        float glow = 0.25f + 0.95f * beam_p;
        float wmix = clamp01((t - 0.50f) / 0.55f);
        draw_pokeball(dl, ImVec2(ctr.x, by), r, master_a, glow, wmix);
    }
    // =========================================================================
    // PHASE 2 (1.45s .. 2.55s): Energy Link Tube / Crossing data streams
    // =========================================================================
    else if (t < 2.55f) {
        snprintf(cap_main, sizeof(cap_main), "Transfiriendo datos Pok\xC3\xA9mon...");
        snprintf(cap_sub, sizeof(cap_sub), "Conexi\xC3\xB3n directa en curso");

        float lt = t - 1.45f;
        float lp = clamp01(lt / 1.10f);
        float env = sinf(lp * 3.14159f);

        // Pulsing center energy conduit rings
        for (int k = 0; k < 4; k++) {
            float rp = fmodf(lt * 1.4f + (float)k * 0.25f, 1.0f);
            dl->AddCircle(ctr, (40.0f + rp * 260.0f) * scale,
                          rgba_f(0.42f, 0.84f, 1.0f, (1.0f - rp) * 0.45f * master_a), 48, 3.0f * scale);
        }

        // Twin sinusoidal light ribbons crossing vertically
        const int segs = 40;
        for (int s = 0; s < segs; s++) {
            float u0 = (float)s / (float)segs;
            float u1 = (float)(s + 1) / (float)segs;
            float y0 = u0 * disp.y, y1 = u1 * disp.y;
            float amp = (45.0f + 35.0f * env) * scale;
            float x0a = ctr.x + sinf(u0 * 10.0f - lt * 12.0f) * amp;
            float x1a = ctr.x + sinf(u1 * 10.0f - lt * 12.0f) * amp;
            float x0b = ctr.x - sinf(u0 * 10.0f + lt * 12.0f) * amp;
            float x1b = ctr.x - sinf(u1 * 10.0f + lt * 12.0f) * amp;
            dl->AddLine(ImVec2(x0a, y0), ImVec2(x1a, y1), rgba_f(0.35f, 0.86f, 1.0f, 0.80f * master_a), 6.0f * scale);
            dl->AddLine(ImVec2(x0b, y0), ImVec2(x1b, y1), rgba_f(1.0f, 0.80f, 0.30f, 0.80f * master_a), 6.0f * scale);
        }

        // Racing Poké Ball energy orbs (one going up, one coming down)
        float up_y = disp.y * (1.05f - lp * 1.15f);
        float dn_y = disp.y * (-0.05f + lp * 1.15f);
        dl->AddCircleFilled(ImVec2(ctr.x - 36 * scale, up_y), 26 * scale, rgba_f(0.45f, 0.90f, 1.0f, 0.45f * master_a), 24);
        dl->AddCircleFilled(ImVec2(ctr.x - 36 * scale, up_y), 13 * scale, rgba_f(1.0f, 1.0f, 1.0f, 0.95f * master_a), 20);
        dl->AddCircleFilled(ImVec2(ctr.x + 36 * scale, dn_y), 26 * scale, rgba_f(1.0f, 0.84f, 0.34f, 0.45f * master_a), 24);
        dl->AddCircleFilled(ImVec2(ctr.x + 36 * scale, dn_y), 13 * scale, rgba_f(1.0f, 1.0f, 1.0f, 0.95f * master_a), 20);
    }
    // =========================================================================
    // PHASE 3 (2.55s .. 4.65s, or until end if !evo): Arrival + Reveal (+ Shiny!)
    // =========================================================================
    else if (!evo || t < 4.65f) {
        float lt = t - 2.55f;
        bool opened = (lt >= 0.72f);

        if (!opened) {
            snprintf(cap_main, sizeof(cap_main), "\xC2\xA1""Un Pok\xC3\xA9mon est\xC3\xA1 llegando!");
            float dp = clamp01(lt / 0.72f);
            float ease = 1.0f - (1.0f - dp) * (1.0f - dp) * (1.0f - dp);

            float bw = 54.0f * scale * (1.0f - 0.35f * dp);
            dl->AddRectFilled(ImVec2(ctr.x - bw, 0), ImVec2(ctr.x + bw, ctr.y + 30 * scale),
                              rgba_f(1.0f, 0.84f, 0.36f, 0.25f * master_a));
            dl->AddRectFilled(ImVec2(ctr.x - bw * 0.40f, 0), ImVec2(ctr.x + bw * 0.40f, ctr.y + 20 * scale),
                              rgba_f(1.0f, 0.98f, 0.88f, 0.50f * master_a));

            float by = -120.0f * scale + (ctr.y + 120.0f * scale) * ease;
            draw_pokeball(dl, ImVec2(ctr.x, by), 64.0f * scale, master_a, 0.85f, 1.0f - dp * 0.8f);
        } else {
            float rt = lt - 0.72f;
            float pop = clamp01(rt / 0.32f);
            float pop_ease = 1.0f - (1.0f - pop) * (1.0f - pop);

            snprintf(cap_main, sizeof(cap_main), "\xC2\xA1""Cuida bien de %s!", info.recv_name);
            if (!evo && t >= skip_after) {
                snprintf(cap_sub, sizeof(cap_sub), "Pulsa A / Espacio / Click para continuar");
            } else {
                snprintf(cap_sub, sizeof(cap_sub), "Registrado en tu Pok\xC3\xA9""dex");
            }

            // Rotating golden sunburst for Shiny (subtle cyan glow otherwise)
            if (info.recv_shiny) {
                const int rays = 12;
                float ang0 = rt * 0.75f;
                for (int i = 0; i < rays; i++) {
                    float a1 = ang0 + (float)i * (6.283185f / (float)rays);
                    float a2 = a1 + 0.20f;
                    float rad = 380.0f * scale * pop_ease;
                    ImVec2 p1(ctr.x + cosf(a1) * rad, ctr.y + sinf(a1) * rad);
                    ImVec2 p2(ctr.x + cosf(a2) * rad, ctr.y + sinf(a2) * rad);
                    dl->AddTriangleFilled(ctr, p1, p2, rgba_f(1.0f, 0.84f, 0.22f, 0.20f * master_a));
                }
            }

            // Radial burst sparks on reveal
            for (int i = 0; i < 24; i++) {
                float sp = clamp01(rt / 1.05f);
                float ang = (float)i * (6.283185f / 24.0f) + (info.recv_shiny ? rt * 0.4f : 0.0f);
                float dist = (70.0f + sp * (210.0f + (float)(i % 4) * 35.0f)) * scale;
                ImVec2 pos(ctr.x + cosf(ang) * dist, ctr.y + sinf(ang) * dist);
                float sa = (1.0f - sp) * master_a;
                ImU32 scol = info.recv_shiny ? rgba_f(1.0f, 0.88f, 0.26f, sa)
                           : (i % 2 == 0 ? rgba_f(0.50f, 0.90f, 1.0f, sa) : rgba_f(1.0f, 0.94f, 0.60f, sa));
                draw_star_4pt(dl, pos, (10.0f + (float)(i % 3) * 4.0f) * scale, scol);
            }

            // Orbiting stars for Shiny Pokémon
            if (info.recv_shiny) {
                for (int i = 0; i < 8; i++) {
                    float ang = rt * 1.8f + (float)i * (6.283185f / 8.0f);
                    ImVec2 sp(ctr.x + cosf(ang) * 310.0f * scale, ctr.y + sinf(ang) * 145.0f * scale);
                    float tw = 0.6f + 0.4f * sinf(rt * 6.0f + (float)i);
                    draw_star_4pt(dl, sp, 14.0f * scale * tw, rgba_f(1.0f, 0.90f, 0.30f, 0.95f * master_a));
                }
            }

            char sub1[96];
            if (info.recv_form == 1) {
                snprintf(sub1, sizeof(sub1), "Nivel %u  |  Forma de Alola", (unsigned)info.recv_level);
            } else {
                snprintf(sub1, sizeof(sub1), "Nivel %u", (unsigned)info.recv_level);
            }
            draw_reveal_card(dl, ctr, scale, master_a * pop, pop_ease,
                             "\xC2\xA1""INTERCAMBIO COMPLETADO!", info.recv_name, sub1,
                             "Registrado en la Pok\xC3\xA9""dex",
                             info.recv_shiny != 0, info.recv_shiny != 0);

            // Opening bright flash ring (first 0.40s)
            if (rt < 0.40f) {
                float fp = clamp01(rt / 0.40f);
                dl->AddCircleFilled(ctr, (90.0f + fp * 260.0f) * scale,
                                    rgba_f(1.0f, 1.0f, 0.96f, (1.0f - fp) * 0.78f * master_a), 48);
            }
        }
    }
    // =========================================================================
    // PHASE 4 (4.65s .. 9.40s, ONLY if trade evolution triggered!)
    // =========================================================================
    else {
        float et = t - 4.65f;
        if (et < 1.85f) {
            // Accelerating evolution glow + converging energy motes
            snprintf(cap_main, sizeof(cap_main), "\xC2\xA1""Anda! \xC2\xA1%s est\xC3\xA1 evolucionando!", info.recv_name);
            snprintf(cap_sub, sizeof(cap_sub), "Evoluci\xC3\xB3n por intercambio");

            float ep = clamp01(et / 1.85f);
            // Frequency ramps from ~2 Hz up to ~11 Hz smoothly
            float phase = et * 10.0f + et * et * 16.0f;
            float pulse = 0.5f + 0.5f * sinf(phase);

            // Converging light motes spiraling into center
            for (int i = 0; i < 28; i++) {
                float mp = fmodf(et * 0.95f + (float)i / 28.0f, 1.0f);
                float dist = (1.0f - mp) * 340.0f * scale;
                float ang = (float)i * 2.1f + mp * 4.5f;
                ImVec2 pos(ctr.x + cosf(ang) * dist, ctr.y + sinf(ang) * dist);
                draw_star_4pt(dl, pos, (6.0f + 6.0f * mp) * scale,
                              rgba_f(0.76f, 0.94f, 1.0f, sinf(mp * 3.14159f) * 0.90f * master_a));
            }

            float orb_r = (68.0f + pulse * 42.0f + ep * 38.0f) * scale;
            dl->AddCircleFilled(ctr, orb_r * 1.9f, rgba_f(0.45f, 0.85f, 1.0f, (0.18f + 0.25f * pulse) * master_a), 48);
            dl->AddCircleFilled(ctr, orb_r * 1.3f, rgba_f(0.85f, 0.96f, 1.0f, (0.45f + 0.40f * pulse) * master_a), 48);
            dl->AddCircleFilled(ctr, orb_r * 0.85f, rgba_f(1.0f, 1.0f, 1.0f, (0.80f + 0.20f * pulse) * master_a), 48);

            // Alternating name flash inside energy orb
            const char *flash_name = (pulse > 0.5f && ep > 0.35f) ? info.evo_name : info.recv_name;
            ImGui::PushFont(g_menu_font);
            ImVec2 fns = ImGui::CalcTextSize(flash_name);
            dl->AddText(g_menu_font, g_menu_font->FontSize,
                        ImVec2(ctr.x - fns.x * 0.5f, ctr.y - fns.y * 0.5f),
                        rgba_f(0.12f, 0.24f, 0.45f, 0.85f * master_a), flash_name);
            ImGui::PopFont();
        } else {
            // Post-evolution reveal!
            float rt = et - 1.85f;
            float pop = clamp01(rt / 0.35f);
            float pop_ease = 1.0f - (1.0f - pop) * (1.0f - pop);

            snprintf(cap_main, sizeof(cap_main), "\xC2\xA1""Enhorabuena! \xC2\xA1%s evolucion\xC3\xB3 a %s!",
                     info.recv_name, info.evo_name);
            if (t >= skip_after) {
                snprintf(cap_sub, sizeof(cap_sub), "Pulsa A / Espacio / Click para continuar");
            } else {
                snprintf(cap_sub, sizeof(cap_sub), "Nueva especie registrada en tu Pok\xC3\xA9""dex");
            }

            // Rotating celebration golden rays
            const int rays = 14;
            float ang0 = rt * 0.65f;
            for (int i = 0; i < rays; i++) {
                float a1 = ang0 + (float)i * (6.283185f / (float)rays);
                float a2 = a1 + 0.18f;
                float rad = 430.0f * scale * pop_ease;
                ImVec2 p1(ctr.x + cosf(a1) * rad, ctr.y + sinf(a1) * rad);
                ImVec2 p2(ctr.x + cosf(a2) * rad, ctr.y + sinf(a2) * rad);
                dl->AddTriangleFilled(ctr, p1, p2, rgba_f(1.0f, 0.85f, 0.28f, 0.22f * master_a));
            }

            // Celebration burst stars
            for (int i = 0; i < 30; i++) {
                float sp = clamp01(rt / 1.4f);
                float ang = (float)i * (6.283185f / 30.0f);
                float dist = (80.0f + sp * (240.0f + (float)(i % 5) * 32.0f)) * scale;
                ImVec2 pos(ctr.x + cosf(ang) * dist, ctr.y + sinf(ang) * dist);
                ImU32 col = (i % 3 == 0) ? rgba_f(1.0f, 0.86f, 0.22f, (1.0f - sp) * master_a)
                          : (i % 3 == 1) ? rgba_f(0.42f, 0.90f, 1.0f, (1.0f - sp) * master_a)
                                         : rgba_f(1.0f, 0.56f, 0.78f, (1.0f - sp) * master_a);
                draw_star_4pt(dl, pos, (11.0f + (float)(i % 3) * 4.0f) * scale, col);
            }

            char sub1[112];
            snprintf(sub1, sizeof(sub1), "%s  ->  %s  (Nv. %u)", info.recv_name, info.evo_name, (unsigned)info.recv_level);
            draw_reveal_card(dl, ctr, scale, master_a * pop, pop_ease,
                             "\xC2\xA1""EVOLUCI\xC3\x93N POR INTERCAMBIO!", info.evo_name, sub1,
                             "Registrado en la Pok\xC3\xA9""dex",
                             true, info.recv_shiny != 0);

            // Dramatic white flash right at evolution climax (first 0.55s)
            if (rt < 0.55f) {
                float fa = 1.0f - clamp01(rt / 0.55f);
                dl->AddRectFilled(ImVec2(0, 0), disp, rgba_f(1.0f, 1.0f, 1.0f, fa * fa * 0.95f));
            }
        }
    }

    draw_anim_caption(dl, disp, scale, master_a, cap_main, cap_sub);
    ImGui::End();

    if (t >= total_dur) {
        g_trade_anim_active = false;
    }
}

static void trade_draw(ImGuiIO &io, float scale) {
    NetTradeUiSnapshot snap;
    net_trade_get_snapshot(&snap);

    if (snap.last_trade.seq > g_trade_anim_seen_seq) {
        g_trade_anim_seen_seq = snap.last_trade.seq;
        g_trade_anim_info = snap.last_trade;
        g_trade_anim_t = 0.0f;
        g_trade_anim_active = true;
    }

    if (g_trade_anim_active) {
        trade_anim_draw(io, scale);
        return;
    }

    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 125));

    float win_w = fminf(io.DisplaySize.x * 0.90f, 1180 * scale);
    float win_h = fminf(io.DisplaySize.y * 0.86f, 760 * scale);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, 0);
    ImGui::Begin("##trade", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    ui_window_backdrop();

    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImGuiStyle &st = ImGui::GetStyle();
    ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    float pad_x = st.WindowPadding.x;

    // Header: Title + connection badge
    ImGui::PushFont(g_menu_font);
    ImGui::TextColored(UI_HEADING, "Intercambio Pok\xC3\xA9mon Online");
    ImGui::PopFont();
    {
        const char *badge = snap.connected
            ? (snap.is_host ? "Conectado (Host)" : "Conectado (Cliente)")
            : "Desconectado";
        ImU32 badge_col = snap.connected ? IM_COL32(58, 148, 42, 255) : IM_COL32(198, 66, 54, 255);
        ImVec2 ts = ImGui::CalcTextSize(badge);
        float px = 14 * scale, py = 6 * scale;
        ImVec2 br(wp.x + ws.x - pad_x, wp.y + st.WindowPadding.y + ts.y + py * 2);
        ImVec2 tl(br.x - ts.x - px * 2, wp.y + st.WindowPadding.y);
        dl->AddRectFilled(tl, br, badge_col, (br.y - tl.y) * 0.5f);
        dl->AddText(ImVec2(tl.x + px, tl.y + py), IM_COL32(255, 255, 255, 255), badge);
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Global guard notice if not ready to trade
    const char *guard_msg = NULL;
    if (!snap.connected) {
        guard_msg = "Conecta primero el modo cooperativo (Host / Cliente en coop.ini) para intercambiar.";
    } else if (snap.in_battle) {
        guard_msg = "Est\xC3\xA1s en un combate. Termina el combate antes de intercambiar.";
    } else if (snap.peer_in_battle) {
        guard_msg = "Tu compa\xC3\xB1""ero est\xC3\xA1 en combate. Espera a que vuelva al mapa.";
    } else if (!snap.in_field) {
        guard_msg = "Vuelve al mapa (overworld) para cargar tu equipo e intercambiar.";
    }
    if (guard_msg) {
        ImVec2 a = ImGui::GetCursorScreenPos();
        float bh = ImGui::GetTextLineHeight() + 18 * scale;
        ImVec2 b(wp.x + ws.x - pad_x, a.y + bh);
        dl->AddRectFilled(a, b, IM_COL32(255, 240, 210, 255), 10 * scale);
        dl->AddRect(a, b, IM_COL32(220, 150, 40, 220), 10 * scale, 0, 2 * scale);
        dl->AddText(ImVec2(a.x + 14 * scale, a.y + 9 * scale), IM_COL32(130, 72, 10, 255), guard_msg);
        ImGui::Dummy(ImVec2(b.x - a.x, bh + 8 * scale));
    }

    // Reserve space for status banner + footer bar
    bool has_status = snap.status_msg[0] != '\0';
    float status_h = has_status ? (ImGui::GetTextLineHeight() + 26 * scale) : 0.0f;
    float footer_h = ImGui::GetFrameHeight() + 34 * scale;
    float body_h = (wp.y + ws.y - st.WindowPadding.y - footer_h - status_h) - ImGui::GetCursorScreenPos().y;
    if (body_h < 180 * scale) body_h = 180 * scale;

    bool locked = (snap.phase == NET_TRADE_PHASE_EXCHANGING);
    float col_gap = 20 * scale;
    float col_w = (ws.x - pad_x * 2.0f - col_gap) * 0.5f;
    if (col_w < 200 * scale) col_w = 200 * scale;
    float list_h = body_h - ImGui::GetTextLineHeightWithSpacing() - 10 * scale;
    if (list_h < 120 * scale) list_h = 120 * scale;

    // ---- Left column: Local party ----
    ImGui::BeginGroup();
    ImGui::TextColored(UI_HEADING, "Tu equipo (%d/6)", snap.local_count);
    ImGui::Spacing();

    ImGui::BeginChild("##trade_local_list", ImVec2(col_w, list_h), false);
    if (snap.local_count <= 0) {
        ImGui::TextColored(ImVec4(0.42f, 0.44f, 0.40f, 1), "Sin datos del equipo todav\xC3\xAD""a.");
        ImGui::Spacing();
        ImGui::TextWrapped("Aseg\xC3\xBArate de estar en el mapa (overworld) con al menos un Pok\xC3\xA9mon en tu equipo.");
    } else {
        ImDrawList *cdl = ImGui::GetWindowDrawList();
        float card_h = ImGui::GetTextLineHeight() * 2.15f + 22 * scale;
        float avail_w = ImGui::GetContentRegionAvail().x;
        if (avail_w < 120 * scale) avail_w = col_w - 20 * scale;
        int tradable_count = 0;
        for (int i = 0; i < snap.local_count && i < 6; i++) {
            const NetTradePokeInfo &p = snap.local_party[i];
            if (!p.valid || p.species == 0) continue;
            if (!p.is_starter) tradable_count++;

            bool selected = (snap.local_selected_slot == i);
            bool disabled = (p.is_starter != 0) || locked;

            ImGui::PushID(i);
            ImVec2 p0 = ImGui::GetCursorScreenPos();
            ImVec2 p1(p0.x + avail_w, p0.y + card_h);

            if (disabled) ImGui::BeginDisabled();
            bool clicked = ImGui::InvisibleButton("##slot", ImVec2(avail_w, card_h));
            bool hovered = ImGui::IsItemHovered();
            bool focused = ImGui::IsItemFocused();
            if (disabled) ImGui::EndDisabled();

            if (clicked && !disabled) {
                net_trade_select_slot(i);
            }

            ImU32 bg = p.is_starter ? IM_COL32(236, 236, 232, 235)
                     : selected     ? IM_COL32(226, 248, 212, 255)
                     : (hovered || focused) ? IM_COL32(246, 252, 240, 255)
                                            : IM_COL32(255, 255, 255, 240);
            ImU32 border = selected ? IM_COL32(76, 168, 42, 255)
                         : (hovered || focused) ? IM_COL32(138, 194, 74, 255)
                                                : IM_COL32(210, 214, 204, 255);
            cdl->AddRectFilled(p0, p1, bg, 12 * scale);
            cdl->AddRect(p0, p1, border, 12 * scale, 0, (selected ? 3.0f : 1.5f) * scale);

            char title[112];
            trade_poke_title(p, title, sizeof(title));
            float tx = p0.x + 14 * scale;
            float ty1 = p0.y + 8 * scale;
            float ty2 = ty1 + ImGui::GetTextLineHeight() + 4 * scale;

            ImU32 name_col = p.is_starter ? IM_COL32(130, 132, 126, 255) : IM_COL32(42, 46, 40, 255);
            cdl->AddText(ImVec2(tx, ty1), name_col, title);

            float tag_x = tx + ImGui::CalcTextSize(title).x + 8 * scale;
            if (p.gender == 0) {
                cdl->AddText(ImVec2(tag_x, ty1), IM_COL32(46, 124, 216, 255), "[M]");
                tag_x += ImGui::CalcTextSize("[M]").x + 6 * scale;
            } else if (p.gender == 1) {
                cdl->AddText(ImVec2(tag_x, ty1), IM_COL32(218, 72, 130, 255), "[H]");
                tag_x += ImGui::CalcTextSize("[H]").x + 6 * scale;
            }
            if (p.shiny) {
                cdl->AddText(ImVec2(tag_x, ty1), IM_COL32(204, 146, 12, 255), "*SHINY*");
                tag_x += ImGui::CalcTextSize("*SHINY*").x + 6 * scale;
            }
            if (p.form == 1 && !p.is_starter) {
                cdl->AddText(ImVec2(tag_x, ty1), IM_COL32(52, 144, 168, 255), "(Alola)");
            }

            char lv_str[24];
            snprintf(lv_str, sizeof(lv_str), "Nv. %u", (unsigned)p.level);
            ImVec2 lvs = ImGui::CalcTextSize(lv_str);
            cdl->AddText(ImVec2(p1.x - 14 * scale - lvs.x, ty1), name_col, lv_str);

            char stats_str[64];
            snprintf(stats_str, sizeof(stats_str), "PC %u   |   PS %u/%u",
                     (unsigned)p.cp, (unsigned)p.hp, (unsigned)p.max_hp);
            cdl->AddText(ImVec2(tx, ty2), IM_COL32(102, 108, 98, 255), stats_str);

            if (p.is_starter) {
                const char *st_lbl = "Compa\xC3\xB1""ero (no intercambiable)";
                ImVec2 ss = ImGui::CalcTextSize(st_lbl);
                cdl->AddText(ImVec2(p1.x - 14 * scale - ss.x, ty2), IM_COL32(186, 76, 56, 255), st_lbl);
            } else if (selected) {
                const char *sel_lbl = snap.local_ready ? "CONFIRMADO" : "Seleccionado";
                ImVec2 ss = ImGui::CalcTextSize(sel_lbl);
                cdl->AddText(ImVec2(p1.x - 14 * scale - ss.x, ty2), IM_COL32(52, 146, 36, 255), sel_lbl);
            }

            ImGui::Dummy(ImVec2(0, 6 * scale));
            ImGui::PopID();
        }
        if (tradable_count == 0) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.66f, 0.28f, 0.16f, 1),
                               "Solo tienes a tu compa\xC3\xB1""ero inicial. A\xC3\xB1""ade otro Pok\xC3\xA9mon al equipo para intercambiar.");
        }
    }
    ImGui::EndChild();
    ImGui::EndGroup();

    // ---- Right column: Peer's offer ----
    ImGui::SameLine(0, col_gap);
    ImGui::BeginGroup();
    ImGui::TextColored(UI_HEADING, "Oferta del compa\xC3\xB1""ero");
    ImGui::Spacing();

    ImGui::BeginChild("##trade_peer_panel", ImVec2(col_w, list_h), false);
    {
        ImDrawList *pdl = ImGui::GetWindowDrawList();
        ImVec2 a = ImGui::GetCursorScreenPos();
        ImVec2 sz = ImGui::GetContentRegionAvail();
        ImVec2 b(a.x + sz.x, a.y + sz.y);
        ImU32 pbg = snap.peer_ready ? IM_COL32(228, 248, 214, 245) : IM_COL32(252, 253, 250, 240);
        ImU32 pbd = snap.peer_ready ? IM_COL32(76, 168, 42, 255) : IM_COL32(206, 212, 200, 255);
        pdl->AddRectFilled(a, b, pbg, 14 * scale);
        pdl->AddRect(a, b, pbd, 14 * scale, 0, (snap.peer_ready ? 3.0f : 1.5f) * scale);

        ImGui::SetCursorScreenPos(ImVec2(a.x + 20 * scale, a.y + 18 * scale));
        ImGui::BeginGroup();
        if (!snap.connected) {
            ImGui::TextWrapped("Sin conexi\xC3\xB3n con el compa\xC3\xB1""ero.");
        } else if (!snap.peer_open) {
            ImGui::TextColored(ImVec4(0.38f, 0.40f, 0.36f, 1), "Esperando a tu compa\xC3\xB1""ero...");
            ImGui::Spacing();
            ImGui::TextWrapped("P\xC3\xAD""dele que pulse F8 para abrir el men\xC3\xBA de intercambio y elegir un Pok\xC3\xA9mon.");
        } else if (!snap.peer_has_offer) {
            ImGui::TextColored(ImVec4(0.30f, 0.48f, 0.16f, 1), "Compa\xC3\xB1""ero en el men\xC3\xBA de intercambio");
            ImGui::Spacing();
            ImGui::TextWrapped("Est\xC3\xA1 eligiendo qu\xC3\xA9 Pok\xC3\xA9mon ofrecerte...");
        } else {
            const NetTradePokeInfo &po = snap.peer_offer;
            char ptitle[112];
            trade_poke_title(po, ptitle, sizeof(ptitle));

            ImGui::PushFont(g_menu_font);
            ImGui::TextColored(UI_TEXT, "%s", ptitle);
            ImGui::PopFont();

            ImGui::Spacing();
            ImGui::TextColored(UI_TEXT, "Nivel: %u", (unsigned)po.level);
            ImGui::TextColored(UI_TEXT, "Puntos de Combate (PC): %u", (unsigned)po.cp);
            ImGui::TextColored(UI_TEXT, "PS: %u / %u", (unsigned)po.hp, (unsigned)po.max_hp);
            const char *gstr = po.gender == 0 ? "Macho" : (po.gender == 1 ? "Hembra" : "Sin g\xC3\xA9nero");
            ImGui::TextColored(UI_TEXT, "G\xC3\xA9nero: %s", gstr);
            if (po.shiny) {
                ImGui::TextColored(ImVec4(0.80f, 0.56f, 0.04f, 1), "*SHINY* (Variocolor)");
            }
            if (po.form == 1 && !po.is_starter) {
                ImGui::TextColored(ImVec4(0.18f, 0.55f, 0.68f, 1), "Forma de Alola");
            }

            ImGui::Spacing();
            ImGui::Spacing();
            const char *rtxt = snap.peer_ready ? "LISTO PARA INTERCAMBIAR" : "Eligiendo / sin confirmar";
            ImU32 rbg = snap.peer_ready ? IM_COL32(62, 158, 40, 255) : IM_COL32(224, 162, 42, 255);
            ImVec2 rpos = ImGui::GetCursorScreenPos();
            ImVec2 rsz = ImGui::CalcTextSize(rtxt);
            float rpx = 14 * scale, rpy = 7 * scale;
            ImVec2 rbr(rpos.x + rsz.x + rpx * 2, rpos.y + rsz.y + rpy * 2);
            pdl->AddRectFilled(rpos, rbr, rbg, (rbr.y - rpos.y) * 0.5f);
            pdl->AddText(ImVec2(rpos.x + rpx, rpos.y + rpy), IM_COL32(255, 255, 255, 255), rtxt);
            ImGui::Dummy(ImVec2(rbr.x - rpos.x, rbr.y - rpos.y));
        }
        ImGui::EndGroup();
    }
    ImGui::EndChild();
    ImGui::EndGroup();

    // Status message banner (success / error / in progress)
    if (has_status) {
        ImVec2 a = ImGui::GetCursorScreenPos();
        float sh = ImGui::GetTextLineHeight() + 18 * scale;
        ImVec2 b(wp.x + ws.x - pad_x, a.y + sh);
        ImU32 bg = snap.status_is_success ? IM_COL32(220, 248, 212, 255)
                 : snap.status_is_error   ? IM_COL32(254, 224, 220, 255)
                                          : IM_COL32(224, 238, 252, 255);
        ImU32 fg = snap.status_is_success ? IM_COL32(34, 118, 26, 255)
                 : snap.status_is_error   ? IM_COL32(168, 36, 30, 255)
                                          : IM_COL32(34, 86, 146, 255);
        dl->AddRectFilled(a, b, bg, 10 * scale);
        dl->AddText(ImVec2(a.x + 14 * scale, a.y + 9 * scale), fg, snap.status_msg);
        ImGui::Dummy(ImVec2(b.x - a.x, sh + 6 * scale));
    }

    // Footer bar: Trade evolution toggle + Confirm + Close
    ImGui::Separator();
    ImGui::Spacing();

    bool allow_evo = snap.local_allow_evo;
    if (locked) ImGui::BeginDisabled();
    if (ImGui::Checkbox("Permitir evoluci\xC3\xB3n por intercambio", &allow_evo)) {
        net_trade_set_allow_evo(allow_evo);
    }
    if (locked) ImGui::EndDisabled();

    bool can_confirm = snap.connected && snap.in_field && !snap.in_battle && !snap.peer_in_battle &&
                       snap.local_selected_slot >= 0 && snap.peer_open && snap.peer_has_offer && !locked;

    const char *btn_close = "Cerrar (F8)";
    const char *btn_act = locked ? "Intercambiando..."
                        : snap.local_ready ? "Cancelar confirmaci\xC3\xB3n"
                                           : "Confirmar intercambio";
    float w_close = ImGui::CalcTextSize(btn_close).x + 30 * scale;
    float w_act = ImGui::CalcTextSize(btn_act).x + 36 * scale;
    float btn_h = ImGui::GetFrameHeight() + 6 * scale;

    ImGui::SameLine();
    float right_x = ws.x - pad_x - w_close - w_act - 12 * scale;
    if (right_x > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(right_x);

    bool disable_act = locked || (!snap.local_ready && !can_confirm);
    if (disable_act) ImGui::BeginDisabled();
    ImVec4 act_col = snap.local_ready ? ImVec4(0.86f, 0.56f, 0.14f, 1.0f) : ImVec4(0.28f, 0.66f, 0.20f, 1.0f);
    ImVec4 act_hov = snap.local_ready ? ImVec4(0.92f, 0.64f, 0.20f, 1.0f) : ImVec4(0.34f, 0.74f, 0.25f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, act_col);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, act_hov);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    if (ImGui::Button(btn_act, ImVec2(w_act, btn_h))) {
        net_trade_set_ready(!snap.local_ready);
    }
    ImGui::PopStyleColor(3);
    if (disable_act) ImGui::EndDisabled();

    ImGui::SameLine(0, 12 * scale);
    bool close = false;
    if (ImGui::Button(btn_close, ImVec2(w_close, btn_h))) close = true;
    if (!locked && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) close = true;

    ImGui::End();
    if (close) set_trade(false);
}

static void pvp_draw(ImGuiIO &io, float scale) {
    NetPvpUiSnapshot snap;
    net_pvp_get_snapshot(&snap);

    // Auto-close modal as soon as the duel starts (so battle receives 100% of player input)
    if (snap.pvp_active || !snap.local_open) {
        set_pvp(false);
        return;
    }

    ImDrawList *bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 128));

    float win_w = fminf(920 * scale, io.DisplaySize.x * 0.92f);
    float win_h = fminf(680 * scale, io.DisplaySize.y * 0.90f);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), 0, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);
    ImGui::Begin("##pvp_duel", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);

    // Header
    ImGui::TextColored(ImVec4(0.72f, 0.16f, 0.12f, 1.0f), "Duelo PvP Online");
    ImGui::SameLine();
    if (!snap.connected) {
        ImGui::TextColored(ImVec4(0.75f, 0.18f, 0.15f, 1.0f), "  [Desconectado]");
    } else {
        ImGui::TextColored(ImVec4(0.16f, 0.55f, 0.22f, 1.0f), "  [Conectado - %s]",
                           snap.is_host ? "Host" : "Cliente");
    }
    ImGui::TextColored(ImVec4(0.32f, 0.34f, 0.40f, 1.0f),
        "Sin Centro Pok\xC3\xA9mon al perder  \xC2\xB7  Te quedas en el mismo lugar con tus Pok\xC3\xA9mon curados (HP y PP al 100%%)");
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 4 * scale));

    bool can_edit = snap.connected && snap.in_field && !snap.in_battle && !snap.peer_in_battle;
    float inner_w = ImGui::GetContentRegionAvail().x;
    float gap = 14 * scale;
    float col_w = (inner_w - gap) * 0.5f;
    float body_h = ImGui::GetContentRegionAvail().y - 102 * scale;
    if (body_h < 220 * scale) body_h = 220 * scale;

    // Left column: Local team
    ImGui::BeginChild("##pvp_left", ImVec2(col_w, body_h), true);
    ImGui::TextColored(ImVec4(0.15f, 0.18f, 0.28f, 1.0f), "Tu Equipo (%s)",
                       snap.local_name[0] ? snap.local_name : (snap.is_host ? "Host" : "Cliente"));
    ImGui::Separator();
    if (!snap.in_field && !snap.in_battle) {
        ImGui::TextWrapped("Entra en el mapa del juego (fuera de men\xC3\xBAs o combates) para leer tu equipo.");
    } else if (snap.local_count == 0) {
        ImGui::TextWrapped("No se encontraron Pok\xC3\xA9mon en tu equipo.");
    } else {
        for (int i = 0; i < snap.local_count; i++) {
            const NetPvpPokeSummary &p = snap.local_party[i];
            if (!p.valid) continue;
            char line[160];
            if (snap.level_50) {
                snprintf(line, sizeof(line), "%d. %s%s   Nv.%u -> 50   (Curado al 100%%)",
                         i + 1, p.name, p.shiny ? " \xE2\x98\x85" : "", (unsigned)p.level);
            } else {
                snprintf(line, sizeof(line), "%d. %s%s   Nv.%u   (HP %u/%u -> 100%%)",
                         i + 1, p.name, p.shiny ? " \xE2\x98\x85" : "", (unsigned)p.level,
                         (unsigned)p.hp, (unsigned)p.max_hp);
            }
            ImGui::BulletText("%s", line);
        }
    }
    ImGui::Dummy(ImVec2(0, 10 * scale));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 4 * scale));
    ImGui::TextColored(ImVec4(0.20f, 0.42f, 0.24f, 1.0f), "Reglas autom\xC3\xA1ticas del duelo:");
    ImGui::BulletText("Ambos equipos empiezan con HP y PP al 100%%.");
    ImGui::BulletText("Sin objetos de Bolsa, sin p\xC3\xA9rdida de dinero ni EXP.");
    ImGui::BulletText("Al acabar (ganes o pierdas), sigues en el mismo sitio y curado.");
    ImGui::EndChild();

    ImGui::SameLine(0, gap);

    // Right column: Rules + Opponent status
    ImGui::BeginChild("##pvp_right", ImVec2(col_w, body_h), true);
    ImGui::TextColored(ImVec4(0.15f, 0.18f, 0.28f, 1.0f), "Configuraci\xC3\xB3n y Rival");
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 4 * scale));

    ImGui::Text("Formato de combate:");
    float opt_w = (ImGui::GetContentRegionAvail().x - 10 * scale) * 0.5f;
    float opt_h = 38 * scale;
    if (!can_edit) ImGui::BeginDisabled();
    {
        bool is_1v1 = (snap.rule == 0);
        if (is_1v1) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.20f, 0.16f, 1.0f));
        if (ImGui::Button("Individual (1v1)", ImVec2(opt_w, opt_h))) net_pvp_set_rule(0);
        if (is_1v1) ImGui::PopStyleColor();
        ImGui::SameLine(0, 10 * scale);
        bool is_2v2 = (snap.rule == 1);
        if (is_2v2) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.20f, 0.16f, 1.0f));
        if (ImGui::Button("Doble (2v2)", ImVec2(opt_w, opt_h))) net_pvp_set_rule(1);
        if (is_2v2) ImGui::PopStyleColor();
    }

    ImGui::Dummy(ImVec2(0, 8 * scale));
    ImGui::Text("Nivel de los Pok\xC3\xA9mon:");
    {
        bool is_real = !snap.level_50;
        if (is_real) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.48f, 0.78f, 1.0f));
        if (ImGui::Button("Nivel Real", ImVec2(opt_w, opt_h))) net_pvp_set_level_50(false);
        if (is_real) ImGui::PopStyleColor();
        ImGui::SameLine(0, 10 * scale);
        bool is_50 = snap.level_50;
        if (is_50) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.48f, 0.78f, 1.0f));
        if (ImGui::Button("Nivel 50 (Igualado)", ImVec2(opt_w, opt_h))) net_pvp_set_level_50(true);
        if (is_50) ImGui::PopStyleColor();
    }
    if (!can_edit) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, 12 * scale));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 6 * scale));

    const char *peer_label = snap.peer_name[0] ? snap.peer_name : (snap.is_host ? "Cliente" : "Host");
    ImGui::Text("Rival: %s", peer_label);
    if (!snap.connected) {
        ImGui::TextColored(ImVec4(0.75f, 0.18f, 0.15f, 1.0f), "No hay conexi\xC3\xB3n activa con el otro jugador.");
    } else if (snap.peer_in_battle) {
        ImGui::TextColored(ImVec4(0.80f, 0.45f, 0.10f, 1.0f), "Tu rival est\xC3\xA1 en medio de otro combate...");
    } else if (!snap.peer_open) {
        ImGui::TextWrapped("Esperando a que %s pulse F9 para aceptar el reto...", peer_label);
    } else {
        ImGui::Text("Equipo rival: %d Pok\xC3\xA9mon", snap.peer_count);
        if (snap.peer_ready) {
            ImGui::TextColored(ImVec4(0.12f, 0.56f, 0.20f, 1.0f), "\xE2\x9C\x93 %s est\xC3\xA1 LISTO para el duelo!", peer_label);
        } else {
            ImGui::TextColored(ImVec4(0.45f, 0.45f, 0.50f, 1.0f), "%s est\xC3\xA1 en el men\xC3\xBA de duelo (a\xC3\xBAn no confirm\xC3\xB3).", peer_label);
        }
    }

    ImGui::Dummy(ImVec2(0, 8 * scale));
    if (snap.local_ready && snap.peer_ready) {
        ImGui::TextColored(ImVec4(0.12f, 0.56f, 0.20f, 1.0f), "Iniciando Duelo PvP...");
    } else if (snap.local_ready) {
        ImGui::TextColored(ImVec4(0.16f, 0.46f, 0.78f, 1.0f), "Has confirmado. Esperando confirmaci\xC3\xB3n de %s...", peer_label);
    }
    ImGui::EndChild();

    // Status banner
    ImGui::Dummy(ImVec2(0, 6 * scale));
    if (snap.status_msg[0]) {
        ImVec4 col = snap.status_is_error ? ImVec4(0.78f, 0.15f, 0.15f, 1.0f)
                   : snap.status_is_success ? ImVec4(0.12f, 0.56f, 0.20f, 1.0f)
                   : ImVec4(0.24f, 0.28f, 0.36f, 1.0f);
        ImGui::TextColored(col, "%s", snap.status_msg);
    } else {
        ImGui::Dummy(ImVec2(0, ImGui::GetTextLineHeight()));
    }

    // Bottom buttons
    ImGui::Dummy(ImVec2(0, 6 * scale));
    float btn_h = 44 * scale;
    const char *btn_act = snap.local_ready ? "Cancelar listo" : "\xC2\xA1Listo para el Duelo!";
    const char *btn_close = "Cerrar (F9)";
    int min_cnt = (snap.rule == 1) ? 2 : 1;
    bool disable_act = !can_edit || (!snap.local_ready && snap.local_count < min_cnt);

    float w_act = 250 * scale;
    float w_close = 160 * scale;
    float total_w = w_act + 14 * scale + w_close;
    ImGui::SetCursorPosX((ImGui::GetWindowWidth() - total_w) * 0.5f);

    if (disable_act) ImGui::BeginDisabled();
    if (snap.local_ready) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.78f, 0.46f, 0.14f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.86f, 0.54f, 0.20f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.68f, 0.38f, 0.10f, 1.0f));
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.78f, 0.18f, 0.14f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.88f, 0.24f, 0.18f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.65f, 0.13f, 0.10f, 1.0f));
    }
    if (ImGui::Button(btn_act, ImVec2(w_act, btn_h))) {
        net_pvp_set_ready(!snap.local_ready);
    }
    ImGui::PopStyleColor(3);
    if (disable_act) ImGui::EndDisabled();

    ImGui::SameLine(0, 14 * scale);
    bool close = false;
    if (ImGui::Button(btn_close, ImVec2(w_close, btn_h))) close = true;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) close = true;

    ImGui::End();
    if (close) set_pvp(false);
}

void menu_render(void *cmd, uint32_t target_w, uint32_t target_h) {
    if (g_pvp.load() && (net_pvp_is_active() || !net_pvp_is_open())) {
        set_pvp(false);
    }
    bool open = g_open.load(), cfg = g_cfg.load(), trade = g_trade.load(), pvp = g_pvp.load(), kbd = g_kbd.load() == 1;
    bool trade_invite = !open && !cfg && !trade && !pvp && !kbd && net_trade_has_peer_invite();
    bool pvp_invite = !open && !cfg && !trade && !pvp && !kbd && net_pvp_has_peer_invite();
    char seed_local[48] = {0}, seed_remote[48] = {0};
    bool seed_warn = !open && !cfg && !trade && !pvp && !kbd && net_get_seed_mismatch(seed_local, sizeof(seed_local), seed_remote, sizeof(seed_remote));
    float fx, fy;
    bool fdown, finger = !open && !cfg && !trade && !pvp && input_finger_cursor(&fx, &fy, &fdown);
    float dox = 0, doy = 0, dcx = 0, dcy = 0;
    bool dragging = !open && !cfg && !trade && !pvp && !kbd && !input_is_gyro_aiming() && input_get_drag_stick(&dox, &doy, &dcx, &dcy);
    // At the first frame, not when the name entry first opens: by then the game has taken its memory, and on the small
    // integrated GPU of issue #53 the fonts' texture crashed the driver there, in vkBindImageMemory.
    if (!g_inited) {
        init();
        ImGui_ImplVulkan_CreateFontsTexture();
    }
    if (!open && !cfg && !trade && !pvp && !kbd && !g_settings.show_fps && !finger && !dragging && !trade_invite && !pvp_invite && !seed_warn) {
        if (g_inited) { pthread_mutex_lock(&q_lock); q_events.clear(); pthread_mutex_unlock(&q_lock); }
        return;
    }
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)target_w, (float)target_h);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    static double last;
    double now = SDL_GetTicks() / 1000.0;
    io.DeltaTime = last > 0 && now > last ? (float)(now - last) : 1.0f / 60;
    last = now;
    drain_events(io);
    // fonts are built for a ~1080 px tall output; scale to the window (spacing / rounding too)
    static UiScaler scaler;
    float scale = ui_scale(scaler, (float)target_h * (cfg && !open && g_cfg_small ? 0.5f : 1.0f));
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();

    if (g_settings.show_fps) {
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 16 * scale, 16 * scale), 0, ImVec2(1, 0));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0.5f));  // (dark: over the game, not the menus' look)
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10 * scale);
        ImGui::Begin("##fps", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::Text("%.0f fps", io.Framerate);
        ImGui::End();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
    }
    if (dragging) {
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        float max_r = 58 * scale;
        float dx = dcx - dox, dy = dcy - doy;
        float dist = hypotf(dx, dy);
        float kx = dox, ky = doy;
        if (dist > 0.001f) {
            float cl = dist > max_r ? max_r : dist;
            kx = dox + dx / dist * cl;
            ky = doy + dy / dist * cl;
        }
        dl->AddCircleFilled(ImVec2(dox, doy), max_r, IM_COL32(255, 255, 255, 24), 32);
        dl->AddCircle(ImVec2(dox, doy), max_r, IM_COL32(255, 255, 255, 110), 32, 2.5f * scale);
        dl->AddCircleFilled(ImVec2(kx, ky), 22 * scale, IM_COL32(255, 255, 255, 115), 24);
        dl->AddCircle(ImVec2(kx, ky), 22 * scale, IM_COL32(255, 255, 255, 195), 24, 2.0f * scale);
    }
    if (finger) {  // the controller's finger on the touch screen (right stick moves it, ZR touches)
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        float r = 26 * scale;
        dl->AddCircleFilled(ImVec2(fx, fy), r, fdown ? IM_COL32(255, 255, 255, 170) : IM_COL32(255, 255, 255, 60));
        dl->AddCircle(ImVec2(fx, fy), r, IM_COL32(255, 255, 255, 235), 0, 4 * scale);
    }
    if (trade_invite) {
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        const char *msg = "Tu compa\xC3\xB1""ero quiere intercambiar - Pulsa F8";
        ImVec2 ts = ImGui::CalcTextSize(msg);
        float px = 22 * scale, py = 10 * scale;
        float w = ts.x + px * 2.0f;
        float h = ts.y + py * 2.0f;
        ImVec2 tl((io.DisplaySize.x - w) * 0.5f, 18 * scale);
        ImVec2 br(tl.x + w, tl.y + h);
        float rad = h * 0.5f;
        dl->AddRectFilled(ImVec2(tl.x, tl.y + 3 * scale), ImVec2(br.x, br.y + 3 * scale), IM_COL32(0, 0, 0, 80), rad);
        dl->AddRectFilled(tl, br, IM_COL32(36, 118, 36, 235), rad);
        dl->AddRect(tl, br, IM_COL32(190, 245, 170, 220), rad, 0, 2.0f * scale);
        dl->AddText(ImVec2(tl.x + px, tl.y + py), IM_COL32(255, 255, 255, 255), msg);
    }
    if (seed_warn) {
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        char msg[192];
        snprintf(msg, sizeof(msg),
                 "AVISO CO-OP: Semilla Randomizer distinta (T\xC3\xBA: %s | Compa\xC3\xB1""ero: %s)",
                 seed_local, seed_remote);
        ImVec2 ts = ImGui::CalcTextSize(msg);
        float px = 22 * scale, py = 10 * scale;
        float w = ts.x + px * 2.0f;
        float h = ts.y + py * 2.0f;
        int offset_rows = (trade_invite ? 1 : 0) + (pvp_invite ? 1 : 0);
        float top_y = 18 * scale + offset_rows * (h + 10 * scale);
        ImVec2 tl((io.DisplaySize.x - w) * 0.5f, top_y);
        ImVec2 br(tl.x + w, tl.y + h);
        float rad = h * 0.5f;
        dl->AddRectFilled(ImVec2(tl.x, tl.y + 3 * scale), ImVec2(br.x, br.y + 3 * scale), IM_COL32(0, 0, 0, 90), rad);
        dl->AddRectFilled(tl, br, IM_COL32(186, 112, 18, 240), rad);
        dl->AddRect(tl, br, IM_COL32(255, 232, 145, 230), rad, 0, 2.0f * scale);
        dl->AddText(ImVec2(tl.x + px, tl.y + py), IM_COL32(255, 255, 255, 255), msg);
    }
    if (pvp_invite) {
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        const char *msg = "Tu compa\xC3\xB1""ero te reta a un Duelo PvP - Pulsa F9";
        ImVec2 ts = ImGui::CalcTextSize(msg);
        float px = 22 * scale, py = 10 * scale;
        float w = ts.x + px * 2.0f;
        float h = ts.y + py * 2.0f;
        float top_y = trade_invite ? (18 * scale + h + 10 * scale) : (18 * scale);
        ImVec2 tl((io.DisplaySize.x - w) * 0.5f, top_y);
        ImVec2 br(tl.x + w, tl.y + h);
        float rad = h * 0.5f;
        dl->AddRectFilled(ImVec2(tl.x, tl.y + 3 * scale), ImVec2(br.x, br.y + 3 * scale), IM_COL32(0, 0, 0, 80), rad);
        dl->AddRectFilled(tl, br, IM_COL32(178, 36, 32, 238), rad);
        dl->AddRect(tl, br, IM_COL32(255, 205, 150, 225), rad, 0, 2.0f * scale);
        dl->AddText(ImVec2(tl.x + px, tl.y + py), IM_COL32(255, 255, 255, 255), msg);
    }
    if (seed_warn) {
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        char msg[192];
        snprintf(msg, sizeof(msg),
                 "AVISO CO-OP: Semilla Randomizer distinta (T\xC3\xBA: %s | Compa\xC3\xB1""ero: %s)",
                 seed_local, seed_remote);
        ImVec2 ts = ImGui::CalcTextSize(msg);
        float px = 22 * scale, py = 10 * scale;
        float w = ts.x + px * 2.0f;
        float h = ts.y + py * 2.0f;
        int offset_rows = (trade_invite ? 1 : 0) + (pvp_invite ? 1 : 0);
        float top_y = 18 * scale + offset_rows * (h + 10 * scale);
        ImVec2 tl((io.DisplaySize.x - w) * 0.5f, top_y);
        ImVec2 br(tl.x + w, tl.y + h);
        float rad = h * 0.5f;
        dl->AddRectFilled(ImVec2(tl.x, tl.y + 3 * scale), ImVec2(br.x, br.y + 3 * scale), IM_COL32(0, 0, 0, 90), rad);
        dl->AddRectFilled(tl, br, IM_COL32(186, 112, 18, 240), rad);
        dl->AddRect(tl, br, IM_COL32(255, 232, 145, 230), rad, 0, 2.0f * scale);
        dl->AddText(ImVec2(tl.x + px, tl.y + py), IM_COL32(255, 255, 255, 255), msg);
    }
    if (open) quit_draw(io, scale);
    else if (cfg && !kbd) cfg_draw(io, scale);
    else if (trade && !kbd) trade_draw(io, scale);
    else if (pvp && !kbd) pvp_draw(io, scale);
    if (kbd) keyboard_draw(io, scale);
    ui_frame_end();
    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)cmd);  // inside the window image's rendering
}
