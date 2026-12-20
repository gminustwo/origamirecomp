// In-game overlay menu built with Dear ImGui (drawn by the Vulkan renderer; input fed from SDL events).
//
// Threads: SDL events arrive on the main thread and are queued; the menu is laid out and drawn on the
// render thread inside backend_present, after the game image, into the same drawable.
#include <SDL3/SDL.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <atomic>
#include <string>
#include <vector>

#include "imgui.h"
#include "option_rows.h"
#include "theme.h"
#include "imgui_internal.h"  // (NavCursorVisible)
#include "osk.h"
#include "imgui_impl_vulkan.h"
extern "C" bool vk_imgui_backend_init(void);  // runtime/nvn/vulkan/imgui_glue.cpp

extern "C" {
#include "../hle.h"
#include "../settings.h"
#include "../nvn/dlss.h"
#include "../nvn/fsr.h"
#include "../hle/wiimote.h"
#include "menu.h"
void input_reset(void);
void controls_bindings_draw(float scale);  // controls_ui.mm
#include "../input_bind.h"
#include "../paths.h"
#include "../mods.h"
#include "../hle/atmocheats.h"
#include "../discord.h"
#include "../report.h"
#include "../save_sync.h"

}
// (runtime/ui/achievements_ui.mm)
void achievements_tab(float scale);
void completion_tab(float scale);
bool achievements_popup_active(bool shown);
void achievements_popup_draw(ImVec2 disp, ImFont *font, ImFont *big, float scale);

// ------------------------------------------------------------------ state shared with the main thread
static std::atomic<bool> g_open{false};
static std::atomic<bool> g_text_busy{false};  // a text field / the on-screen keyboard has the keys (render thread: ui_text_busy)
static std::atomic<bool> g_text_field{false};  // a text field is being typed into (not our on-screen keyboard): SDL text input
static std::atomic<bool> g_want_fullscreen_apply{false};
static std::atomic<int> g_session_fullscreen{-1};
static bool window_fullscreen(void) {
    int fs = g_session_fullscreen.load();
    return fs < 0 ? g_settings.fullscreen : fs != 0;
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

static void set_open(bool open);
extern "C" void menu_test_open(void) {
    set_open(true);
    if (getenv("LARECOMP_MENU_TAB")) { extern int g_tab_request_ext; g_tab_request_ext = atoi(getenv("LARECOMP_MENU_TAB")); }
}

void menu_tabs_focus(bool first_tab);
static void set_open(bool open) {
    if (open == g_open.load()) return;
    g_open.store(open);
    input_reset();  // nothing held while the menu had focus leaks into the game
    bind_capture_cancel();
    if (open) {
        static bool opened;  // the controller's cursor: the first tab (Gameplay) the first time this session, later the
        menu_tabs_focus(!opened);  // selected one
        opened = true;
    }
    else { settings_save(); osk_cancel(); g_text_busy = false; }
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
    case SDL_SCANCODE_PAGEUP: return ImGuiKey_PageUp;
    case SDL_SCANCODE_PAGEDOWN: return ImGuiKey_PageDown;
    case SDL_SCANCODE_LSHIFT: return ImGuiKey_LeftShift;
    case SDL_SCANCODE_RSHIFT: return ImGuiKey_RightShift;
    case SDL_SCANCODE_LCTRL: return ImGuiKey_LeftCtrl;
    case SDL_SCANCODE_RCTRL: return ImGuiKey_RightCtrl;
    case SDL_SCANCODE_LGUI: return ImGuiKey_LeftSuper;
    case SDL_SCANCODE_RGUI: return ImGuiKey_RightSuper;
    case SDL_SCANCODE_A: return ImGuiKey_A;
    case SDL_SCANCODE_C: return ImGuiKey_C;
    case SDL_SCANCODE_V: return ImGuiKey_V;
    case SDL_SCANCODE_X: return ImGuiKey_X;
    case SDL_SCANCODE_Z: return ImGuiKey_Z;
    case SDL_SCANCODE_Q: return ImGuiKey_Q;  // previous tab
    case SDL_SCANCODE_E: return ImGuiKey_E;  // next tab
    default: return ImGuiKey_None;
    }
}

// A confirms, B goes back: the face buttons as the Face buttons setting has them (bind_face_label; by default the
// controller's own labels - bottom / right on an Xbox or PlayStation controller, right / bottom on a Switch one).
// Y isn't ImGui's GamepadFaceLeft: that's ImGui's window-switching key (NavGamepadMenu), which it reads whoever owns
// it - a press armed its menu-layer toggle, and the next keyboard key then failed an assert in NavUpdateWindowing
// (IsKeyDown(ImGuiKey_None)): Y in the menu and then a key on the keyboard ended the game. R3, which ImGui's navigation
// doesn't use, stands for it (the Mods tab reads it).
static ImGuiKey key_from_pad(SDL_JoystickID which, Uint8 b) {
    switch (bind_face_label(which, b)) {
    case BIND_A: return ImGuiKey_GamepadFaceDown;   // activate
    case BIND_B: return ImGuiKey_GamepadFaceRight;  // cancel / back
    case BIND_X: return ImGuiKey_GamepadFaceUp;
    case BIND_Y: return ImGuiKey_GamepadR3;
    default: break;
    }
    switch (b) {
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

// ---- software keyboard (runtime/hle/swkbd.c: the game's name entry etc.) --------------------------------------
// The game thread waits in menu_keyboard_run (re-presenting the last frame); this dialog takes the text: typed
// directly when the player last used a keyboard, an on-screen keyboard (d-pad + A, B deletes, Start / + OK) when
// they last used a controller.
static std::atomic<int> g_kbd{0};  // 1 open, 2 confirmed, 3 cancelled
static std::atomic<bool> g_last_pad{false};
static char g_kbd_text[96];
static int g_kbd_max = 8;
static bool capturing() { return g_open.load() || g_kbd.load() == 1; }
// The game gets no input while this is true (runtime/hle/input.c): menu or name entry up.
extern "C" bool menu_input_captured(void) { return capturing(); }

// The keyboard's menu keys (Controls: Menus: accept / back - Space and Left Alt by default) in ImGui's terms, here and
// on the start screen (launcher.mm): accept as Space (activates), back as Escape. A modifier as back (Left Alt) acts as
// it's let go by itself, so Alt+Tab / Alt+Enter aren't also back (and ImGui never sees it: Alt alone would move its
// cursor to a window's menu layer). True: the event is taken - emit got what it means.
bool menu_key_event(const SDL_Event *e, void (*emit)(ImGuiKey key, bool down, void *ctx), void *ctx) {
    static bool back_pending;
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) back_pending = false;
    if (e->type != SDL_EVENT_KEY_DOWN && e->type != SDL_EVENT_KEY_UP) return false;
    int sc = e->key.scancode, acc = g_bind_key[BIND_MENU_ACCEPT], back = g_bind_key[BIND_MENU_BACK];
    bool down = e->type == SDL_EVENT_KEY_DOWN;
    if (down && !e->key.repeat && sc != back) back_pending = false;
    if (back > 0 && sc == back) {
        if (sc >= SDL_SCANCODE_LCTRL && sc <= SDL_SCANCODE_RGUI) {
            if (down && !e->key.repeat) back_pending = true;
            else if (!down && back_pending) back_pending = false, emit(ImGuiKey_Escape, true, ctx), emit(ImGuiKey_Escape, false, ctx);
            return true;
        }
        if (sc == SDL_SCANCODE_ESCAPE) return false;  // (Escape itself: as it is)
        emit(ImGuiKey_Escape, down, ctx);
        return true;
    }
    if (acc > 0 && sc == acc && sc != SDL_SCANCODE_SPACE) {
        emit(ImGuiKey_Space, down, ctx);
        return true;
    }
    return false;
}
static void overlay_key(ImGuiKey k, bool down, void *) {
    QEvent q = {};
    q.kind = QEvent::KEY, q.key = k, q.down = down;
    push(q);
}

bool menu_handle_event(const SDL_Event *e) {
    static bool back_down, start_down, ls_down, rs_down, z_down;
    if (g_open.load() && bind_capture_event(e)) return true;  // Controls tab waiting for a new binding: it takes the press
    if (e->type == SDL_EVENT_KEY_DOWN) g_last_pad = false;
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) g_last_pad = true;
    if (g_kbd.load() == 1 && e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {  // Enter confirms, Esc cancels
        if (e->key.scancode == SDL_SCANCODE_RETURN || e->key.scancode == SDL_SCANCODE_KP_ENTER) { g_kbd = 2; return true; }
        if (e->key.scancode == SDL_SCANCODE_ESCAPE) { g_kbd = 3; return true; }
    }
    if (g_kbd.load() == 1 && e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e->gbutton.button == SDL_GAMEPAD_BUTTON_START) {
        g_kbd = 2;
        return true;
    }
    // typing (a text field, the on-screen keyboard, the name entry): keys are text, not menu shortcuts
    bool typing = g_kbd.load() == 1 || (g_open.load() && g_text_busy.load());
    if (g_open.load() && !typing && menu_key_event(e, overlay_key, NULL)) return true;  // (the menu keys as bound)
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        // F1 only: Esc is the game's pause menu, as in a PC shooter (runtime/hle/bindings.c; it also closes this menu,
        // below)
        if (!e->key.repeat && e->key.scancode == SDL_SCANCODE_F1) {
            if (!typing) {
                LOG("[menu] %s by key %s\n", g_open.load() ? "closed" : "opened", SDL_GetScancodeName(e->key.scancode));
                set_open(!g_open.load());  // (Esc with the menu open goes to ImGui below: it cancels a field)
            }
            return true;
        }
        if (!e->key.repeat && (e->key.scancode == SDL_SCANCODE_F11 ||
                               (e->key.scancode == SDL_SCANCODE_RETURN && (e->key.mod & (SDL_KMOD_ALT | SDL_KMOD_GUI))) ||
                               (e->key.scancode == SDL_SCANCODE_F && (e->key.mod & SDL_KMOD_GUI) && (e->key.mod & SDL_KMOD_CTRL)))) {
            g_settings.fullscreen = !window_fullscreen();
            g_session_fullscreen = -1;
            g_want_fullscreen_apply.store(true);
            settings_save();
            return true;
        }
        /* fallthrough */
    case SDL_EVENT_KEY_UP: {
        if (!capturing()) return false;
        bool down = e->type == SDL_EVENT_KEY_DOWN;
        if (down && e->key.scancode == SDL_SCANCODE_ESCAPE) {  // Esc: back out of popups, else close
            QEvent q = {};
            q.kind = QEvent::KEY; q.key = ImGuiKey_Escape; q.down = true; push(q);
            q.down = false; push(q);
            return true;
        }
        ImGuiKey k = key_from_scancode(e->key.scancode);
        if (k != ImGuiKey_None) { QEvent q = {}; q.kind = QEvent::KEY; q.key = k; q.down = down; push(q); }
        // (and the modifier: ImGui's io.KeyCtrl / KeyShift come from these, not from the keys - the Mods tab's
        // Ctrl+Up / Down, shift-selecting in a text field)
        ImGuiKey mod = k == ImGuiKey_LeftCtrl || k == ImGuiKey_RightCtrl ? ImGuiMod_Ctrl
                     : k == ImGuiKey_LeftShift || k == ImGuiKey_RightShift ? ImGuiMod_Shift : ImGuiKey_None;
        if (mod != ImGuiKey_None) { QEvent q = {}; q.kind = QEvent::KEY; q.key = mod; q.down = down; push(q); }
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
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_STICK) ls_down = down;
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) rs_down = down;
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) z_down = down;
        // (Steam keeps the Guide button for its own overlay: both stick presses together are the chord players try; a
        // GameCube controller has neither those nor Back: Start + Z with the GameCube layout on)
        bool chord = (back_down && start_down) || (ls_down && rs_down) || (bind_gamecube_active() && start_down && z_down);
        if (down && !typing && (chord || e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE)) {
            LOG("[menu] %s by controller %s\n", g_open.load() ? "closed" : "opened",
                e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE ? "Guide" : ls_down && rs_down ? "L3+R3" :
                back_down && start_down ? "Minus+Plus" : "Start+Z");
            set_open(!g_open.load());
            return true;
        }
        if (!capturing()) return false;
        ImGuiKey k = key_from_pad(e->gbutton.which, e->gbutton.button);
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
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: q.key = ImGuiKey_GamepadL2; q.value = v; push(q); break;
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: q.key = ImGuiKey_GamepadR2; q.value = v; push(q); break;
        default: break;
        }
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION:
        if (!capturing()) return false;
        { QEvent q = {}; q.kind = QEvent::MOUSE_POS; q.x = e->motion.x * g_pixel_density; q.y = e->motion.y * g_pixel_density; push(q); }
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        if (!capturing()) return false;
        {
            QEvent q = {};
            q.kind = QEvent::MOUSE_BUTTON;
            q.button = e->button.button == SDL_BUTTON_LEFT ? 0 : e->button.button == SDL_BUTTON_RIGHT ? 1 : 2;
            q.down = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            push(q);
        }
        return true;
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
    g_pixel_density = SDL_GetWindowPixelDensity(w);
    // Text input only while it's typed into: a text field being edited (clicked, or typing begun in it), or the game's
    // name entry with the keyboard used last. On a Steam Deck starting it brings up Steam's on-screen keyboard, which
    // came up with the menu itself before. A field or name entry used with the controller has our own keyboard (osk.mm).
    static bool text_input;
    bool want_text = (g_open.load() && g_text_field.load()) || (g_kbd.load() == 1 && !g_last_pad.load());
    if (want_text != text_input) {
        if (want_text) SDL_StartTextInput(w);
        else SDL_StopTextInput(w);
        LOG("[input] text input %s\n", want_text ? "on (a text field is typed into)" : "off");
        text_input = want_text;
    }
    static bool first = true;
    if (first || g_want_fullscreen_apply.exchange(false)) {
        if (first) {
            const char *mode = getenv("RECOMPLAUNCHER_MODE");
            if (mode && !strcmp(mode, "bigpicture")) g_session_fullscreen = 1;
        }
        first = false;
        SDL_SetWindowFullscreen(w, window_fullscreen());
    }
}

// ------------------------------------------------------------------ render thread
static bool g_inited;
static ImGuiContext *g_ctx;  // ours: the start screen (back to it after a reboot) has its own context
static ImFont *g_font, *g_font_big;
static ImFont *g_menu_font, *g_menu_font_big;  // the menu window (Baloo 2); everything else keeps g_font
static int g_tab, g_tab_request = -2;  // (-2: no request; -1 is the Prelaunch tab)
static int g_focus_tab = -99;  // put the nav cursor on this tab next frame (-100: the selected one; -99: none)
static int g_focus_frames;

// The start screen's Settings opening: the controller's cursor starts on the first tab the first time in a session,
// later on the tab that's selected
void menu_tabs_focus(bool first_tab) { g_focus_tab = first_tab ? -1 : -100, g_focus_frames = 0; }
int g_tab_request_ext = -1;

static void style_init(void) {
    ImGuiStyle &s = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    s.WindowRounding = 0; s.FrameRounding = 8; s.GrabRounding = 8; s.TabRounding = 8; s.ChildRounding = 0;  // (TTYD's rounded cards)
    s.WindowPadding = ImVec2(28, 24); s.FramePadding = ImVec2(14, 8); s.ItemSpacing = ImVec2(14, 12);
    s.WindowBorderSize = 0; s.ScrollbarSize = 18; s.ScrollbarRounding = 8;
    theme::apply(s);
    // the game's colors (theme.h mp_*): ImGui's own widgets - the Controls page's sliders and check boxes,
    // buttons, fields - in its blues and gold; the window, the tabs and the option rows are drawn (menu_render, tabs_body,
    // option_rows.mm)
    ImVec4 *c = s.Colors;
    c[ImGuiCol_WindowBg] = theme::mp_bg;  // (the menu's own window: drawn, menu_render)
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(0.025f, 0.04f, 0.08f, 0.98f);
    c[ImGuiCol_Text] = theme::mp_text;
    c[ImGuiCol_TextDisabled] = ImVec4(0.46f, 0.52f, 0.62f, 1);
    c[ImGuiCol_FrameBg] = c[ImGuiCol_Button] = c[ImGuiCol_Header] = theme::mp_fill;
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_ButtonHovered] = c[ImGuiCol_HeaderHovered] = theme::mp_fill_hot;
    c[ImGuiCol_FrameBgActive] = c[ImGuiCol_ButtonActive] = c[ImGuiCol_HeaderActive] = ImVec4(0.26f, 0.44f, 0.74f, 0.95f);
    c[ImGuiCol_CheckMark] = theme::mp_bright;
    c[ImGuiCol_SliderGrab] = theme::mp_line;
    c[ImGuiCol_SliderGrabActive] = theme::mp_bright;
    c[ImGuiCol_NavCursor] = theme::mp_bright;
    c[ImGuiCol_Separator] = ImVec4(theme::mp_line.x, theme::mp_line.y, theme::mp_line.z, 0.45f);
    c[ImGuiCol_Border] = ImVec4(theme::mp_line.x, theme::mp_line.y, theme::mp_line.z, 0.55f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0.25f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.20f, 0.32f, 0.55f, 0.9f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.30f, 0.46f, 0.76f, 1);
    c[ImGuiCol_ScrollbarGrabActive] = theme::mp_line;
    c[ImGuiCol_TableHeaderBg] = theme::mp_fill;
    // (tabs_body draws the tabs' shapes under ImGui's labels)
    c[ImGuiCol_Tab] = c[ImGuiCol_TabHovered] = c[ImGuiCol_TabSelected] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TabDimmed] = c[ImGuiCol_TabDimmedSelected] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TabSelectedOverline] = c[ImGuiCol_TabDimmedSelectedOverline] = ImVec4(0, 0, 0, 0);
}


static void init(void) {
    IMGUI_CHECKVERSION();
    g_ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.IniFilename = NULL;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    const char *paths[] = {"/System/Library/Fonts/Avenir Next.ttc", "/System/Library/Fonts/Helvetica.ttc",
                           "C:/Windows/Fonts/segoeui.ttf", "/system/fonts/Roboto-Regular.ttf",  // (Android)
                           "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                           "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"};
    for (const char *p : paths) {
        if (FILE *f = fopen(p, "rb")) fclose(f);  // a missing file is an assertion in ImGui, not a NULL return
        else continue;
        if (!g_font) g_font = io.Fonts->AddFontFromFileTTF(p, 34, &cfg);
        if (g_font && !g_font_big) { ImFontConfig b = cfg; b.FontNo = 0; g_font_big = io.Fonts->AddFontFromFileTTF(p, 56, &b); }
    }
    // the menu window itself: Baloo 2 SemiBold, as on the start screen (shipped, OFL), at its Settings window's sizes; the
    // FPS counter, overlays and on-screen keyboard keep the fonts above
    char baloo[1024];
    if (const char *f = getenv("LARECOMP_MENU_FONT")) strlcpy(baloo, f, sizeof baloo);  // (test) another weight / face
    if (getenv("LARECOMP_MENU_FONT") || rt_resource("Baloo2-SemiBold.ttf", "third_party/fonts/Baloo2/Baloo2-SemiBold.ttf", baloo, sizeof baloo)) {
        g_menu_font = io.Fonts->AddFontFromFileTTF(baloo, 39, &cfg);
        g_menu_font_big = io.Fonts->AddFontFromFileTTF(baloo, 72, &cfg);
    }
    if (!g_font) g_font = io.Fonts->AddFontDefault();
    if (!g_font_big) g_font_big = g_font;
    if (!g_menu_font || !g_menu_font_big) g_menu_font = g_font, g_menu_font_big = g_font_big;
    style_init();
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

// Section header in the big font.
static void header(const char *t) {
    ImGui::PushFont(g_font_big);
    ImGui::TextColored(theme::heading, "%s", t);
    ImGui::PopFont();
    ImGui::Separator();
    ImGui::Spacing();
}

static void hint(const char *t) {
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("%s", t);
    ImGui::PopTextWrapPos();
}

// A row with a label on the left and a choice of options on the right (dpad left/right cycles).
// reserve: room kept free right of the combo (a button on the same line)
static bool choice(const char *label, int *value, const char *const *names, int n, float reserve = 0) {
    ImGui::PushID(label);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.45f);
    bool changed = false;
    ImGui::SetNextItemWidth(reserve > 0 ? -reserve : -1);
    if (ImGui::BeginCombo("##c", names[*value])) {
        for (int i = 0; i < n; i++) {
            if (ImGui::Selectable(names[i], i == *value)) { *value = i; changed = true; }
            if (i == *value) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemFocused() && !ImGui::IsPopupOpen("##c")) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            *value = (*value + 1) % n; changed = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            *value = (*value + n - 1) % n; changed = true;
        }
    }
    ImGui::PopID();
    return changed;
}

extern "C" double output_scale_dynamic_factor(void);
extern "C" bool game_temporal_upscalers(void);  // runtime/hle/game.c: DLSS and FSR 3 / 4 work in this game
extern "C" void vk_shader_record_counts(int *programs, int *pipelines);  // runtime/nvn/vulkan/exec.c
extern "C" int texmods_count(void);                                      // runtime/nvn/vulkan/texmods.c
extern "C" const char *texmods_folder(void);
extern "C" int vk_hdr_status(void);  // runtime/nvn/vulkan/hdr.c: 0 no HDR display, 1 available, 2 on now
extern "C" const char *vk_api_status(void);  // runtime/nvn/vulkan/device.c: the graphics API in use
extern "C" float vk_hdr_ui_nits(void);  // (the same: HUD brightness in nits)
extern "C" void renderer_frame_times(float out[3]);  // runtime/nvn/vulkan/exec.c (Vulkan only)
extern "C" void output_scale_render_size(double *w, double *h);

static void tab_display(void) {
    float scale = ImGui::GetFontSize() / 34;
    opt_begin("##video", scale);
    opt_section("Display");
    {   // (runtime/hle/game.c widescreen_allowed / rt_cam_aspect; the renderers' output_scale reshape)
        const char *aspects[] = {"Unlocked", "Original 16:9"};
        opt_choice("Aspect ratio", &g_settings.aspect, aspects, 2, ASPECT_UNLOCKED,
                   "Unlocked: a window wider than 16:9 - an ultrawide screen, 21:9 or 32:9 - shows more of the world "
                   "to the sides instead of black bars. The HUD, menus and text keep their shape in the middle 16:9. "
                   "Original 16:9: the game's own framing, with bars.");
    }
    if (PRIME_OPTIONS) {  // (Prime's HUD, pause screen and crosshair hooks)
        {   // (runtime/nvn/vulkan/exec.c hud_side)
            const char *places[] = {"Screen edges", "21:9", "Middle 16:9"};
            opt_choice("HUD position", &g_settings.hud, places, 3, HUD_EDGES,
                       "On a screen wider than 16:9, with the aspect ratio unlocked: where the HUD's side pieces go - the "
                       "radar, map, visor and beam icons, missile count and the frames around them. Screen edges: out to "
                       "the sides of the screen. 21:9: as far as a 21:9 screen's edges - on a 32:9 screen, nearer the "
                       "middle. Middle 16:9: where the game puts them, in the middle of the screen. The energy bar stays "
                       "in the middle.");
        }
        {   // (runtime/nvn/vulkan/exec.c pause_fill)
            const char *fits[] = {"Fill the screen", "Middle 16:9"};
            opt_choice("Pause screen", &g_settings.pause, fits, 2, PAUSE_FILL,
                       "On a screen wider than 16:9, with the aspect ratio unlocked: the map and the pause menu "
                       "(inventory, log book, options). Fill the screen: stretched sideways to the screen's edges - on a "
                       "32:9 screen, twice as wide. Middle 16:9: as the game draws them, in the middle of the screen.");
        }
        opt_toggle("Crosshair", &g_settings.crosshair, true,
                   "The aiming crosshair in the middle of the Combat Visor (and the Pointer control scheme's). Off: no "
                   "crosshair; the lock-on, scan and grapple markers still show what you can target.");
    }
    bool fs = window_fullscreen();
    if (opt_toggle("Fullscreen", &fs, false, "Fills the screen. Also: F11, Alt+Enter or Cmd+Ctrl+F.")) {
        g_settings.fullscreen = fs;
        g_session_fullscreen = -1;
        g_want_fullscreen_apply.store(true);
    }
    opt_toggle("Show FPS", &g_settings.show_fps, false,
               "Shows the frame rate in the top right corner, and below it what each frame takes, in milliseconds: "
               "GAME the game's world update, RENDER the game's drawing and OrigamiRecomp's translation of it (the "
               "CPU), GPU the graphics card's work. The largest is what holds the frame rate back - a frame at 60 "
               "fps has 16.7 ms.");
    {   // (runtime/hle/game.c game_frame_rate, rt_mod MOD_FPS60 / MOD_FPS_FREE: tools/patches.py VARIANTS)
        static const char *const rates[] = {"30 (original)", "60", "90", "120", "144"};
        static const int fps[] = {30, 60, 90, 120, 144};
        int i = 0;
        for (int k = 0; k < 5; k++) if (g_settings.frame_rate == fps[k]) i = k;
        if (opt_choice("Frame rate", &i, rates, 5, 0,
                       "30: the game's own frame rate.\n\n60: the game itself runs at 60 frames a second, at its "
                       "normal speed - smoother movement, camera and animations.\n\n90, 120, 144: as many frames a "
                       "second, each stepping the game by the time it took (for a display that fast; V-Sync off or a "
                       "display of that refresh rate). Applies at once.\n\nWork in progress above 30: movement, the "
                       "camera, animations and text keep their speed, but some of the game's own timers count frames "
                       "and run faster - the button hints come back sooner when Mario stands still.", false))
            g_settings.frame_rate = fps[i];
    }
    // (runtime/nvn/vulkan/device.c present_mode; the swapchain is remade on a change)
    opt_section("HDR");
    {   // (runtime/nvn/vulkan/hdr.c; device.c makes the swapchain again on a change)
        int st = vk_hdr_status();
        char d[900];
        snprintf(d, sizeof d,
                 "High dynamic range: flames, lamps, sparkles and paper in bright sun go past the brightness of white, "
                 "up to your display's peak. The game works these out but cuts them off at white on an ordinary (SDR) "
                 "screen. The rest of the picture looks as it always has. If the game looks too dark to you, raise Paper "
                 "white.\n\nNeeds an HDR display with HDR turned "
                 "on in the system's display settings (Windows: Settings > System > Display > Use HDR).\n\n%s",
                 st == 2 ? "On: the game goes to your display as HDR." :
                 st == 1 ? "Your display takes HDR." :
                 "Your display isn't taking HDR right now: turn on HDR in the system's display settings (it applies "
                 "at once).");
        if (st == 0 && !g_settings.hdr) opt_disable_next();
        opt_toggle("HDR", &g_settings.hdr, false, d);
        if (!g_settings.hdr) opt_disable_next();
        opt_int("Peak brightness", &g_settings.hdr_peak, HDR_PEAK_MIN, HDR_PEAK_MAX, 50, 1000, "%d nits",
                "The brightest your display gets, in nits (cd/m2): the game's brightest lights are made to near it and "
                "go no further, so nothing clips. The Windows HDR Calibration app, or your display's specifications, "
                "tell what it is (often 600 to 1000 for a monitor, 1000 to 2000 for a TV).");
        if (!g_settings.hdr) opt_disable_next();
        opt_int("Paper white", &g_settings.hdr_paper, HDR_PAPER_MIN, HDR_PAPER_MAX, 10, 200, "%d nits",
                "How bright white is, and the whole picture with it: menus, speech bubbles, a white wall in daylight. "
                "200 suits most rooms; more in a bright room or for a brighter game, less in a dark room. The lights go "
                "above it up to the peak brightness.");
        if (!g_settings.hdr) opt_disable_next();
        {   // (hdr.c vk_hdr_ui_nits)
            char f[40];
            snprintf(f, sizeof f, "%%d%%%% (%d nits)", (int)lroundf(vk_hdr_ui_nits()));
            opt_int("HUD brightness", &g_settings.hdr_hud, HDR_HUD_MIN, HDR_HUD_MAX, 5, 100, f,
                    "How bright the game's 2D is next to its world, as a part of paper white: the HUD, speech bubbles "
                    "and menus, and this menu with them. Lower it when they look too bright in a dark room. The world "
                    "keeps its brightness; at 100% they are as bright as paper white.");
        }
        if (!g_settings.hdr) opt_disable_next();
        opt_int("Wide color", &g_settings.hdr_wide, 0, HDR_WIDE_MAX, 5, 0, "%d%%",
                "Makes the world's colors richer, out into the wider color range HDR displays have, past what an "
                "ordinary (SDR) screen can show. The game has no colors of its own out there: these are made from its "
                "colors, so Off keeps the game's look. The more colorful something is, the more it changes; grays stay "
                "gray, nothing gets brighter or darker, and the HUD and menus keep their colors.",
                "Off");
        if (opt_button("Reset the HDR settings", "Peak brightness 1000 nits, Paper white 200 nits, HUD brightness 100%, Wide "
                       "color off. HDR itself stays as it is.")) {
            g_settings.hdr_peak = 1000, g_settings.hdr_paper = 200, g_settings.hdr_hud = 100, g_settings.hdr_wide = 0;
        }
    }
    opt_section("Rendering");
    // the Switch's mode as the game sees it (runtime/services/am.c), live
    if (opt_toggle("Handheld mode", &g_settings.handheld, false,
                   "Draws the game as a Switch does away from its dock: the 3D at 1152 x 648 and the picture and menus "
                   "at 1280 x 720, instead of 1600 x 900 and 1080p. Much lighter for the graphics card - the game's "
                   "lighting is worked out for each of its own pixels, whatever the internal resolution - and on a "
                   "720p or 800p screen (Steam Deck) sharper than the TV picture scaled down. On for the Steam Deck "
                   "presets.\n\nIn handheld mode the picture keeps the Switch's 16:9 shape.")) {
        am_switch_mode_changed();
    }
    // display order -> RES_* (the ini / enum order predates the menu order)
    // (Match display in the middle: left from it 75% / 50% / 25%, right Dynamic then the fixed heights; user
    // 2026-10-11 in LAS Recomp. MPR's own image is 1600 x 900, so LAS's "1x-4x" of 1080p became heights: 4K asked
    // for by the user 2026-10-23; 8K = 4K supersampled on a 4K screen)
    enum { RES_MATCH_AT = 3, NRES = 5 + N_RES_LINES };
    static const char *res[NRES] = {"25%", "50%", "75%", "Match display", "Dynamic"};
    static const int res_mode[5] = {RES_Q25, RES_Q50, RES_Q75, RES_MATCH, RES_DYNAMIC};
    for (int i = 0; i < N_RES_LINES; i++) res[5 + i] = g_res_names[i];
    {
        int ri = RES_MATCH_AT;
        for (int i = 0; i < 5; i++) if (res_mode[i] == g_settings.res_mode) ri = i;
        for (int i = 0; i < N_RES_LINES; i++)
            if (g_settings.res_mode == RES_FIXED && g_settings.res_lines == g_res_lines[i]) ri = 5 + i;
        double rw, rh;
        output_scale_render_size(&rw, &rh);
        char d[600];
        int n = snprintf(d, sizeof d, "How sharp the 3D image is. Match display: your screen's own resolution (a 4K "
                                      "screen renders 4K). Dynamic: as sharp as your GPU keeps at full speed. 900p: the "
                                      "Switch's own. 1080p-8K: that many lines, whatever the window - more than the "
                                      "screen has is scaled down (supersampling, smoother edges). 75%% / 50%% / 25%%: a "
                                      "share of the display, for slower machines.\n\nThe game renders at %.0f x %.0f.", rw, rh);
        if (g_settings.res_mode == RES_DYNAMIC)
            snprintf(d + n, sizeof d - n, " Dynamic: %.0f%% of the display right now.", output_scale_dynamic_factor() * 100);
        if (opt_choice("Internal resolution", &ri, res, NRES, RES_MATCH_AT, d, false)) {
            if (ri < 5) g_settings.res_mode = res_mode[ri];
            else g_settings.res_mode = RES_FIXED, g_settings.res_lines = g_res_lines[ri - 5];
        }
    }
    {   // (runtime/nvn/vulkan/exec.c compute_runs_per_side: 0 off, 2 or 3 runs a side)
        static const char *const fines[] = {"Off", "2x", "3x"};
        int i = g_settings.fine_lighting >= 3 ? 2 : g_settings.fine_lighting >= 2 ? 1 : 0;
        if (opt_choice("Fine lighting", &i, fines, 3, 1,
                       "Works out the game's lighting at a finer resolution than the Switch's, so lit edges follow the "
                       "shapes instead of stepping along in the Switch's larger pixels. 2x: up to twice its resolution "
                       "each way (1800 lines). 3x: up to three times (2700 lines), for 4K and up - sharper still, and "
                       "costlier. Both take graphics card time above 900 lines: lower it if the frame rate drops. "
                       "Not used on integrated graphics (the Steam Deck's).", false))
            g_settings.fine_lighting = i == 2 ? 3 : i == 1 ? 2 : 0;
    }
    {   // (runtime/nvn/vulkan/textures.c shadow_map_factor)
        static const char *const shadows[] = {"Original", "High"};
        opt_choice("Shadow detail", &g_settings.shadow_quality, shadows, 2, 0,
                   "High draws the shadows into maps four times as detailed each way, so shadows that shimmer or "
                   "flicker as things move (the bridge north of Toad Town) hold steady. Most scenes look the same. "
                   "Takes 500 to 750 MB more graphics card memory and a little of its time. Not used on integrated "
                   "graphics (the Steam Deck's).", false);
    }
    // NVIDIA DLSS (runtime/nvn/dlss.h): offered when origamirecomp_ngx.dll is next to the executable (Windows) or it was
    // built in (Linux); it takes over from the upscaler and anti-aliasing below, which stay for when it can't run
    bool dl_on = false;
    if (dlss_compiled() && game_temporal_upscalers()) {
        bool avail = dlss_available();
        char d[900];
        snprintf(d, sizeof d,
                 "NVIDIA's AI upscaling and anti-aliasing, on GeForce RTX graphics cards. It builds each frame from "
                 "several rendered ones, so a lower internal resolution still looks sharp, and edges are smooth. "
                 "While it's on it replaces the upscaler and anti-aliasing below. At Match display it only "
                 "anti-aliases (DLAA).\n\nTurning and walking stay sharp; things that move on their own (enemies, "
                 "shots) can leave faint trails.\n\nDLSS: %s", dlss_status());
        if (!avail && !g_settings.dlss) opt_disable_next();
        opt_toggle("NVIDIA DLSS", &g_settings.dlss, false, d);
        dl_on = g_settings.dlss && avail;
    }
    // AMD FSR 1 next to bilinear, and FSR 3 / FSR 4 where AMD's runtime runs them on this GPU (runtime/nvn/fsr.h): those
    // take over from the anti-aliasing below too, and work at Match display (anti-aliasing only, like DLAA)
    bool fsr_t = false;  // (FSR 3 / 4 takes the frames)
    bool fsr_any = false;  // (FSR 3 or 4 runs on this GPU: the SMAA row points to it, issue #122)
    {   // (Eden's Window Adapting Filters: exec.c post_resample; FSR 1's own passes; FSR 3 / 4 where they run)
        const char *ups[16];
        int upv[16], nu = 0;
        bool f3 = game_temporal_upscalers() && fsr_available(3), f4 = game_temporal_upscalers() && fsr_available(4);
        fsr_any = f3 || f4;
        static const struct { const char *n; int v; } base[] = {
            {"Nearest neighbor", UPSCALE_NEAREST}, {"Bilinear", UPSCALE_BILINEAR}, {"Bicubic", UPSCALE_BICUBIC},
            {"Zero-tangent", UPSCALE_ZERO_TANGENT}, {"B-spline", UPSCALE_BSPLINE}, {"Mitchell", UPSCALE_MITCHELL},
            {"Spline16", UPSCALE_SPLINE16}, {"Gaussian", UPSCALE_GAUSSIAN}, {"Lanczos", UPSCALE_LANCZOS},
            {"Area", UPSCALE_AREA}, {"AMD FSR 1", UPSCALE_FSR1}};
        for (const auto &e : base) ups[nu] = e.n, upv[nu++] = e.v;
        if (f3) ups[nu] = "AMD FSR 3", upv[nu++] = UPSCALE_FSR3;
        if (f4) ups[nu] = "AMD FSR 4", upv[nu++] = UPSCALE_FSR4;
        int eff = g_settings.upscaler;  // (what runs: FSR 4 -> FSR 3 -> FSR 1 where one isn't there, as exec.c tu_kind)
        if (eff == UPSCALE_FSR4 && !f4) eff = UPSCALE_FSR3;
        if (eff == UPSCALE_FSR3 && !f3) eff = UPSCALE_FSR1;
        int ui = 10, def = 10;  // (AMD FSR 1)
        for (int i = 0; i < nu; i++) if (upv[i] == eff) ui = i;
        fsr_t = !dl_on && (eff == UPSCALE_FSR3 || eff == UPSCALE_FSR4);
        char udm[2600];
        size_t n = (size_t)snprintf(udm, sizeof udm,
                 "How the image is scaled to its place in the window - up from a lower internal resolution, or down "
                 "from a higher one (supersampling: 4K or 8K on a smaller screen). Eden's Window Adapting Filters:\n\n"
                 "Area: each pixel the average of what it covers - the cleanest for supersampling. Lanczos: sharp, "
                 "a little ringing at hard edges. Bicubic, Spline16: sharp and smooth. Mitchell: balanced. B-spline, "
                 "Gaussian: soft, no halos. Zero-tangent: smooth steps between pixels. Bilinear: plain. Nearest "
                 "neighbor: blocky, every pixel kept as it is.\n\nAMD FSR 1: edge-aware upscaling and sharpening "
                 "(scaling down, Area).");
        if (f3 && n < sizeof udm)
            n += (size_t)snprintf(udm + n, sizeof udm - n,
                 "\n\nAMD FSR 3: builds each frame from several rendered ones, so a lower internal resolution still "
                 "looks sharp and edges are smooth. It replaces the anti-aliasing below, and at Match display it only "
                 "anti-aliases. Runs on any graphics card.");
        if (f4 && n < sizeof udm)
            n += (size_t)snprintf(udm + n, sizeof udm - n,
                 "\n\nAMD FSR 4: the same with AMD's AI model - sharper and steadier, for a little more GPU time. On "
                 "AMD Radeon graphics.");
        if ((f3 || f4) && n < sizeof udm)
            n += (size_t)snprintf(udm + n, sizeof udm - n,
                 "\n\nTurning and walking stay sharp; things that move on their own (enemies, shots) can leave faint "
                 "trails. Menus and movies use FSR 1.");
#ifdef _WIN32
        if (game_temporal_upscalers() && n < sizeof udm)
            n += (size_t)snprintf(udm + n, sizeof udm - n, "\n\nAMD FSR 3 / 4: %s.", fsr_status());
#endif
        if (dl_on) {
            if (n < sizeof udm) snprintf(udm + n, sizeof udm - n, "\n\nNot used while NVIDIA DLSS is on.");
            opt_disable_next();
        } else if (g_settings.res_mode == RES_MATCH && !f3 && !f4) {  // (renders at the window's size: nothing to scale)
            if (n < sizeof udm)
                snprintf(udm + n, sizeof udm - n, "\n\nNot used at Match display: the game already renders at your display's resolution.");
            opt_disable_next();
        } else if (g_settings.res_mode == RES_MATCH && n < sizeof udm) {
            snprintf(udm + n, sizeof udm - n, "\n\nAt Match display only FSR 3 / 4 do something: they anti-alias.");
        }
        if (opt_choice("Window filter", &ui, ups, nu, def, udm)) g_settings.upscaler = upv[ui];
        // (exec.c: RCAS after FSR 1's upscale - exp2(-stops), 100% = 0 stops)
        if (dl_on || fsr_t || !(eff == UPSCALE_FSR1) || g_settings.res_mode == RES_MATCH) opt_disable_next();
        opt_int("FSR sharpness", &g_settings.fsr_sharpness, 0, 100, 5, 90, "%d%%",
                "How much AMD FSR 1 sharpens the upscaled image (Eden's FSR Sharpness). 100%: the most; 90%: AMD's "
                "own; lower is softer, with fewer halos. Used when FSR 1 scales the image up.");
    }
    if (dl_on || fsr_t) opt_disable_next();
    {   // (Off, FXAA, SMAA - Eden's Anti-Aliasing Method)
        static const char *const aas[] = {"Off", "FXAA", "SMAA"};
        static const int aav[] = {AA_OFF, AA_FXAA, AA_SMAA};
        int aa = g_settings.antialias == AA_FXAA ? 1 : g_settings.antialias == AA_SMAA ? 2 : 0;
        char ad[900];
        snprintf(ad, sizeof ad, "Smooths jagged edges of the game image before it is scaled to the window (Eden's "
                 "Anti-Aliasing Method). SMAA finds the edges and blends only along them, so textures stay sharp. FXAA: "
                 "faster and softer - it smooths any contrast, a little of the texture detail too. Most useful at a "
                 "lower internal resolution; with supersampling (4K / 8K on a smaller screen) edges are already "
                 "smooth.%s",
                 dl_on ? "\n\nNot used while NVIDIA DLSS is on." : fsr_t ? "\n\nNot used while AMD FSR 3 / 4 is on: it anti-aliases." :
                 fsr_any ? "\n\nSmoother still, also in motion: AMD FSR 3 / 4 in Upscaler above. It builds each frame from "
                           "several rendered ones and replaces SMAA; at Match display it only anti-aliases." : "");
        if (opt_choice("Anti-aliasing", &aa, aas, 3, 0, ad, false)) g_settings.antialias = aav[aa];
    }
    // (texture mods: the Mods tab; LAS Recomp's "Remove blur" and "Hide Hero Mode icon" are gone: Link's Awakening only)
    // Steam Deck presets (settings.c settings_steam_deck_preset; a Deck's first start takes the 30 fps one)
    opt_section(settings_on_steam_deck() ? "Steam Deck" : "Steam Deck / handhelds");
    if (opt_button("Preset: Performance (60 fps)",
                   "Sets the options above for 60 fps on a Steam Deck (or a similar handheld): Handheld mode, "
                   "rendered at the screen's own resolution (1280 x 720 on the Deck), 2x texture filtering, no "
                   "anti-aliasing. Turn on Show FPS to see whether it holds 60 where you play; if not, a lower "
                   "internal resolution (75%) or the Quality preset."))
        settings_steam_deck_preset(60);
    if (opt_button("Preset: Quality (30 fps)",
                   "Sets the options above for the best picture on a Steam Deck: the game's full docked (TV) "
                   "picture at 1600 x 900, scaled down to the screen, SMAA anti-aliasing, 16x texture filtering, at "
                   "the game's original 30 fps. Smoother edges and finer detail than Performance, at half the frame "
                   "rate and more battery."))
        settings_steam_deck_preset(30);
    opt_end();
}

extern "C" bool motion_available(void);  // runtime/hle/motion.c
extern "C" const char *motion_direct(void);

// Gameplay: Metroid Prime's own options (runtime/hle/game.c, motion.c), live
// The Advanced tab (Eden's Graphics > Advanced and Extras, where they mean something for a recompiled game): the
// present mode, texture filtering, the GPU's clocks, the graphics API, shaders. (Not here: Eden's GPU / DMA
// accuracy, extended dynamic state, reactive flushing and its other emulation switches - OrigamiRecomp runs the game's
// code itself, there's nothing to emulate there; Fast GPU Time - TTYD never times its GPU work, so a faster-looking
// GPU changes nothing; Memory Layout - see runtime/kernel.c GetInfo 6.)
static void tab_advanced(void) {
    opt_begin("##advanced", ImGui::GetFontSize() / 34);
    opt_section("Display");
    {   // (runtime/nvn/vulkan/device.c present_mode; the swapchain is made again on a change)
        static const char *const vm[] = {"Mailbox", "FIFO", "FIFO relaxed", "Off"};
        int i = g_settings.vsync_mode & 3;
        if (opt_choice("V-Sync", &i, vm, 4, VSYNC_MAILBOX,
                       "How finished frames reach the screen (Eden's VSync Mode).\n\nMailbox: no tearing, and the "
                       "game never waits for the screen - the newest frame is shown at each refresh. FIFO: no "
                       "tearing, each frame queued for its refresh; if your desktop's compositor is slow or busy "
                       "(screen capture, another busy window), the game can slow down with it. FIFO relaxed: as "
                       "FIFO, but a frame that comes late is shown at once (a tear then, no stutter). Off: each frame "
                       "goes to the screen the moment it's done - a little less input lag, but tearing (a line across "
                       "the image where two frames meet).", false)) {
            g_settings.vsync_mode = i;
            g_settings.vsync = i != VSYNC_IMMEDIATE;
        }
    }
    opt_section("Textures");
    {
        static const char *const af[] = {"Game's own", "2x", "4x", "8x", "16x"};
        static const int levels[] = {0, 2, 4, 8, 16};
        int ai = 4;
        for (int i = 0; i < 5; i++) if (levels[i] == g_settings.aniso) ai = i;
        if (opt_choice("Texture filtering", &ai, af, 5, 4,
                       "Anisotropic filtering: floors, walls and paths seen at a shallow angle stay sharp into the "
                       "distance instead of blurring. 16x is the sharpest and costs next to nothing on a recent GPU. "
                       "Game's own: the Switch's filtering.", false))
            g_settings.aniso = levels[ai];
    }
    {   // the game's ASTC textures kept as BC7 (runtime/nvn/vulkan/textures.c astc_as_bc7)
        static const char *ct[3] = {"Auto", "On", "Off"};
        static const int ct_v[3] = {COMPACT_TEX_AUTO, COMPACT_TEX_ON, COMPACT_TEX_OFF};
        int ci = 0;
        for (int i = 0; i < 3; i++) if (ct_v[i] == g_settings.compact_textures) ci = i;
        if (opt_choice("Compact textures", &ci, ct, 3, 0,
                       "The game's textures are stored in a format (ASTC) most PC graphics cards can't read, so "
                       "OrigamiRecomp unpacks them - to 16 times their size. On: they're packed again into one your card "
                       "reads (BC7), a quarter of the memory, for a very small loss of detail in a few of them. Auto: on "
                       "for integrated graphics such as the Steam Deck's, whose memory is shared with the rest of the "
                       "system (on the Deck, Toad Town's textures take about 0.8 GB instead of 2.9 GB), and for graphics "
                       "cards with less than 5 GB of their own; off on bigger cards. Whatever this says, a card that "
                       "runs out of memory for a texture gets them on for the rest of the session instead of a "
                       "crash.\n\nFor textures loaded from then on: restart for all of them.", false))
            g_settings.compact_textures = ct_v[ci];
    }
    opt_section("GPU");
    opt_toggle("Force maximum GPU clocks", &g_settings.gpu_max_clocks, false,
               "Keeps your graphics card at its top clocks (Eden's Force maximum clocks). A card lowers its clocks "
               "when it has little to do and takes a moment to raise them again, so a frame after a light stretch "
               "can come late - a small hitch. With this on, a tiny compute loop keeps it busy at the lowest "
               "priority: steadier frame times, at the cost of power, heat and fan noise. Mostly worth it on "
               "desktop cards; on a laptop or a Steam Deck it drains the battery.");
    opt_section("Graphics card");
#ifdef VKGL
    {   // the graphics API (runtime/nvn/vulkan/device.c choose_api), from the next start
        static const char *api[3] = {"Auto", "Vulkan", "OpenGL"};
        static const int api_v[3] = {RENDERER_AUTO, RENDERER_VULKAN, RENDERER_OPENGL};
        int ai = 0;
        for (int i = 0; i < 3; i++) if (api_v[i] == g_settings.renderer) ai = i;
        char d[700];
        snprintf(d, sizeof d,
                 "How OrigamiRecomp talks to your graphics card. Vulkan runs best and has every feature. OpenGL is for "
                 "graphics cards and drivers without Vulkan (such as the GeForce GTX 400 / 500 series): it runs the "
                 "same game, without HDR, NVIDIA DLSS or AMD FSR 3 / 4, and needs OpenGL 4.5. Auto: Vulkan where it "
                 "works, else OpenGL.\n\nApplies the next time OrigamiRecomp starts.\n\nIn use: %s", vk_api_status());
        if (opt_choice("Graphics API", &ai, api, 3, 0, d)) g_settings.renderer = api_v[ai];
    }
#endif
    {   // (runtime/nvn/vulkan/exec.c: the shader record, vk_preload_start; the start screen waits for it on PLAY)
        int progs, pipes;
        vk_shader_record_counts(&progs, &pipes);
        char d[900];
        snprintf(d, sizeof d,
                 "Builds the game's shaders while the start screen is up: everything you've already seen, and the "
                 "shaders of the rest of the game that come with OrigamiRecomp (their code read from your own game "
                 "files). Without it, a shader is built the first time it's needed in a session, and whatever uses it "
                 "is missing for a moment - the pop-in and hitch as you walk into a room.\n\nThe first start takes a "
                 "while longer (a minute or more on a Steam Deck; B plays at once, the rest loads while you play), "
                 "later ones a few seconds; it uses more memory, the frame rate stays the same. From the next start "
                 "screen on.\n\nRecorded so far (on or off): %d shader programs, %d pipelines.",
                 progs, pipes);
        opt_toggle("Pre-load shaders", &g_settings.preload_shaders, false, d);
    }
    opt_end();
}

// This game's own Gameplay and Cheats tabs (the ones below are Metroid Prime's: PRIME_OPTIONS)
static void tab_gameplay_origami(void) {
    opt_begin("##gameplay", ImGui::GetFontSize() / 34);
    opt_section("Movies");
    if (opt_toggle("Skip movies", &g_settings.skip_movies, true,
                   "Start or A ends one of the game's movies once it has played for a second, and the game goes "
                   "straight on from its end. The movies are the few scenes the game plays as video instead of "
                   "drawing them as it goes; it has no skip of its own for them.\n\nThe game's other scenes are "
                   "played out as they go - there's no end to jump to - so Fast-forward, below, speeds them up "
                   "instead. The game's own Skip (B, at the bottom of the screen) on the trips it lets you skip, such "
                   "as the ropeway and the boat rides, works as always."))
        settings_save();
    opt_section("Fast-forward");
    {
        // (FF_SPEED_MIN..MAX and 0, as fast as the computer goes)
        static const int speeds[] = {2, 3, 4, 6, 8, 0};
        static const char *const names[] = {"2x", "3x", "4x", "6x", "8x", "As fast as it goes"};
        const int n = (int)(sizeof speeds / sizeof speeds[0]);
        int idx = 2;
        for (int i = 0; i < n; i++) if (speeds[i] == g_settings.ff_speed) idx = i;
        char key[64];  // (` alone is hard to see: the key's place)
        int sc = g_bind_key[BIND_FAST_FORWARD];
        if (sc == SDL_SCANCODE_GRAVE) snprintf(key, sizeof key, "the key left of 1 (`)");
        else snprintf(key, sizeof key, "%s", bind_key_label(sc));
        char d[900];
        snprintf(d, sizeof d, "How fast the game runs while you fast-forward: %s on a controller, %s on the "
                              "keyboard (the Controls tab's Fast-forward row changes them). "
                              "Everything goes faster, scenes, text and play alike; the sound keeps up in snatches. A held "
                              "presses itself again and again meanwhile, so the text goes by without pressing A for "
                              "every line (it answers a question the same way: let go of A for those).\n\nAs fast "
                              "as it goes: as fast as this computer can run the game - several times its speed in "
                              "Toad Town, far more in quieter places.",
                 bind_pad_label(bind_pad_host(BIND_FAST_FORWARD), bind_label_family()), key);
        if (opt_choice("Fast-forward speed", &idx, names, n, 2, d, false)) {
            g_settings.ff_speed = speeds[idx];
            settings_save();
        }
    }
    {
        static const char *const modes[] = {"Hold", "Press to turn on and off"};
        int m = g_settings.ff_toggle ? 1 : 0;
        if (opt_choice("Fast-forward", &m, modes, 2, 0,
                       "Hold: the game goes faster while you hold the fast-forward button or key. Press to turn on "
                       "and off: one press starts it, the next stops it (opening this menu stops it too).", false)) {
            g_settings.ff_toggle = m == 1;
            settings_save();
        }
    }
#ifndef __ANDROID__
    opt_section("Discord");
    {   // runtime/discord.c
        char d[700];
        snprintf(d, sizeof d, "Your Discord profile shows that you're playing, the place Mario is in, whether he's in "
                              "a battle, and how long you've played.\n\nNeeds the Discord app running on this "
                              "computer: OrigamiRecomp tells it, and nothing else. Turning this off clears it at "
                              "once.\n\n%s", discord_status_text());
        if (opt_toggle("Discord status", &g_settings.discord, true, d)) settings_save();
    }
#endif
    opt_end();
}
static void cheat_files_section(void);
static void tab_cheats_origami(void) {  // (runtime/hle/game.c cheats_frame)
    opt_begin("##cheats", ImGui::GetFontSize() / 34);
    opt_section("Mario");
    if (opt_toggle("Infinite HP", &g_settings.cheat_inf_hp, false,
                   "Mario's HP stays at its most: damage in battles and out of them takes nothing that lasts."))
        settings_save();
    if (opt_toggle("Max coins", &g_settings.cheat_max_coins, false,
                   "999,999 coins, kept full while it's on. They stay in your save once saved."))
        settings_save();
    if (opt_toggle("Infinite confetti", &g_settings.cheat_inf_confetti, false,
                   "The confetti bag stays full: throwing confetti to fill holes doesn't empty it."))
        settings_save();
    if (opt_toggle("Infinite ring time", &g_settings.cheat_inf_ring_time, false,
                   "In battle, the ring's timer stands still: take as long as you like to line enemies up."))
        settings_save();
    if (opt_toggle("Infinite ring moves", &g_settings.cheat_inf_ring_moves, false,
                   "In battle, ring moves don't run out: turn and slide the rings as often as you like. The turn "
                   "ends when the ring's timer runs out (never, with Infinite ring time on too)."))
        settings_save();
    cheat_files_section();
    opt_end();
}

static void tab_gameplay(void) {
    if (!PRIME_OPTIONS) { tab_gameplay_origami(); return; }
    opt_begin("##gameplay", ImGui::GetFontSize() / 34);
    opt_section("Camera");
    {
        float fov = (float)g_settings.fov;
        const double pi = 3.14159265358979;
        double across = 2 * atan(tan(g_settings.fov * pi / 360) * 16 / 9) * 180 / pi;
        char d[400];
        snprintf(d, sizeof d, "How much of the world the view takes in, in degrees from top to bottom. 55 is the game's "
                              "own. Wider shows more around you (and makes the world look farther away); the visor "
                              "and HUD stay as they are. Cutscenes keep their own framing.\n\nNow %d degrees, %.0f across "
                              "a 16:9 screen.", g_settings.fov, across);
        if (opt_slider("Field of view", &fov, FOV_MIN, FOV_MAX, 1, FOV_GAME, "%g", d)) g_settings.fov = (int)lroundf(fov);
    }
    {
        float wfov = (float)g_settings.weapon_fov;
        char d[400];
        snprintf(d, sizeof d, "The arm cannon is drawn as at this field of view, whatever the view's: at 55, the game's "
                              "own, it keeps its size and place on screen when you widen the view (with the view's, a "
                              "wide view shrinks it towards the middle). Its shots and effects go with it. Set it to "
                              "the field of view above (now %d) to have it widen with the view.", g_settings.fov);
        if (opt_slider("Weapon field of view", &wfov, FOV_MIN, FOV_MAX, 1, FOV_GAME, "%g", d))
            g_settings.weapon_fov = (int)lroundf(wfov);
    }
    opt_section("Motion");
    {
        char d[1100], src[96];
        const char *direct = motion_direct();
        if (direct) snprintf(src, sizeof src, "the %s's own gyro, read beside Steam Input", direct);
        else snprintf(src, sizeof src, "%s", motion_available() ? "gyro found" : "no gyro found");
        snprintf(d, sizeof d, "Your controller's gyro drives the game's own motion aiming, as a Joy-Con or Pro "
                              "Controller does on the Switch. Pick it in the game: pause, Options -> Controls -> "
                              "Control Scheme -> Pointer (aim and turn by pointing, as on the Wii) or Hybrid (sticks, "
                              "aiming by motion). The game then asks to calibrate: lay the controller flat for a "
                              "moment.\n\nNeeds a controller with a gyro: Steam Deck, Steam Controller, DualSense, "
                              "DualShock 4, Switch Pro Controller, Joy-Con (Xbox controllers have none). Played through "
                              "Steam Input too: Steam's stand-in controller has no gyro, so the real one's is read "
                              "directly, and Steam keeps the buttons and sticks.\n\nYour controller: %s.", src);
        opt_toggle("Gyro aiming", &g_settings.gyro, true, d);
    }
    opt_section("Cutscenes");
    opt_toggle("Skip any cutscene", &g_settings.skippable_cutscenes, false,
               "Every cutscene can be skipped with the game's own skip prompt, the first time too. The game normally "
               "lets you skip only the ones you've seen before.");
#ifndef __ANDROID__
    opt_section("Discord");
    {   // runtime/discord.c (issue #96)
        char d[700];
        snprintf(d, sizeof d, "Your Discord profile shows what you're playing: the world Samus is in, your item "
                              "percentage and how long you've played, as games with Discord support do.\n\n"
                              "Needs the Discord app running on this computer: OrigamiRecomp tells it, and nothing "
                              "else. Turning this off clears it at once.\n\n%s", discord_status_text());
        if (opt_toggle("Discord status", &g_settings.discord, true, d)) settings_save();
    }
#endif
    opt_section("Suit");
    {   // runtime/nvn/vulkan/suitmods.c
        static const char *const styles[SUIT_STYLES] = {"Original", "Custom"};
        static const char *const where =
            "\n\nEvery suit changes: Power, Varia, Gravity and Phazon. You see it on the pause screen's Samus "
            "(Inventory, X to look closer), in cutscenes and anywhere else she's shown. The visor, the suit's lights, "
            "the arm cannon in your view and the morph ball keep their colors.\n\nMade from your own game files as the "
            "suit loads: a change shows within a second.";
        char d[900];
        snprintf(d, sizeof d, "Samus' suit in other colors. Original: the game's. Custom: your own, below.%s", where);
        opt_choice("Suit colors", &g_settings.suit_style, styles, SUIT_STYLES, SUIT_ORIGINAL, d, true);
        if (g_settings.suit_style == SUIT_CUSTOM) {
            opt_indent(1);
            snprintf(d, sizeof d, "The helmet's color: its shell, the brow over the visor and the bulbs at its "
                                  "sides.%s", where);
            opt_choice("Helmet", &g_settings.suit_helmet, g_suit_color_names, N_SUIT_COLORS, SUIT_COLOR_BLUE, d, true);
            snprintf(d, sizeof d, "The armor's color: the Power Suit's chest and shoulders (maroon), the Varia and "
                                  "Gravity Suits' chest, the Phazon Suit's light plates.%s", where);
            opt_choice("Armor", &g_settings.suit_armor, g_suit_color_names, N_SUIT_COLORS, SUIT_COLOR_RED, d, true);
            snprintf(d, sizeof d, "The rest of the suit: the gold arms and legs, the Varia Suit's shoulders, the "
                                  "Gravity Suit's purple, the Phazon Suit's dark body.%s", where);
            opt_choice("Body", &g_settings.suit_body, g_suit_color_names, N_SUIT_COLORS, SUIT_COLOR_WHITE, d, true);
            opt_indent(-1);
        }
    }
    opt_end();
}

// Cheats (runtime/hle/cheats.c), live
// Upgrades: Samus' items in the game being played (runtime/hle/cheats.c: set as the game's pickups set them, on the
// game's thread; kept by a save at a save station like any pickup)
extern "C" int cheats_item(int item);  // its capacity, -1: no game in play
extern "C" void cheats_item_set(int item, int capacity);
extern "C" int cheats_item_most(int item);
enum { IT_ICE = 1, IT_WAVE = 2, IT_PLASMA = 3, IT_MISSILES = 4, IT_BOMBS = 6, IT_POWER_BOMBS = 7, IT_FLAMETHROWER = 8,
       IT_THERMAL = 9, IT_CHARGE = 10, IT_SUPER_MISSILE = 11, IT_GRAPPLE = 12, IT_XRAY = 13, IT_ICE_SPREADER = 14,
       IT_SPACE_JUMP = 15, IT_MORPH_BALL = 16, IT_BOOST = 18, IT_SPIDER = 19, IT_GRAVITY = 21, IT_VARIA = 22,
       IT_PHAZON = 23, IT_TANKS = 24, IT_WAVEBUSTER = 28, IT_ARTIFACT = 29 };

static const char *const UPGRADE_NOTE =
    "\n\nChanges the game you're playing, as finding the item would (or as if you never had): a save at a save station "
    "keeps it. Turning off something you need to get back out of where you are can leave you stuck.";

static void item_toggle(const char *label, int item, const char *what) {
    char d[700];
    snprintf(d, sizeof d, "%s%s", what, UPGRADE_NOTE);
    bool on = cheats_item(item) > 0;
    if (opt_toggle(label, &on, false, d)) cheats_item_set(item, on ? 1 : 0);
}

static void upgrades_section(void) {
    opt_section("Upgrades");
    if (cheats_item(IT_MISSILES) < 0) {
        hint("Load a save to set Samus' upgrades: her beams, visors, suits, missiles and the rest.");
        return;
    }
    {
        char d[700];
        snprintf(d, sizeof d, "Every beam, visor, suit and morph ball upgrade, the space jump boots and the grapple "
                              "beam, and as many missiles (250), power bombs (8) and energy tanks (14) as the game "
                              "holds, all full. Not the Chozo artifacts (below).%s", UPGRADE_NOTE);
        if (opt_button("Unlock all upgrades", d)) {
            for (int i = 0; i <= IT_TANKS; i++) cheats_item_set(i, cheats_item_most(i));
            cheats_item_set(IT_WAVEBUSTER, 1);
        }
    }
    {
        char d[700];
        int m = cheats_item(IT_MISSILES), pb = cheats_item(IT_POWER_BOMBS), t = cheats_item(IT_TANKS);
        snprintf(d, sizeof d, "How many missiles Samus can carry: the Missile Launcher holds 5, each expansion 5 more, "
                              "up to 250. More fills them up.%s", UPGRADE_NOTE);
        if (opt_int("Missiles", &m, 0, cheats_item_most(IT_MISSILES), 5, 0, "%d", d, "None")) cheats_item_set(IT_MISSILES, m);
        snprintf(d, sizeof d, "How many power bombs Samus can carry: 4 with the Power Bomb itself, each expansion 1 "
                              "more, up to 8. Needs the Morph Ball. More fills them up.%s", UPGRADE_NOTE);
        if (opt_int("Power bombs", &pb, 0, cheats_item_most(IT_POWER_BOMBS), 1, 0, "%d", d, "None"))
            cheats_item_set(IT_POWER_BOMBS, pb);
        snprintf(d, sizeof d, "Each energy tank is 100 more energy, up to 14 (1499). More fills the energy up.%s",
                 UPGRADE_NOTE);
        if (opt_int("Energy tanks", &t, 0, cheats_item_most(IT_TANKS), 1, 0, "%d", d, "None")) cheats_item_set(IT_TANKS, t);
    }
    {   // the suits are items of their own; she wears the best she has (Phazon, Gravity, Varia): here, each comes with
        // the ones before it, as in the game
        static const char *const suits[] = {"Power Suit", "Varia Suit", "Gravity Suit", "Phazon Suit"};
        int s = cheats_item(IT_PHAZON) > 0 ? 3 : cheats_item(IT_GRAVITY) > 0 ? 2 : cheats_item(IT_VARIA) > 0 ? 1 : 0;
        char d[700];
        snprintf(d, sizeof d, "The suit Samus wears, with the ones before it. Varia: no damage from heat (Magmoor "
                              "Caverns). Gravity: moving freely under water, and seeing farther there. Phazon: Phazon "
                              "doesn't hurt her.%s",
                 UPGRADE_NOTE);
        if (opt_choice("Suit", &s, suits, 4, 0, d, false)) {
            cheats_item_set(IT_VARIA, s >= 1);
            cheats_item_set(IT_GRAVITY, s >= 2);
            cheats_item_set(IT_PHAZON, s >= 3);
        }
    }
    opt_section("Beams");
    item_toggle("Charge Beam", IT_CHARGE, "Hold fire to charge a stronger shot; needed for the beam combos.");
    item_toggle("Ice Beam", IT_ICE, "Freezes enemies; opens white doors.");
    item_toggle("Wave Beam", IT_WAVE, "Arcing electric shots; opens purple doors.");
    item_toggle("Plasma Beam", IT_PLASMA, "Burning shots; opens red doors.");
    item_toggle("Super Missile", IT_SUPER_MISSILE, "Power Beam combo: a charged shot with missiles.");
    item_toggle("Ice Spreader", IT_ICE_SPREADER, "Ice Beam combo.");
    item_toggle("Wavebuster", IT_WAVEBUSTER, "Wave Beam combo.");
    item_toggle("Flamethrower", IT_FLAMETHROWER, "Plasma Beam combo.");
    opt_section("Visors");
    item_toggle("Thermal Visor", IT_THERMAL, "Sees heat: enemies in the dark, power conduits.");
    item_toggle("X-Ray Visor", IT_XRAY, "Sees through walls: hidden platforms and invisible enemies.");
    opt_section("Morph Ball");
    item_toggle("Morph Ball", IT_MORPH_BALL, "Roll into a ball through narrow tunnels.");
    item_toggle("Morph Ball Bomb", IT_BOMBS, "Bombs in morph ball form: break weak floors, bomb jump.");
    item_toggle("Boost Ball", IT_BOOST, "Charge to boost the morph ball: half pipes.");
    item_toggle("Spider Ball", IT_SPIDER, "The morph ball holds on to magnetic rails.");
    opt_section("Movement");
    item_toggle("Space Jump Boots", IT_SPACE_JUMP, "A second jump in the air.");
    item_toggle("Grapple Beam", IT_GRAPPLE, "Swing from grapple points.");
    // (Only in the inventory: the Artifact Temple's totems follow the world's scripts, which each artifact's own
    // room runs as it's picked up - not the item. Issue #110.)
    opt_section("Chozo Artifacts");
    static const char *const artifacts[12] = {"Truth", "Strength", "Elder", "Wild", "Lifegiver", "Warrior", "Chozo",
                                              "Nature", "Sun", "World", "Spirit", "Newborn"};
    for (int i = 0; i < 12; i++) {
        char label[48];
        snprintf(label, sizeof label, "Artifact of %s", artifacts[i]);
        item_toggle(label, IT_ARTIFACT + i, "One of the twelve Chozo artifacts, in the inventory. The Artifact Temple "
                                            "counts only the artifacts found in the world: these don't open the way to "
                                            "the Impact Crater.");
    }
}

static void open_mods_folder(void) {
    char *cwd = SDL_GetCurrentDirectory();
    char url[1200];
    snprintf(url, sizeof url, "file:///%s%s", cwd ? cwd : "", mods_folder());
    for (char *c = url; *c; c++) if (*c == '\\') *c = '/';
    SDL_OpenURL(url);
    SDL_free(cwd);
}

// Mods: emulator mods (runtime/mods.c - game files and cheat files made for Ryujinx / yuzu and the Switch, a folder
// each in mods/: switched on and off, in order) and texture mods (runtime/nvn/vulkan/texmods.c)
static void tab_mods(void) {
    if (ImGui::IsWindowAppearing()) mods_scan();  // (the folder as it is when the tab opens)
    opt_begin("##mods", ImGui::GetFontSize() / 34);
    opt_section("Emulator mods");
    static const char *how =
        "Mods made for the Switch emulators (Ryujinx, yuzu and its successors) or a modded Switch: game file mods from "
        "GameBanana and similar sites, and Atmosphere cheat files.\n\nTo add one, open the mods folder (below) and "
        "unpack the mod's archive into a folder of its own there. Its romfs or cheats folder can be right inside that "
        "folder, or where an archive for the Switch's SD card has it (atmosphere\\contents\\0100A3900C3E2000\\romfs); "
        "OrigamiRecomp finds it either way. Mods made for version 1.0.1 of Paper Mario: The Origami King.";
    int n = mods_count(), move_from = -1, move_to = -1;  // (a move: after the rows - the row keeps its id, and the cursor)
    if (!n) opt_action("No mods in the mods folder", "", how, false);
    for (int i = 0; i < n; i++) {
        ModInfo m;
        if (!mods_info(i, &m)) break;
        char d[2400], parts[600] = "", value[32];
        if (m.romfs[0]) {
            size_t l = strlen(parts);
            if (m.counted)
                snprintf(parts + l, sizeof parts - l, "Game files: %d - at the game's last start %d of the game's "
                         "files replaced, %d added%s.\n", m.romfs_files, m.replaced, m.added,
                         m.covered ? " (a higher mod has some of the same files: its are used)" : "");
            else snprintf(parts + l, sizeof parts - l, "Game files: %d.\n", m.romfs_files);
        }
        if (m.cheats[0]) {
            size_t l = strlen(parts);
            snprintf(parts + l, sizeof parts - l, "Cheat files: %d (switched in the Cheats tab).\n", m.cheat_files);
        }
        if (m.exefs[0]) {
            size_t l = strlen(parts);
            snprintf(parts + l, sizeof parts - l, "Code patches (.ips, .pchtxt): %d - not used: the game's code is "
                     "compiled ahead of time, from the game files as they are.\n", m.exefs_files);
        }
        snprintf(d, sizeof d, "%s\nA or click: on / off. X (PlayStation: square) or Ctrl+Up: higher; Y (triangle) or "
                 "Ctrl+Down: lower. When two mods have the same game file, the higher one's is used.\n\nChanges are "
                 "used from the game's next start (Quit tab: Quit to Start Screen, then PLAY).",
                 parts);
        snprintf(value, sizeof value, "%d.", i + 1);  // (its place in the order, then its check box)
        if (opt_check(m.name, m.on, value, d, false)) { mods_set_on(i, !m.on); settings_save(); }
        if (ImGui::IsItemFocused()) {
            // (X and Y, as key_from_pad has them: GamepadFaceUp / R3. FaceUp is also ImGui's "activate" - it switched
            // the mod: the row's while it has the cursor)
            ImGui::SetKeyOwner(ImGuiKey_GamepadFaceUp, ImGui::GetItemID());
            ImGuiIO &io = ImGui::GetIO();
            if (io.KeyCtrl)  // (Ctrl+Up / Down move the mod, not the cursor)
                for (ImGuiKey k : {ImGuiKey_UpArrow, ImGuiKey_DownArrow}) ImGui::SetKeyOwner(k, ImGui::GetItemID());
            bool up = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false) || (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_UpArrow, false));
            bool down = ImGui::IsKeyPressed(ImGuiKey_GamepadR3, false) || (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_DownArrow, false));
            int to = up ? i - 1 : down ? i + 1 : i;
            if (to != i && to >= 0 && to < n) move_from = i, move_to = to;
        }
    }
    if (move_from >= 0) { mods_move(move_from, move_to); settings_save(); }
    if (opt_button("Open the mods folder", n ? how : "Opens the mods folder, in OrigamiRecomp's folder: where mods go."))
        open_mods_folder();
    opt_section("Texture mods");
    {   // (runtime/nvn/vulkan/texmods.c)
        char d[1100];
        snprintf(d, sizeof d,
                 "Draws image files from the mods folder in place of the game's own textures: texture packs made for "
                 "Paper Mario: The Origami King. Each file is named after the texture it replaces, the way Dump textures "
                 "names them (tex_<size>_<name>), in any folders under mods. PNG, or DDS (BC1 to BC7: smaller and "
                 "faster for big packs); bigger than the original is fine. Packs for the GameCube or Wii game "
                 "(Dolphin's) don't fit Remastered's models.\n\nFrom the next start. Found: %d replacement texture%s.",
                 texmods_count(), texmods_count() == 1 ? "" : "s");
        if (opt_toggle("Texture mods", &g_settings.texture_mods, true, d)) settings_save();
        if (opt_toggle("Dump textures", &g_settings.dump_textures, false,
                       "For making texture mods: every texture the game loads, as you play, is saved to the "
                       "dump\\textures folder as a PNG named the way the mods folder wants it. Find the one you want to "
                       "change, edit it (any size), and put it in mods.\n\nEach texture is saved once; loading is "
                       "slower while this is on."))
            settings_save();
    }
    opt_end();
}

// The emulator mods' Atmosphere cheat files (runtime/hle/atmocheats.c): each cheat switched on / off; master cheats
// always on; those that can't run here, with why
static void cheat_files_section(void) {
    if (ImGui::IsWindowAppearing()) { mods_scan(); atmo_cheats_load(); }  // (the files as they are when the tab opens)
    opt_section("Cheat files");
    char how[900];
    snprintf(how, sizeof how,
             "Atmosphere cheat files - the cheats made for a modded Switch and the emulators - in an emulator mod's "
             "cheats folder (Mods tab), named %s for this game (version 1.0.1). Cheats that change memory work; "
             "those that change the game's code can't, as it's compiled ahead of time here.\n\nNew files are read "
             "when this tab opens; cheats run 12 times a second while you play.",
             atmo_cheats_file()[0] ? atmo_cheats_file() : "<build id>.txt");
    int n = atmo_cheats_count();
    if (!n) { opt_action("No cheat files in the mods", "", how, false); return; }
    for (int i = 0; i < n; i++) {
        AtmoCheat c;
        if (!atmo_cheat_info(i, &c)) break;
        char d[1500], label[480];
        snprintf(label, sizeof label, "%s", c.name);
        switch (c.kind) {
        case ATMO_HEADING:
            opt_disable_next();
            opt_action(label, "", how, false);
            continue;
        case ATMO_MASTER:
            snprintf(d, sizeof d, "From %s. A master cheat: always on, as on the Switch (the file's {...} entry).\n\n%s",
                     c.mod, how);
            opt_disable_next();
            opt_action(label, "Always", d, false);
            continue;
        case ATMO_CODE: case ATMO_UNSUPPORTED:
            snprintf(d, sizeof d, "From %s. Can't run here: %s.\n\n%s", c.mod, c.note, how);
            opt_disable_next();
            opt_action(label, "-", d, false);
            continue;
        default:
            snprintf(d, sizeof d, "From %s.\n\n%s", c.mod, how);
            if (opt_check(label, c.on, "", d, false)) { atmo_cheat_set(i, !c.on); settings_save(); }
        }
    }
}

static void tab_cheats(void) {
    if (!PRIME_OPTIONS) { tab_cheats_origami(); return; }
    opt_begin("##cheats", ImGui::GetFontSize() / 34);
    opt_section("Hints");
    {   // (settings.c g_hint_waits: the game's own, 1 s, 30 s, 1..30 min)
        static char names[N_HINT_WAITS][16];
        static const char *ptrs[N_HINT_WAITS];
        for (int i = 0; i < N_HINT_WAITS; i++) {
            int s = g_hint_waits[i];
            if (!s) snprintf(names[i], sizeof names[i], "Game's own");
            else if (s < 60) snprintf(names[i], sizeof names[i], "%d sec", s);
            else snprintf(names[i], sizeof names[i], "%d min", s / 60);
            ptrs[i] = names[i];
        }
        int hi = settings_hint_wait_index(g_settings.hint_seconds);
        if (opt_choice("Hint timer", &hi, ptrs, N_HINT_WAITS, 0,
                       "The longest the game waits before a hint first shows where to go next. On its own it waits 15 "
                       "to 40 minutes for most hints. 1 sec: as soon as the game has one for you. After it has shown, "
                       "the game's own wait before showing it again stands (30 minutes) - L3 brings it back sooner. "
                       "Hints the game shows right away still do.\n\nNeeds the game's own Hint System option on "
                       "(pause menu, Options).", false))
            g_settings.hint_seconds = g_hint_waits[hi];
    }
    opt_toggle("Hint on L3", &g_settings.hint_on_l3, true,
               "Pressing the left stick in and letting go (keyboard: H - or whatever you bind to Left stick press, "
               "Controls tab) shows the next hint now: the one the game is counting down to, or the last one again if you're still "
               "on your way. The game itself does nothing with that button.\n\nNeeds the game's own Hint System "
               "option on (pause menu, Options), and a hint the game has for you - early on, and right after you've "
               "found what the last one pointed to, there may be none.");
    opt_section("Samus");
    opt_toggle("Infinite energy", &g_settings.inf_energy, false,
               "Hits still land (the flash, the knockback) but take no energy, however hard they hit, and the energy "
               "stays full.");
    opt_toggle("Infinite missiles", &g_settings.inf_missiles, false,
               "Missiles stay full, the beam combos' too. Needs the Missile Launcher (and holds as many as you've "
               "found room for).");
    opt_toggle("Infinite power bombs", &g_settings.inf_power_bombs, false,
               "Power bombs stay full once you have them.");
    opt_section("Unlocks");
    opt_toggle("Hard difficulty", &g_settings.unlock_hard, false,  // (runtime/hle/cheats.c rt_frontend_think; #64)
               "Hard on the new-game Difficulty screen without finishing the game first. It's the game's own Hard: "
               "among other things, a hit takes about half again as much energy.\n\nUnlocked the way finishing the "
               "game does it, on the game's title menus (if you're playing: Quit tab, Quit to Start Screen, then "
               "PLAY). The game saves it, so Hard stays once this is off. Finishing on Normal afterwards doesn't "
               "unlock the Extras item a first finish brings.");
    upgrades_section();
    cheat_files_section();
    opt_end();
}

extern "C" const char *rumble_output_name(void);  // runtime/hle/rumble.c
extern "C" int audio_output_channels(int *device_ch);  // runtime/services/audio.c

static const char *channels_name(int ch) {
    switch (ch) {
    case 1: return "mono";
    case 2: return "stereo";
    case 3: return "2.1";
    case 4: return "quad";
    case 5: return "4.1";
    case 6: return "5.1";
    case 7: return "6.1";
    case 8: return "7.1";
    }
    return "unknown";
}

static void tab_audio(void) {
    opt_begin("##audio", ImGui::GetFontSize() / 34);
    opt_section("Sound");
    float pct = roundf(g_settings.volume * 100);
    if (opt_slider("Volume", &pct, 0, 200, 5, 100, "%g%%",
                   "The game's volume. 100% is the game's own level; above it, louder."))
        g_settings.volume = pct / 100.0f;
    {   // (runtime/services/audio.c out_channels / speaker_layout)
        const char *outs[SPEAKERS_COUNT] = {"Auto", "Stereo", "5.1 surround", "7.1 surround"};
        int dev, out = audio_output_channels(&dev);  // (0 on the start screen: the game's sound isn't open yet)
        char now[200] = "", desc[1000];
        if (out && dev && dev != out)
            snprintf(now, sizeof now, "\n\nPlaying now: %s, mixed to your %s output.", channels_name(out), channels_name(dev));
        else if (out)
            snprintf(now, sizeof now, "\n\nPlaying now: %s.", channels_name(out));
        snprintf(desc, sizeof desc,
                 "The game mixes its sound in 5.1 surround - front, center, rear and subwoofer - as a Switch does for a "
                 "TV or receiver with surround sound. Auto: as your sound output is set up (on Windows: Sound "
                 "settings, the output's speaker setup) - stereo on headphones and most TVs and monitors. Stereo: the "
                 "center and rear folded into the two sides. 5.1 surround: the game's six channels as they are. 7.1 "
                 "surround: the same on eight speakers, each rear channel shared by the side and back speakers (the "
                 "game has no 7.1 mix of its own).%s", now);
        opt_choice("Speakers", &g_settings.speakers, outs, SPEAKERS_COUNT, SPEAKERS_AUTO, desc);
    }
    opt_toggle("Room reverb", &g_settings.reverb, true,
               "The game's echo in caves, ruins and big rooms.");
    // (LAS Recomp's "Movie audio" - Link's Awakening's opening and ending - isn't shown; origamirecomp.ini movie_audio
    // still mutes Metroid Prime's movies, the game over one among them)
    opt_section("Controller");
    opt_toggle("Rumble", &g_settings.rumble, true, "The game's rumble on the controller (missiles, damage...).");
    float rs = roundf(g_settings.rumble_strength * 100);
    if (!g_settings.rumble) opt_disable_next();
    if (opt_slider("Rumble strength", &rs, 0, RUMBLE_STRENGTH_MAX * 100, 10, 100, "%g%%",
                   "How strongly the controller rumbles. 100% is the game's own strength (on a controller with two "
                   "motors - Xbox, DualShock - the game's gentle rumbles are boosted to be felt); up to 200%."))
        g_settings.rumble_strength = rs / 100.0f;
    const char *now = rumble_output_name();
    char hd[900];
    snprintf(hd, sizeof hd,
             "The game's own rumble, as a Switch plays it - two tones at the frequencies the game asks for, from soft "
             "taps to heavy thuds - on a controller that can play it: a Nintendo Switch Pro Controller or a single "
             "Joy-Con, or a DualSense connected by USB (its haptics, as PS5 games use them). Others - Xbox, "
             "DualShock 4, a DualSense on Bluetooth, Joy-Con pairs, Steam Input - rumble with their two motors either "
             "way. Off: two-motor rumble on every controller.\n\nYour controller now: %s.",
             now ? now : "none connected");
    if (!g_settings.rumble) opt_disable_next();
    opt_toggle("HD rumble", &g_settings.hd_rumble, true, hd);
    opt_end();
}

// Quit: back to the start screen (the game reboots to it - OrigamiRecomp's own since 2026-10-23; e12a7f6 had a
// "Restart Game" here while it was still LAS Recomp's) or out to the desktop. Each asks first (progress since the
// last save is lost); B / Esc or Cancel backs out.
extern "C" void rt_request_reboot(int kind);  // runtime/main.c (RT_REBOOT_TITLE = 2: the start screen)

// Quit tab, "Save sync" (runtime/save_sync.c; nothing of it unless it's on - user/save_server.json): the save server's
// latest answer; when this device's save and the server's both changed, which to keep (each asks first, as Quit does).
// The game has its save by now: the server's replaces it at the next start.
static void sync_rows(void) {
    RecompSavesStatus st;
    recomp_saves_status(&st);
    static int ask;  // 1: keep this device's save?  2: use the server's?
    if (st.phase != RECOMP_SAVES_CONFLICT ||
        (ask && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))))
        ask = 0;
    if (st.phase == RECOMP_SAVES_OFF) return;
    opt_section("Save sync");
    if (st.phase != RECOMP_SAVES_CONFLICT) {
        static const char *const word[] = {"", "Asking...", "Synced", "Uploading...", "Downloading...", "", "Not reachable",
                                           "Failed"};
        bool down = (st.phase == RECOMP_SAVES_OFFLINE || st.phase == RECOMP_SAVES_FAILED) && recomp_saves_active();
        char d[400];
        snprintf(d, sizeof d, "%s%s", st.text, down ? "\n\nA / click: ask the server again." : "");
        if (opt_action(down ? "Try again" : "Save server", word[st.phase & 7], d) && down) recomp_saves_retry();
        return;
    }
    char here[400], there[500];
    snprintf(here, sizeof here, "%s\n\nThis device's save was last changed %s.", st.text,
             st.local_when[0] ? st.local_when : "at an unknown time");
    snprintf(there, sizeof there, "%s\n\nThe server's newest save is from %s, %s%s%s.", st.text,
             st.server_device[0] ? st.server_device : "another device", st.server_when, st.server_note[0] ? ", in " : "",
             st.server_note);
    opt_action("This device's save", st.local_when, here);
    opt_action("The server's save", st.server_device, there);
    const char *keep_d = "This device's save goes up to the server; your other devices get it at their next start. The "
                         "server keeps the other save in its history.";
    const char *use_d = "The server's save replaces this device's at the next start (Quit to Start Screen, or start "
                        "OrigamiRecomp again); this device's is kept as a copy in user/save-sync/backups. Until then, "
                        "nothing goes up to the server.";
    if (!ask) {
        if (opt_action("Keep this device's save", "", keep_d)) ask = 1;
        if (opt_action("Use the server's save", "", use_d)) ask = 2;
    } else {
        if (opt_action(ask == 1 ? "Yes, keep this device's save" : "Yes, use the server's save", "", ask == 1 ? keep_d : use_d)) {
            if (ask == 1) recomp_saves_keep_local();
            else recomp_saves_use_server();
            ask = 0;
        }
        if (opt_action("Cancel", "", "Decides later: nothing goes up to the server until you choose.")) ask = 0;
    }
}

static void tab_quit(float scale, bool in_game) {
    static int ask;  // 0: the two choices; 1: start screen?; 2: desktop?
    if (ask && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        ask = 0;
    const char *lost = in_game ? "\n\nProgress since your last save is lost." : "";
    char d1[200], d2[200];
    snprintf(d1, sizeof d1, "Leaves the game for the OrigamiRecomp start screen (PLAY starts it again).%s", lost);
    snprintf(d2, sizeof d2, "Closes OrigamiRecomp.%s", lost);
    opt_begin("##quit", scale);
    opt_section("Quit");
    if (!ask) {
        if (!in_game) opt_disable_next();  // (already on it)
        if (opt_action("Quit to Start Screen", "", in_game ? d1 : "You're on the start screen.")) ask = 1;
        if (opt_action("Quit to Desktop", "", d2)) ask = 2;
    } else {
        if (opt_action(ask == 1 ? "Yes, quit to Start Screen" : "Yes, quit to Desktop", "", ask == 1 ? d1 : d2)) {
            settings_save();
            if (ask == 1) {
                rt_request_reboot(2);
                set_open(false);
            } else {
                SDL_Event q = {};
                q.type = SDL_EVENT_QUIT;
                SDL_PushEvent(&q);
            }
            ask = 0;
        }
        if (opt_action("Cancel", "", "Stays where you are.")) ask = 0;
    }
    sync_rows();
    opt_end();
}

// (LAS Recomp's Movement - "D-pad moves Link" would take Metroid Prime's visor / beam d-pad - and Button prompts -
// its glyph sheets - aren't shown)
// Controls tab, "Wii Remote" (runtime/hle/wiimote.c): status, the IR camera's view, the pointer's calibration
static void wiimote_section(void) {
    float k = ImGui::GetFontSize() / 34;
    WiimoteState w;
    wiimote_state(&w);
    bool on = g_settings.wiimote;
    if (ImGui::Checkbox("Use a Wii Remote", &on)) { g_settings.wiimote = on; settings_save(); }
    ImGui::SameLine(0, 30 * k);
    if (!on) ImGui::TextDisabled("off");
    else if (!w.connected) ImGui::TextColored(theme::text_dim, "Looking for one...");
    else ImGui::TextColored(theme::accent, "%s: battery %.0f%%%s", w.name, w.battery, w.nunchuk ? ", Nunchuk" : ", no Nunchuk");
    if (!on || !w.connected) {
        hint("Mayflash DolphinBar: set it to mode 4 (its mode button until light 4), plug it in, press its sync button "
             "and the remote's red sync button (under the battery cover). A remote paired with the PC's own Bluetooth "
             "works too. The game finds it within a few seconds.");
        return;
    }
    // the camera's view (1024 x 768) with its dots, the screen as the pointer's area sees it, and the pointer
    float bw = fminf(ImGui::GetContentRegionAvail().x * 0.55f, 480 * k), bh = bw * 0.75f;
    ImVec2 o = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(o, ImVec2(o.x + bw, o.y + bh), IM_COL32(8, 12, 20, 255), 6 * k);
    dl->AddRect(o, ImVec2(o.x + bw, o.y + bh), theme::u32(theme::text_dim), 6 * k);
    for (int i = 0; i < 4; i++)  // (the camera's image mirrored sideways, as the pointer reads it: wiimote.c pointer_raw)
        if (w.dots[i].valid)
            dl->AddCircleFilled(ImVec2(o.x + bw * (1 - w.dots[i].x / 1024.0f), o.y + bh * (w.dots[i].y / 768.0f)),
                                6 * k, IM_COL32(255, 255, 255, 255));
    float area = g_settings.wiimote_area, mx = g_settings.wiimote_mid[0], my = g_settings.wiimote_mid[1];
    ImVec2 c(o.x + bw * 0.5f, o.y + bh * 0.5f);
    ImVec2 sa(c.x + (mx - area) * bw * 0.5f, c.y - (my + area) * bh * 0.5f), sb(c.x + (mx + area) * bw * 0.5f, c.y - (my - area) * bh * 0.5f);
    dl->AddRect(sa, sb, theme::u32(theme::heading), 0, 0, 2 * k);  // (the screen within the camera's view)
    if (w.pointer_valid) {
        ImVec2 p(c.x + (mx + w.pointer[0] * area) * bw * 0.5f, c.y - (my + w.pointer[1] * area) * bh * 0.5f);
        dl->AddLine(ImVec2(p.x - 10 * k, p.y), ImVec2(p.x + 10 * k, p.y), theme::u32(theme::accent), 3 * k);
        dl->AddLine(ImVec2(p.x, p.y - 10 * k), ImVec2(p.x, p.y + 10 * k), theme::u32(theme::accent), 3 * k);
    }
    ImGui::Dummy(ImVec2(bw, bh));
    ImGui::SameLine(0, 24 * k);
    ImGui::BeginGroup();
    ImGui::TextUnformatted(w.pointer_valid ? "Sensor bar: seen" : "Sensor bar: not seen");
    if (w.pointer_valid) ImGui::Text("Pointer: %+.2f, %+.2f", w.pointer[0], w.pointer[1]);
    static uint64_t calibrate_at;  // (a countdown: click, then point at the screen's middle)
    uint64_t now = SDL_GetTicks();
    if (calibrate_at && now >= calibrate_at) {
        calibrate_at = 0;
        if (wiimote_calibrate_middle()) settings_save();
    }
    if (calibrate_at) ImGui::Text("Point at the middle of the screen... %llu", (unsigned long long)((calibrate_at - now) / 1000 + 1));
    else if (ImGui::Button("Center the pointer")) calibrate_at = now + 3000;
    float a = g_settings.wiimote_area;
    ImGui::SetNextItemWidth(220 * k);
    if (ImGui::SliderFloat("Pointer area", &a, 0.2f, 1.0f, "%.2f")) g_settings.wiimote_area = a;
    if (ImGui::IsItemDeactivatedAfterEdit()) settings_save();
    float sm = g_settings.wiimote_smooth;
    ImGui::SetNextItemWidth(220 * k);
    if (ImGui::SliderFloat("Smoothing", &sm, 0.0f, 0.9f, "%.2f")) g_settings.wiimote_smooth = sm;
    if (ImGui::IsItemDeactivatedAfterEdit()) settings_save();
    ImGui::EndGroup();
    hint("Aiming uses the game's own Pointer controls: pause, Options -> Controls -> Control Scheme -> Pointer (it "
         "asks to calibrate: lay the remote down for a moment). Laid out like Metroid Prime: Trilogy: A shoots, B "
         "jumps, Z locks on, C morphs, + fires a missile, the d-pad picks visors, hold - and push the stick to pick "
         "a beam, 2 the map, 1 the pause menu, the Nunchuk's stick moves. Center the pointer once (it remembers): point at the middle of "
         "your screen and press Home - or click the button, then point there. A smaller area needs less movement to "
         "reach the screen's edges; the game's own Aim Sensitivity sets how fast the view turns.");
}

// The controller's sticks: each one's dead zone (runtime/hle/input.c dead_zone), with a picture of where the stick is
// - full tilt the ring, the dead zone the shaded middle, the dot lit once it's past it.
extern "C" bool input_raw_sticks(float out[4]);
static void sticks_section(void) {
    float k = ImGui::GetFontSize() / 34;
    float raw[4];
    bool have = input_raw_sticks(raw);
    static const char *const names[2] = {"Left stick dead zone", "Right stick dead zone"};
    ImDrawList *dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < 2; i++) {
        if (i) ImGui::SameLine(0, 48 * k);
        ImGui::BeginGroup();
        float r = 52 * k, dz = g_settings.deadzone[i];
        ImVec2 o = ImGui::GetCursorScreenPos(), c(o.x + r, o.y + r);
        dl->AddCircleFilled(c, r, IM_COL32(26, 8, 8, 255));
        dl->AddCircle(c, r, theme::u32(theme::text_dim), 0, 1.5f * k);
        if (dz > 0) dl->AddCircleFilled(c, fmaxf(r * dz, 2 * k), IM_COL32(112, 72, 40, 255));
        if (i == 0 && g_settings.straight_deg > 0) {  // (the straight-ahead wedges: up and down)
            float a = g_settings.straight_deg * 3.14159265f / 180;
            for (int s = -1; s <= 1; s += 2)
                dl->AddTriangleFilled(c, ImVec2(c.x - r * sinf(a), c.y + s * r * cosf(a)),
                                      ImVec2(c.x + r * sinf(a), c.y + s * r * cosf(a)), IM_COL32(92, 56, 34, 255));
        }
        float m = 0;
        if (have) {
            float x = raw[2 * i], y = raw[2 * i + 1];
            m = sqrtf(x * x + y * y);
            float s = m > 1 ? 1 / m : 1;  // (a square stick's corners: drawn on the ring)
            dl->AddCircleFilled(ImVec2(c.x + x * s * r, c.y - y * s * r), 5 * k,
                                m > dz ? theme::u32(theme::accent) : theme::u32(theme::text_dim));
        }
        ImGui::Dummy(ImVec2(2 * r, 2 * r));
        ImGui::SameLine(0, 16 * k);
        ImGui::BeginGroup();
        ImGui::TextUnformatted(names[i]);
        float pct = roundf(dz * 100);
        char id[16];
        snprintf(id, sizeof id, "##dz%d", i);
        ImGui::SetNextItemWidth(220 * k);
        if (ImGui::SliderFloat(id, &pct, 0, DEADZONE_MAX * 100, "%.0f%%")) g_settings.deadzone[i] = roundf(pct) / 100;
        if (ImGui::IsItemDeactivatedAfterEdit()) settings_save();
        if (have) ImGui::TextColored(theme::text_dim, "Stick at %.0f%%", fminf(m, 1) * 100);
        else ImGui::TextColored(theme::text_dim, "No controller");
        ImGui::EndGroup();
        ImGui::EndGroup();
    }
    hint("A stick inside its dead zone counts as let go: one that rests a little off its middle - most do - no longer "
         "walks Mario or moves the camera. Past it the stick counts up from zero, so full tilt is still full. 5% to "
         "start with; raise it if the dot stays lit with the stick let go, lower it if small moves are lost.");
    {   // (runtime/hle/input.c straight_snap)
        ImGui::TextUnformatted("Left stick straight ahead");
        float deg = (float)g_settings.straight_deg;
        ImGui::SetNextItemWidth(220 * k);
        if (ImGui::SliderFloat("##straight", &deg, 0, STRAIGHT_MAX, deg < 0.5f ? "Off" : "%.0f degrees"))
            g_settings.straight_deg = (int)lroundf(deg);
        if (ImGui::IsItemDeactivatedAfterEdit()) settings_save();
        hint("The left stick pushed within this angle of straight forward or back counts as dead straight (the wedges "
             "in its picture): a stick in a round gate is rarely pushed exactly straight, so Mario drifts off the line "
             "he's walking. 8 to 10 degrees is about a GameCube stick's notch. Off: the stick as it is.");
    }
}

// Report a bug (runtime/report.c): the Bug report form's questions, the log to send with it, and sending it to the
// project's GitHub Issues under the player's own GitHub account - the log always goes with it (no log, no report).
// The same page on the start screen's Settings and in the game (where this run's log is the one by default).
static std::string when_text(int64_t t) {  // "Nov 21, 18:23"
    time_t tt = (time_t)t;
    struct tm *lt = localtime(&tt);
    char b[64] = "";
    if (lt) strftime(b, sizeof b, "%b %d, %H:%M", lt);
    return b;
}

static void open_file(const char *path) {  // (its own program: a text editor for a log, the file manager for a folder)
    char url[1200];
    snprintf(url, sizeof url, "file://%s%s", path[0] == '/' ? "" : "/", path);
    for (char *c = url; *c; c++) if (*c == '\\') *c = '/';
    SDL_OpenURL(url);
}

static void tab_report(bool in_game) {
    static ReportForm f;  // (kept while OrigamiRecomp runs: closing the menu doesn't lose what was typed)
    static bool own_copy, log_ok, setup_filled, shot_test = getenv("LARECOMP_REPORT_TEST") != NULL;
    static int log_sel = -1, was_state = -1;
    if (!setup_filled) {
        report_setup_text(f.setup, sizeof f.setup);
        setup_filled = true;
        if (shot_test) {  // (test: a page filled in, for a screenshot)
            snprintf(f.title, sizeof f.title, "The ladder never comes down on Overlook Tower 3F at 60 fps");
            snprintf(f.what, sizeof f.what, "After hammering the switch the ladder stayed half lowered, so I couldn't go up.");
            snprintf(f.where, sizeof f.where, "Overlook Tower 3F, the ladder switch on the terrace. Every time at 60 fps, not at 30.");
        }
    }
    ReportState rs;
    report_state(&rs);
    ReportLog logs[REPORT_MAX_LOGS];
    int nlogs = report_logs(logs);
    if (log_sel < 0 || log_sel >= nlogs) {  // (in the game: this session's; on the start screen: the session before)
        log_sel = 0;
        if (!in_game)
            for (int i = 0; i < nlogs; i++)
                if (!logs[i].this_run) { log_sel = i; break; }
    }
    // the code shown: GitHub's page opens; on the start screen the code goes on the clipboard too, to paste there (SDL's
    // clipboard is the main thread's: the in-game menu is drawn on the render thread)
    static bool clipped;
    if (rs.state == REP_AUTHORIZE && was_state != REP_AUTHORIZE) {
        clipped = !in_game && SDL_SetClipboardText(rs.user_code);
        SDL_OpenURL(rs.verify_url);
    }
    was_state = rs.state;
    float scale = ImGui::GetFontSize() / 34;  // (as the other option-row pages)

    opt_begin("##report", scale);
    opt_section("Your report");
    auto text_row = [&](const char *label, char *buf, size_t cap, const char *desc) {
        std::string d = desc;
        if (buf[0]) d += std::string("\n\nNow: ") + buf;
        opt_text(label, buf, cap, "Not filled in", d.c_str());
    };
    text_row("Title", f.title, sizeof f.title, "The issue's title: a few words on what went wrong, e.g. \"Freeze when the "
             "battle ring opens\". One problem per report, please.");
    text_row("What happened", f.what, sizeof f.what, "What you saw or heard, and what you expected instead.");
    text_row("Where and how", f.where, sizeof f.where, "Where, and how to make it happen: the area (the banner names it when you "
             "enter) or the menu, battle, cutscene or start screen, and the moment. Does it happen every time? The steps to get there help a lot.");
    text_row("Your setup", f.setup, sizeof f.setup, "Filled in from what OrigamiRecomp knows: your controller, whether you "
             "started it from Steam, your display, the frame rate, HDR, the upscaler, mods and your graphics card. Add your "
             "CPU, the aspect ratio you play at, or anything else that may matter.");

    opt_section("The log");
    for (int i = 0; i < nlogs; i++) {
        char label[160], desc[600];
        long long kb = (logs[i].size + 1023) / 1024;  // (a few bytes: 1 KB, not 0)
        if (logs[i].this_run)
            snprintf(label, sizeof label, "This session's log  (%lld KB)", kb);
        else
            snprintf(label, sizeof label, "Session of %s  (%lld KB)",
                     logs[i].started[0] ? logs[i].started : when_text(logs[i].modified).c_str(), kb);
        std::string which = logs[i].this_run ? "the log of the session you're in now"
                                             : "last written " + when_text(logs[i].modified);
        snprintf(desc, sizeof desc, "%s - %s. Send the log of the session where the problem happened: every start of "
                 "OrigamiRecomp writes a new log, named by the date and time it started, and the newest 10 are kept - "
                 "after a crash or a freeze, pick the session it happened in. It's sent along with the report, always, "
                 "with your home folder written as ~ in it.", logs[i].name, which.c_str());
        if (opt_radio(label, log_sel == i, desc)) log_sel = i;
    }
    if (!nlogs) {
        opt_disable_next();
        opt_action("No log found", "", "OrigamiRecomp writes no log file in this run (it was started from a terminal, or "
                   "with what it prints sent elsewhere), and there's none from an earlier run. A report can't be sent "
                   "without one: start OrigamiRecomp the usual way, make the problem happen, then report it.");
    } else if (opt_action("Open the log", "", "Opens the chosen log, so you can see what's sent.")) {
        open_file(logs[log_sel].path);
    }

    opt_section("Before you send it");
    if (opt_check("My own copy of the game, v1.0.1", own_copy, "", "I set OrigamiRecomp up from my own copy of Paper "
                  "Mario: The Origami King with its version 1.0.1 update."))
        own_copy = !own_copy;
    if (opt_check("The log is from the problem's session", log_ok, "", "The log chosen above is from the play session "
                  "where the problem happened, not from a later start of OrigamiRecomp."))
        log_ok = !log_ok;
    if (opt_check("I looked at the open issues", f.checked_issues, "", "This problem isn't on the open issues yet "
                  "(See the open issues, below, opens them in your browser). If it is, add to that one on GitHub instead."))
        f.checked_issues = !f.checked_issues;
    if (opt_action("See the open issues", "", "Opens the project's issues on GitHub in your browser.")) {
        char url[200];
        snprintf(url, sizeof url, "https://github.com/%s/issues", report_repo());
        SDL_OpenURL(url);
    }

    opt_section("Send it to GitHub");
    bool ready = f.title[0] && f.what[0] && f.where[0] && nlogs && own_copy && log_ok;
    std::string missing;
    if (!f.title[0]) missing += "\n- the title";
    if (!f.what[0]) missing += "\n- what happened";
    if (!f.where[0]) missing += "\n- where and how";
    if (!nlogs) missing += "\n- a log";
    if (!own_copy) missing += "\n- the own-copy check";
    if (!log_ok) missing += "\n- the log check";
    static const char *const sign_desc = "The report goes on the project's GitHub Issues under your own GitHub account, "
        "so GitHub tells you when someone replies, and you can add screenshots or a video to it. Signing in shows a code: "
        "OrigamiRecomp opens github.com/login/device in your browser (or open it on your phone) - enter the code there and "
        "authorize OrigamiRecomp. No GitHub account? Making one is free. The sign-in is kept only until OrigamiRecomp closes.";
    if (!report_available()) {
        opt_disable_next();
        opt_action("Sign in with GitHub", "", "Sending from here isn't set up in this build. Use the form on GitHub, "
                   "below: it opens in your browser with your answers filled in, and the log's folder opens beside it, "
                   "to drag the log into the form.");
    } else if (rs.state == REP_SIGNED_OUT) {
        if (opt_action("Sign in with GitHub", "", sign_desc)) report_sign_in();
    } else if (rs.state == REP_CODE) {
        opt_disable_next();
        opt_action("Signing in", "...", "Asking GitHub for a sign-in code.");
        if (opt_action("Cancel sign-in", "", "Stops signing in.")) report_sign_in_cancel();
    } else if (rs.state == REP_AUTHORIZE) {
        char desc[700];
        long left = (long)(rs.code_expires - time(NULL));
        snprintf(desc, sizeof desc, "Go to %s (in your browser, or on your phone), enter this code and authorize "
                 "OrigamiRecomp.%s It works for %ld more minutes. Select this to open the page again.", rs.verify_url,
                 clipped ? " The code is on the clipboard too." : "", left > 0 ? (left + 59) / 60 : 0);
        if (opt_action("Enter this code on GitHub", rs.user_code, desc)) SDL_OpenURL(rs.verify_url);
        if (opt_action("Cancel sign-in", "", "Stops signing in.")) report_sign_in_cancel();
    } else if (rs.state == REP_SIGNED_IN) {
        std::string d = "Sends the report to the project's GitHub Issues, with the log chosen above: first the log (a "
                        "secret gist on your GitHub account, which the report links), then the report.";
        if (!ready) d = "Fill these in first:" + missing, opt_disable_next();
        if (opt_action("Send the report", "", d.c_str()) && ready && nlogs) {
            snprintf(f.log_path, sizeof f.log_path, "%s", logs[log_sel].path);
            if (logs[log_sel].this_run)
                snprintf(f.log_label, sizeof f.log_label, "the log of the session it was sent from");
            else
                snprintf(f.log_label, sizeof f.log_label, "the log of the session started %s",
                         logs[log_sel].started[0] ? logs[log_sel].started : "earlier");
            report_send(&f);
        }
        if (opt_action("Sign out", rs.login[0] ? rs.login : "", "Forgets the GitHub sign-in now (it's forgotten anyway "
                       "when OrigamiRecomp closes)."))
            report_sign_out();
    } else if (rs.state == REP_SENDING) {
        opt_disable_next();
        opt_action(rs.step[0] ? rs.step : "Sending...", "", "Sending the log, then the report.");
    } else if (rs.state == REP_SENT) {
        char label[64];
        snprintf(label, sizeof label, "Open issue #%d", rs.issue_number);
        if (opt_action(label, "", "Sent. Opens your report on GitHub: add screenshots or a short video there (drag them "
                       "into a comment), and GitHub tells you when someone replies.") && rs.issue_url[0])
            SDL_OpenURL(rs.issue_url);
        if (opt_action("Write another report", "", "Clears the page for a new report (the setup stays).")) {
            f.title[0] = f.what[0] = f.where[0] = 0;
            f.checked_issues = false, own_copy = log_ok = false;
            report_sent_done();
        }
    }
    if (rs.state != REP_SENT && rs.state != REP_SENDING &&
        opt_action("Use the form on GitHub instead", "", "Opens the Bug report form in your browser with your answers "
                   "filled in, and the log's folder beside it: drag the log into the form's Log box, then submit it there. "
                   "The form needs a GitHub account too.")) {
        char url[8192];
        report_form_url(&f, url, sizeof url);
        SDL_OpenURL(url);
        if (nlogs) {  // (its folder)
            std::string dir = logs[log_sel].path;
            size_t cut = dir.find_last_of("/\\");
            if (cut != std::string::npos) open_file(dir.substr(0, cut).c_str());
        }
    }
    if (rs.state == REP_SENT) {
        ImGui::Dummy(ImVec2(0, 10 * scale));
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(theme::good, "Sent: issue #%d, with the log. Thank you!", rs.issue_number);
        ImGui::PopTextWrapPos();
    } else if (rs.error[0]) {
        ImGui::Dummy(ImVec2(0, 10 * scale));
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(theme::bad, "%s", rs.error);
        ImGui::PopTextWrapPos();
    }
    opt_end();
}

// ---- the Motion tab's pictures of the game's own menu, drawn: shapes and colors after its pause menu, the words from the
// player's own game files (msg/<language>/ui.msbt, in the game's language) - nothing of the game's art shipped or copied
struct MotionWords {
    std::string page[6], menu, help, ask, locked, motion, rumble, bright, helprow, on, off, desc;
    bool from_game = false;
};

// Texts of an MSBT file by label (LBL1's names -> TXT2's UTF-16), as UTF-8: its tags (0x0E group type size params,
// 0x0F group type) and button glyphs (private use) left out, full-width forms as ASCII. out[i] for labels[i]; false:
// not read.
static bool msbt_read(const char *path, const char *const *labels, int n, std::string *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    std::vector<uint8_t> b;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    bool ok = sz > 0x20 && sz < (8 << 20);
    if (ok) b.resize((size_t)sz), ok = fread(b.data(), 1, (size_t)sz, f) == (size_t)sz;
    fclose(f);
    if (!ok || memcmp(b.data(), "MsgStdBn", 8)) return false;
    auto u16 = [&](size_t o) { return o + 2 <= b.size() ? (uint32_t)(b[o] | b[o + 1] << 8) : 0u; };
    auto u32 = [&](size_t o) {
        return o + 4 <= b.size() ? (uint32_t)b[o] | (uint32_t)b[o + 1] << 8 | (uint32_t)b[o + 2] << 16 | (uint32_t)b[o + 3] << 24 : 0u;
    };
    size_t lbl = 0, txt = 0, txt_end = 0;
    for (size_t o = 0x20, i = 0, nsec = u16(0xE); i < nsec && o + 0x10 <= b.size(); i++) {
        uint32_t size = u32(o + 4);
        if (!memcmp(&b[o], "LBL1", 4)) lbl = o + 0x10;
        if (!memcmp(&b[o], "TXT2", 4)) txt = o + 0x10, txt_end = o + 0x10 + size;
        o = (o + 0x10 + size + 15) & ~(size_t)15;
    }
    if (!lbl || !txt || txt_end > b.size()) return false;
    uint32_t ntxt = u32(txt);
    int found = 0;
    for (uint32_t k = 0, nb = u32(lbl); k < nb && k < 4096; k++) {
        size_t p = lbl + u32(lbl + 8 + k * 8);
        for (uint32_t j = 0, cnt = u32(lbl + 4 + k * 8); j < cnt && p < b.size(); j++) {
            uint32_t len = b[p];
            if (p + 1 + len + 4 > b.size()) break;
            std::string name((const char *)&b[p + 1], len);
            uint32_t idx = u32(p + 1 + len);
            p += 1 + len + 4;
            for (int w = 0; w < n; w++) {
                if (name != labels[w] || idx >= ntxt) continue;
                size_t s = txt + u32(txt + 4 + idx * 4), e = idx + 1 < ntxt ? txt + u32(txt + 8 + idx * 4) : txt_end;
                std::string t;
                for (size_t q = s; q + 1 < e && q + 1 < b.size();) {
                    uint32_t c = u16(q);
                    q += 2;
                    if (c == 0) break;
                    if (c == 0x0E) { q += 6 + u16(q + 4); continue; }  // (a tag: group, type, its parameters' size)
                    if (c == 0x0F) { q += 4; continue; }                // (a tag's end: group, type)
                    if (c >= 0xFF01 && c <= 0xFF5E) c -= 0xFEE0;        // (full-width ？ -> ?)
                    if ((c >= 0xD800 && c < 0xF900) || c == 0xFFFF || (c < 0x20 && c != '\n')) continue;
                    if (c < 0x80) t += (char)c;
                    else if (c < 0x800) t += (char)(0xC0 | c >> 6), t += (char)(0x80 | (c & 0x3F));
                    else t += (char)(0xE0 | c >> 12), t += (char)(0x80 | ((c >> 6) & 0x3F)), t += (char)(0x80 | (c & 0x3F));
                }
                size_t a = t.find_first_not_of(" \n"), z = t.find_last_not_of(" \n");
                out[w] = a == std::string::npos ? "" : t.substr(a, z - a + 1);
                found++;
            }
        }
    }
    return found > 0;
}

// The words, in the game's text language (as the game picks its folder from the language it's told: settings.c);
// Japanese, Korean and Chinese in English (the menus' font has none of their letters), English too until the game files
// are set up (read again every few seconds until then)
static const MotionWords &motion_words(void) {
    static MotionWords w;
    static std::string loaded;
    static double tried;
    static const struct { const char *code, *dir; } dirs[] = {{"es", "EU_Spanish"}, {"fr", "EU_French"},
        {"de", "EU_German"}, {"it", "EU_Italian"}, {"nl", "EU_Dutch"}};
    const char *dir = "US_English_Final", *code = settings_language();
    for (auto &d : dirs) if (!strcmp(code, d.code)) dir = d.dir;
    double now = SDL_GetTicks() / 1000.0;
    if (loaded == dir && (w.from_game || now - tried < 3)) return w;
    loaded = dir, tried = now;
    static const char *const labels[] = {"Hud_Menu_Status", "Hud_Menu_Book", "Hud_Menu_Equip", "Hud_Menu_Amulet",
        "Hud_Menu_Item", "Hud_Menu_KeyItem", "Hud_Guide_Menu", "Hud_Guide_Help", "Hud_Guide_Hint", "Menu_Option_Disable",
        "Menu_Option_07", "Menu_Option_08", "Menu_Option_04", "Menu_Option_05", "Menu_Option_On", "Menu_Option_Off",
        "Menu_OptionHelp_07"};
    static const char *const english[] = {"Info", "Map", "Weapons", "Accessories", "Items", "Useful Items", "Menu",
        "Help", "Ask Olivia", "? ? ? ?", "Motion Controls", "Rumble Settings", "Brightness Settings", "Help", "On", "Off",
        "Choose whether to\nuse button controls\nor motion controls."};
    const int n = (int)(sizeof labels / sizeof *labels);
    std::string got[sizeof labels / sizeof *labels];
    char path[1200];
    snprintf(path, sizeof path, "%s/msg/%s/ui.msbt", g_romfs_dir ? g_romfs_dir : "extracted/romfs", dir);
    w.from_game = msbt_read(path, labels, n, got);
    std::string *dst[] = {&w.page[0], &w.page[1], &w.page[2], &w.page[3], &w.page[4], &w.page[5], &w.menu, &w.help,
                          &w.ask, &w.locked, &w.motion, &w.rumble, &w.bright, &w.helprow, &w.on, &w.off, &w.desc};
    for (int i = 0; i < n; i++) *dst[i] = got[i].empty() ? english[i] : got[i];
    return w;
}

// (the pause menu's colors, from the game: its rows, the selected row's red corners, the On / Off switch, the page bar)
static const ImU32 kMenuRow = IM_COL32(88, 87, 120, 255), kMenuRed = IM_COL32(231, 22, 38, 255),
                   kMenuArrow = IM_COL32(206, 38, 7, 255), kMenuOn = IM_COL32(133, 236, 18, 255),
                   kMenuOffPill = IM_COL32(170, 175, 148, 255), kMenuBar = IM_COL32(105, 99, 138, 255),
                   kMenuInk = IM_COL32(58, 56, 52, 255), kPromptBar = IM_COL32(80, 72, 53, 235);

// A picture's place on the page (w x h, below the text so far, indented a little) and its frame; the caller draws in it
static void motion_pic_begin(float w, float h, float u, ImVec2 *a, ImVec2 *b, bool checker) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 30 * u);
    float avail = ImGui::GetContentRegionAvail().x;
    if (w > avail) w = avail;
    *a = ImGui::GetCursorScreenPos(), *b = ImVec2(a->x + w, a->y + h);
    ImGui::Dummy(ImVec2(w, h + 6 * u));
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(*a, *b, true);
    if (checker) {  // (the pause menu's backdrop: a light checker)
        float cell = 44 * u;
        for (int y = 0; a->y + y * cell < b->y; y++)
            for (int x = 0; a->x + x * cell < b->x; x++)
                dl->AddRectFilled(ImVec2(a->x + x * cell, a->y + y * cell), ImVec2(a->x + (x + 1) * cell, a->y + (y + 1) * cell),
                                  (x + y) & 1 ? IM_COL32(197, 201, 196, 255) : IM_COL32(183, 189, 185, 255));
    }
}
static void motion_pic_end(ImVec2 a, ImVec2 b, float u) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->PopClipRect();
    dl->AddRect(a, b, theme::u32(theme::mp_line, 0.8f), 6 * u, 0, 1.5f * u);
}

// a text centered on (x, y)
static void pic_text(ImDrawList *dl, float size, float x, float y, ImU32 col, const char *t) {
    ImVec2 s = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0, t);
    dl->AddText(ImGui::GetFont(), size, ImVec2(x - s.x * 0.5f, y - s.y * 0.5f), col, t);
}

// the menu button's mark: + (a Switch controller), three lines (Menu on Xbox, Options on PlayStation, Start)
static void pic_menu_mark(ImDrawList *dl, ImVec2 c, float r, int fam, ImU32 col, float u) {
    if (fam == 0) {
        dl->AddLine(ImVec2(c.x - r * 0.5f, c.y), ImVec2(c.x + r * 0.5f, c.y), col, 2.2f * u);
        dl->AddLine(ImVec2(c.x, c.y - r * 0.5f), ImVec2(c.x, c.y + r * 0.5f), col, 2.2f * u);
    } else {
        for (int i = -1; i <= 1; i++)
            dl->AddLine(ImVec2(c.x - r * 0.45f, c.y + i * r * 0.32f), ImVec2(c.x + r * 0.45f, c.y + i * r * 0.32f), col, 1.8f * u);
    }
}

// the gear: the menu's last page
static void pic_gear(ImDrawList *dl, ImVec2 c, float r, ImU32 col, ImU32 hole) {
    for (int i = 0; i < 8; i++) {
        float t = i * 3.14159265f / 4, ca = cosf(t), sa = sinf(t), w = r * 0.28f;
        ImVec2 p0(c.x + ca * r * 0.7f - sa * w, c.y + sa * r * 0.7f + ca * w), p1(c.x + ca * r * 0.7f + sa * w, c.y + sa * r * 0.7f - ca * w);
        ImVec2 p2(c.x + ca * r * 1.25f + sa * w, c.y + sa * r * 1.25f - ca * w), p3(c.x + ca * r * 1.25f - sa * w, c.y + sa * r * 1.25f + ca * w);
        dl->AddQuadFilled(p0, p1, p2, p3, col);
    }
    dl->AddCircleFilled(c, r, col);
    dl->AddCircleFilled(c, r * 0.42f, hole);
}

// 1: in play, the field's button guide (lower left) - Menu picked out
static void motion_pic_field(const MotionWords &w, float u, int fam) {
    ImVec2 a, b;
    motion_pic_begin(380 * u, 170 * u, u, &a, &b, false);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilledMultiColor(a, b, IM_COL32(150, 204, 236, 255), IM_COL32(150, 204, 236, 255), IM_COL32(118, 186, 104, 255),
                                IM_COL32(118, 186, 104, 255));
    float fs = ImGui::GetFontSize() * 0.85f, h = 34 * u, gap = 9 * u, x0 = a.x + 14 * u, bw = 230 * u;
    const std::string *names[] = {&w.help, &w.menu, &w.ask};
    for (int i = 0; i < 3; i++) {
        float y = b.y - (3 - i) * (h + gap) - 4 * u;
        ImVec2 p(x0, y), q(x0 + bw, y + h);
        dl->AddRectFilled(p, q, kPromptBar, 4 * u);
        ImVec2 c(x0 + 20 * u, y + h * 0.5f);
        dl->AddCircleFilled(c, 12 * u, IM_COL32(225, 222, 218, 255));
        if (i == 1) pic_menu_mark(dl, c, 12 * u, fam, kPromptBar, u);
        dl->AddText(ImGui::GetFont(), fs, ImVec2(x0 + 40 * u, y + (h - fs) * 0.5f), IM_COL32(255, 255, 255, i == 1 ? 255 : 170),
                    names[i]->c_str());
        if (i == 1) {  // (picked out: a red outline and a pointer)
            dl->AddRect(ImVec2(p.x - 3 * u, p.y - 3 * u), ImVec2(q.x + 3 * u, q.y + 3 * u), kMenuRed, 6 * u, 0, 3 * u);
            float tx = q.x + 14 * u, ty = y + h * 0.5f;
            dl->AddTriangleFilled(ImVec2(tx, ty), ImVec2(tx + 18 * u, ty - 11 * u), ImVec2(tx + 18 * u, ty + 11 * u), kMenuRed);
        }
    }
    motion_pic_end(a, b, u);
}

// 2: the menu's page bar - R to the last page, the gear
static void motion_pic_pages(const MotionWords &w, float u, int fam) {
    ImVec2 a, b;
    motion_pic_begin(660 * u, 150 * u, u, &a, &b, true);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float bar = 46 * u, fs = ImGui::GetFontSize() * 0.8f;
    dl->AddRectFilled(a, ImVec2(b.x, a.y + bar), kMenuBar);
    ImVec2 g(b.x - 36 * u, a.y + bar * 0.45f);
    pic_gear(dl, g, 10 * u, IM_COL32(255, 255, 255, 255), kMenuBar);
    dl->AddRectFilled(ImVec2(g.x - 20 * u, a.y + bar - 6 * u), ImVec2(g.x + 20 * u, a.y + bar - 2 * u), kMenuRed);
    float x = g.x - 34 * u;  // (the page names right to left from the gear; the first ones may run off the picture)
    for (int i = 5; i >= 0; i--) {
        float tw = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, w.page[i].c_str()).x;
        x -= tw;
        dl->AddText(ImGui::GetFont(), fs, ImVec2(x, a.y + (bar - fs) * 0.5f), IM_COL32(255, 255, 255, 220), w.page[i].c_str());
        x -= 24 * u;
    }
    for (int i = 0; i < 2; i++)  // (the page under it, faint)
        dl->AddRectFilled(ImVec2(a.x + 90 * u, a.y + bar + 18 * u + i * 40 * u), ImVec2(b.x - 160 * u, a.y + bar + 50 * u + i * 40 * u),
                          IM_COL32(88, 87, 120, 110), 4 * u);
    static const char *const r_b[] = {"R", "RB", "R1", "R"};
    ImVec2 c(b.x - 52 * u, a.y + bar + 52 * u);  // (the R button, as the menu's own round one on its right edge)
    dl->AddCircleFilled(c, 27 * u, kMenuBar);
    pic_text(dl, fs, c.x - 4 * u, c.y, IM_COL32(255, 255, 255, 255), r_b[fam < 0 || fam > 3 ? 0 : fam]);
    dl->AddTriangleFilled(ImVec2(c.x + 14 * u, c.y - 7 * u), ImVec2(c.x + 22 * u, c.y), ImVec2(c.x + 14 * u, c.y + 7 * u),
                          IM_COL32(255, 255, 255, 255));
    motion_pic_end(a, b, u);
}

// 3 and 4: the gear page - Motion Controls picked, switched to Off - beside the game's own help for it
static void motion_pic_settings(const MotionWords &w, float u) {
    ImVec2 a, b;
    motion_pic_begin(760 * u, 250 * u, u, &a, &b, true);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float fs = ImGui::GetFontSize() * 0.8f, h = 36 * u, gap = 10 * u, x0 = a.x + 30 * u;
    float rw = (b.x - a.x) * 0.6f;
    if (rw > 440 * u) rw = 440 * u;
    const std::string *rows[] = {&w.locked, &w.locked, &w.motion, &w.rumble, &w.bright};
    for (int i = 0; i < 5; i++) {
        float y = a.y + 18 * u + i * (h + gap);
        ImVec2 p(x0, y), q(x0 + rw, y + h);
        dl->AddRectFilled(ImVec2(p.x + 3 * u, p.y + 3 * u), ImVec2(q.x + 3 * u, q.y + 3 * u), IM_COL32(0, 0, 0, 50), 4 * u);
        dl->AddRectFilled(p, q, kMenuRow, 4 * u);
        if (i != 2) { pic_text(dl, fs, (p.x + q.x) * 0.5f, y + h * 0.5f, IM_COL32(255, 255, 255, i < 2 ? 200 : 255), rows[i]->c_str()); continue; }
        dl->AddText(ImGui::GetFont(), fs, ImVec2(p.x + 22 * u, y + (h - fs) * 0.5f), IM_COL32(255, 255, 255, 255), rows[i]->c_str());
        float pw = 64 * u, ph = 24 * u, px = q.x - 26 * u - 2 * pw, py = y + (h - ph) * 0.5f;  // On | Off, Off lit
        dl->AddRectFilled(ImVec2(px, py), ImVec2(px + 2 * pw, py + ph), kMenuOffPill, ph * 0.5f);
        dl->AddRectFilled(ImVec2(px + pw, py), ImVec2(px + 2 * pw, py + ph), kMenuOn, ph * 0.5f);
        pic_text(dl, fs * 0.9f, px + pw * 0.5f, py + ph * 0.5f, kMenuInk, w.on.c_str());
        pic_text(dl, fs * 0.9f, px + pw * 1.5f, py + ph * 0.5f, kMenuInk, w.off.c_str());
        float ay = y + h * 0.5f, s = 8 * u;
        dl->AddTriangleFilled(ImVec2(px - 6 * u, ay - s), ImVec2(px - 6 * u, ay + s), ImVec2(px - 6 * u - s, ay), kMenuArrow);
        float rx = px + 2 * pw + 6 * u;
        dl->AddTriangleFilled(ImVec2(rx, ay - s), ImVec2(rx + s, ay), ImVec2(rx, ay + s), kMenuArrow);
        float k = 14 * u, t = 5 * u, o = 5 * u;  // (the selected row's red corners)
        ImVec2 c[4] = {{p.x - o, p.y - o}, {q.x + o, p.y - o}, {p.x - o, q.y + o}, {q.x + o, q.y + o}};
        for (int j = 0; j < 4; j++) {
            float sx = j & 1 ? -1.0f : 1.0f, sy = j & 2 ? -1.0f : 1.0f;
            dl->AddRectFilled(ImVec2(fminf(c[j].x, c[j].x + sx * k), fminf(c[j].y, c[j].y + sy * t)),
                              ImVec2(fmaxf(c[j].x, c[j].x + sx * k), fmaxf(c[j].y, c[j].y + sy * t)), kMenuRed);
            dl->AddRectFilled(ImVec2(fminf(c[j].x, c[j].x + sx * t), fminf(c[j].y, c[j].y + sy * k)),
                              ImVec2(fmaxf(c[j].x, c[j].x + sx * t), fmaxf(c[j].y, c[j].y + sy * k)), kMenuRed);
        }
    }
    float hx = x0 + rw + 24 * u, hw = b.x - 16 * u - hx;  // (the game's help for the row, in its cream box)
    if (hw > 120 * u) {
        float fh = fs * 0.85f;
        int lines = 1;
        for (char ch : w.desc) lines += ch == '\n';
        float hh = lines * fh * 1.25f + 24 * u, hy = a.y + 18 * u + 2 * (h + gap);  // (beside the row, inside the picture)
        if (hy + hh > b.y - 12 * u) hy = b.y - 12 * u - hh;
        dl->AddRectFilled(ImVec2(hx, hy), ImVec2(hx + hw, hy + hh), IM_COL32(243, 236, 220, 255), 3 * u);
        dl->AddRect(ImVec2(hx, hy), ImVec2(hx + hw, hy + hh), IM_COL32(186, 166, 132, 255), 3 * u, 0, 2 * u);
        dl->AddText(ImGui::GetFont(), fh, ImVec2(hx + 12 * u, hy + 12 * u), IM_COL32(88, 72, 52, 255), w.desc.c_str(), NULL,
                    hw - 24 * u);
    }
    motion_pic_end(a, b, u);
}

// Motion (id 13, this game's own tab - on the start screen and in game): the game's own Motion Controls option first,
// kept as set here (runtime/hle/game.c motion_option_frame), then the controller's gyro, then where the option is in
// the game's own menu. With it on, a controller without a gyro left the 1,000-Fold Arms stuck at the first magic
// circle; players didn't find the game's option (2026-12-06).
static void tab_motion(bool in_game) {
    header("Motion controls");
    bool mc = g_settings.motion_controls;
    if (ImGui::Checkbox("Motion controls (1,000-Fold Arms)", &mc)) { g_settings.motion_controls = mc; settings_save(); }
    {
        char h[900], src[120] = "";
        if (in_game) {  // (motion.c opens the controller in game; on the start screen it hasn't yet)
            const char *direct = motion_direct();
            if (direct) snprintf(src, sizeof src, " Your controller: the %s's own gyro, read beside Steam Input.", direct);
            else snprintf(src, sizeof src, " Your controller: %s.", motion_available() ? "a gyro found" : "no gyro found");
        }
        // ("the arms" in wrapped text: it breaks after a comma, "1," at a line's end)
        snprintf(h, sizeof h, "On (as on the Switch): the arms move as you move the controller - a DualSense, DualShock "
                 "4, Switch Pro Controller, Joy-Con, Steam Controller or Steam Deck. Off: they move with the stick. On a "
                 "controller without a gyro (Xbox controllers) turn it off, or the arms can't move at all. The game "
                 "starts with this; it's the game's own Motion Controls setting, so changing it in the game's menu "
                 "(below) changes this too.%s", src);
        hint(h);
    }
    ImGui::Spacing();
    bool gy = g_settings.gyro;
    if (ImGui::Checkbox("Controller gyro", &gy)) { g_settings.gyro = gy; settings_save(); }
    hint("Your controller's gyro reaches the game, as a Joy-Con's does on the Switch: with Motion controls on, the arms "
         "follow it. Off: the game sees no gyro. Through Steam Input too: Steam's stand-in controller has no gyro, so "
         "the real one's is read directly.");
    ImGui::Spacing();
    ImGui::Spacing();
    header("In the game's menu");
    {   // the buttons as the player's controller names them (the game's layout in play: + opens its menu, R pages)
        int fam = bind_label_family();
        static const char *const menu_b[] = {"+", "Menu", "Options", "Start"}, *const r_b[] = {"R", "RB", "R1", "R"},
                                 *const back_b[] = {"B", "B", "Circle", "B"};
        if (fam < 0 || fam > 3) fam = 0;
        const MotionWords &w = motion_words();
        float u = ImGui::GetFontSize() / 30;
        char s[160];
        ImGui::PushTextWrapPos(0);
        if (w.menu != menu_b[fam])  // (its name in the game's button guide, when that's another word)
            snprintf(s, sizeof s, "1.  In play, press %s (%s): the game's menu opens.", menu_b[fam], w.menu.c_str());
        else
            snprintf(s, sizeof s, "1.  In play, press %s: the game's menu opens.", menu_b[fam]);
        ImGui::TextUnformatted(s);
        motion_pic_field(w, u, fam);
        snprintf(s, sizeof s, "2.  Press %s until the last page, the gear.", r_b[fam]);
        ImGui::TextUnformatted(s);
        motion_pic_pages(w, u, fam);
        snprintf(s, sizeof s, "3.  Go down to %s.", w.motion.c_str());
        ImGui::TextUnformatted(s);
        snprintf(s, sizeof s, "4.  Press left or right for %s or %s, then %s to close the menu.", w.on.c_str(),
                 w.off.c_str(), back_b[fam]);
        ImGui::TextUnformatted(s);
        motion_pic_settings(w, u);
        ImGui::PopTextWrapPos();
    }
}

static void tab_about(void) {
    header("System language");
    {
        // what the game is told the console's language is: its text follows this (runtime/settings.c)
        char autol[64];
        snprintf(autol, sizeof autol, "Auto (%s)", settings_language_name());
        const char *names[N_LANGUAGES];
        names[0] = autol;
        for (int i = 1; i < N_LANGUAGES; i++) names[i] = g_language_names[i];
        if (choice("Language", &g_settings.language, names, N_LANGUAGES)) settings_save();
    }
    hint("The game's text language, as its own system setting. Applies when the game restarts: Quit -> Quit to "
         "Start Screen, then Play.");
    ImGui::Spacing();
    if (PRIME_OPTIONS) {  // (Prime's mouse aim and keyboard-only layout: runtime/hle/game.c)
        header("Keyboard and mouse");
        {   // (runtime/hle/bindings.c: the keyboard-only layout's own bindings; input.c: the mouse left alone, key_ease)
            bool kbo = g_settings.keyboard_only;
            if (ImGui::Checkbox("Keyboard only", &kbo)) {
                bind_capture_cancel();
                g_settings.keyboard_only = kbo;
                bind_keyboard_only_set(kbo);
                settings_save();
            }
            char shoot[64], lock[64];
            hint("Play with the keyboard alone, no mouse. The mouse isn't captured (it still points and clicks in menus), "
                 "and the keyboard gets bindings of its own, below, with keys for what the mouse did. By default: W / S / "
                 "A / D walk and strafe, the arrows turn and look up and down, Left Shift (held) locks on and scans, Right "
                 "Ctrl (Right Option on a Mac) shoots and, held, charges; Enter shoots too, Space jumps, Left Ctrl is the "
                 "Morph Ball, F a missile, X the beam menu (and the Spring Ball), 1-4 the beams, Q / E / R / T the visors, "
                 "Tab the map, Esc the pause menu. The keyboard and mouse bindings stay as they were, for when it's off.");
            if (g_settings.keyboard_only) {
                bind_key_combo_name(BIND_ZR, shoot, sizeof shoot);
                bind_key_combo_name(BIND_ZL, lock, sizeof lock);
                ImGui::TextColored(theme::heading, "On now: %s shoots, %s locks on.", shoot, lock);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("Turning keys ease in");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-1);
                float ease = g_settings.key_turn_ease;
                if (ImGui::SliderFloat("##ease", &ease, 0, KEY_EASE_MAX, ease <= 0 ? "Off" : "%.2f s"))
                    g_settings.key_turn_ease = ease;
                if (ImGui::IsItemDeactivatedAfterEdit()) settings_save();
                hint("A tap of a turning key (the arrows) turns Samus a little, and a key held turns her faster until she "
                     "turns at full speed after this long, for fine aiming as well as quick turns. Off: full speed at once.");
            }
        }
        ImGui::BeginDisabled(g_settings.keyboard_only);  // (the mouse's own options: no mouse aim with Keyboard only)
        {
            bool aim = g_settings.mouse_aim;
            if (ImGui::Checkbox("Mouse aim", &aim)) { g_settings.mouse_aim = aim; settings_save(); }
            ImGui::SameLine(0, 30 * ImGui::GetFontSize() / 34);
            bool inv = g_settings.mouse_invert;
            if (ImGui::Checkbox("Invert vertical", &inv)) { g_settings.mouse_invert = inv; settings_save(); }
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Sensitivity");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            float sens = g_settings.mouse_sens;
            if (ImGui::SliderFloat("##sens", &sens, MOUSE_SENS_MIN, MOUSE_SENS_MAX, "%.2f", ImGuiSliderFlags_Logarithmic)) {
                g_settings.mouse_sens = sens;
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) settings_save();
        }
        hint("The mouse turns Samus and aims up and down directly, as in a PC shooter (the game's Dual Stick control "
             "scheme). It's captured while you play and let go in menus. In the Morph Ball and while locked on it works "
             "the camera stick instead. Sensitivity 1: 0.044 degrees per mouse count.");
        {   // (runtime/hle/game.c mouse_flick; issue #89)
            bool fj = g_settings.mouse_flick_jump;
            if (ImGui::Checkbox("Flick up: Spring Ball jump", &fj)) { g_settings.mouse_flick_jump = fj; settings_save(); }
            hint("In the Morph Ball, push the mouse up quickly and Samus does a Spring Ball jump, as flicking the "
                 "controller up does in the game's motion controls (and as an emulator played it with the mouse standing "
                 "in for the motion sensor). It presses the game's Spring Ball button, X, in the Dual Stick controls (the "
                 "other control schemes have no Spring Ball button). A slow push up only moves the camera.");
        }
        ImGui::EndDisabled();
        ImGui::Spacing();
    }
    header("Controller sticks");
    sticks_section();
    if (PRIME_OPTIONS) {  // (flick stick, legacy sticks, the map's sticks: Prime's hooks)
        {
            bool flick = g_settings.flick_stick;
            if (ImGui::Checkbox("Flick stick", &flick)) { g_settings.flick_stick = flick; settings_save(); }
            hint("Push the right stick all the way out and Samus turns to face that way at once: up is ahead, right a "
                 "quarter turn right, down behind you. Keep it out and turn it round, and she turns with it. Let it back "
                 "in to stop. Look up and down with the gyro (the game's Hybrid or Pointer controls, Gameplay tab) or "
                 "the mouse; the right stick no longer does. In the Morph Ball and while locked on the stick works as "
                 "before.");
        }
        {   // (runtime/hle/game.c legacy_frame; issue #68)
            bool legacy = g_settings.legacy_sticks;
            if (ImGui::Checkbox("Legacy sticks", &legacy)) { g_settings.legacy_sticks = legacy; settings_save(); }
            hint("The left stick walks forward and back and turns Samus; the right stick looks up and down and strafes, as "
                 "the Legacy stick layout of many shooters. For the game's Dual Stick controls (pause, Options -> "
                 "Controls -> Control Scheme); the other schemes keep the sticks as they are. In the Morph Ball, and while locked on (circling the target), the "
                 "left stick works as before. Not together with Flick stick.");
        }
        {   // (runtime/hle/input.c fill_state; issue #91)
            bool ms = g_settings.swap_map_sticks;
            if (ImGui::Checkbox("Swap map sticks", &ms)) { g_settings.swap_map_sticks = ms; settings_save(); }
            hint("On the map screen the left stick moves the map around and the right stick turns it, as the sticks "
                 "move and look in play. The game has them the other way round, and the map's prompts still show its "
                 "own sticks.");
        }
        {   // (runtime/hle/input.c fill_state; issue #112)
            bool ix = g_settings.invert_map_x, iy = g_settings.invert_map_y;
            if (ImGui::Checkbox("Invert map turning: left and right", &ix)) { g_settings.invert_map_x = ix; settings_save(); }
            if (ImGui::Checkbox("Invert map turning: up and down", &iy)) { g_settings.invert_map_y = iy; settings_save(); }
            hint("On the map screen the stick that turns the map turns it the other way: the left stick, or the right one "
                 "with Swap map sticks, and W A S D on the keyboard. Moving the map around stays as it is.");
        }
    }
    if (PRIME_OPTIONS) {  // (Prime's Wii Remote pointer)
        ImGui::Spacing();
        header("Wii Remote");
        wiimote_section();
    }
    ImGui::Spacing();
    header("Controls");
    controls_bindings_draw(ImGui::GetFontSize() / 34);
    ImGui::Spacing();
    header("Menu");
    ImGui::TextUnformatted("Open / close this menu:  F1, both sticks pressed in, Back + Start (Start + Z on a GameCube "
                           "controller), or the controller's Home button");
    {   // (the keyboard's menu keys as bound: Controls, Menus: accept / back)
        const char *acc = bind_key_label(g_bind_key[BIND_MENU_ACCEPT]), *back = bind_key_label(g_bind_key[BIND_MENU_BACK]);
        ImGui::Text("Switch tabs:  L / R  (Q / E)        Accept:  A  (%s)        Back:  B  (%s)", acc, back);
        ImGui::Text("In the game's menus:  %s confirms, %s goes back, Q / E switch pages, Delete is -", acc, back);
    }
    ImGui::TextUnformatted("The mouse:  point at an item and click it (the title screen, save slots, difficulty and settings)");
    ImGui::TextUnformatted("Fullscreen:  F11 / Alt+Enter");
}

// Reboot (runtime/main.c): the game is gone - menu and name dialog close; the ImGui context stays.
RT_ON_RESET(menu_reset) {
    set_open(false);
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
    ImGui::Begin("##kbd", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushFont(g_font_big);
    ImGui::TextColored(theme::heading, "Enter your name");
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
        ImGui::TextDisabled("Enter  confirm      Esc  cancel      (%d / %d)", (int)strlen(g_kbd_text), g_kbd_max);
    } else {  // controller: on-screen keyboard (osk.mm, shared with our menus' text fields)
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

// The tab bar and its pages, into the current window: the in-game menu, and the start screen's Settings (in_game
// false: nothing of the game is loaded yet - the tabs that need it are grayed out; prelaunch: the start screen's own
// first tab, game files and fonts, drawn by launcher.mm).
static void tabs_body(float scale, bool in_game, void (*prelaunch)(float)) {
    // (id: the page; -1 = Prelaunch)
    struct Tab { const char *name; int id; bool on; };
    Tab tabs[14];
    int ntabs = 0;
    if (prelaunch) tabs[ntabs++] = {"Prelaunch", -1, true};
    // (ids 2-4 were LAS Recomp's Save Editor, Randomizer and Warp, 5 and 6 its Cheats and Gameplay - now Metroid
    // Prime's; ids stay: test hooks)
    // (Cosmetics, id 7: LAS Recomp's tunic / heart colors - nothing to recolor in Metroid Prime, so not shown)
    // (Mods, id 2: emulator mods and texture mods)
    // (Report a bug, id 10: runtime/report.c - a bug report to GitHub Issues with the log)
    // (Achievements, id 11, and Completion, id 12: runtime/ui/achievements_ui.mm)
    static const char *names[] = {"Video", "Audio", "Mods", "", "", "Cheats", "Gameplay", "Advanced", "Controls", "Quit",
                                  "Report a bug", "Achievements", "Completion", "Motion"};
    // Gameplay, Video, Audio, Controls, Mods, Cheats, Achievements, Completion, Report a bug, Quit
    // (Motion, id 13: this game's own - the game's Motion Controls option, tab_motion)
    static const int order[] = {6, 0, 7, 1, 8, 13, 2, 5, 11, 12, 10, 9};  // (7, Advanced: was LAS Recomp's Cosmetics)
    for (int i : order)  // (Quit: in game only - the start screen has its own QUIT)
        if ((i != 9 || !prelaunch) && (PRIME_OPTIONS || (i != 11 && i != 12)) && (i != 13 || !PRIME_OPTIONS))
            tabs[ntabs++] = {names[i], i, true};
    int cur = 0;  // g_tab / g_tab_request hold ids
    for (int i = 0; i < ntabs; i++) if (tabs[i].id == g_tab) cur = i;
    if (!tabs[cur].on) cur = 0;
    // L/R (or Q/E) switch tabs, skipping grayed-out ones (not while typing: Q / E are letters then, and the on-screen
    // keyboard has the controller)
    if (g_tab_request_ext >= 0) { g_tab_request = g_tab_request_ext; g_tab_request_ext = -1; }
    bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId), typing = ui_text_busy();
    static int focused_tab = -99;  // the tab the controller's cursor is on (from the frame before; -99: none)
    if (!any_popup && !typing) {
        int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1
                 : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false) ? -1 : 0;
        if (step) {
            int i = cur;
            do i = (i + step + ntabs) % ntabs; while (!tabs[i].on);
            g_tab_request = tabs[i].id;
            // the cursor on the tab bar goes along (left behind, A on it switched straight back; user 2026-10-11)
            if (focused_tab != -99) g_focus_tab = tabs[i].id, g_focus_frames = 0;
        }
    }
    // Down with the cursor on the tab bar: the page's first row (option rows; other pages keep ImGui's own pick)
    bool down_from_tab = focused_tab != -99 && ImGui::GetCurrentContext()->NavCursorVisible && !any_popup &&
                         (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown) ||
                          ImGui::IsKeyPressed(ImGuiKey_DownArrow));
    opt_focus_first(down_from_tab);
    // the tabs as the pause screens' buttons (style_init leaves ImGui's own tab shapes clear): cut-corner boxes drawn
    // under the labels - a second draw channel for the labels, the shapes put in the first as each tab is laid out
    ImDrawList *tdl = ImGui::GetWindowDrawList();
    ImDrawListSplitter tsplit;
    tsplit.Split(tdl, 2);
    tsplit.SetCurrentChannel(tdl, 1);
    float tab_bottom = 0;
    if (ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_NoTabListScrollingButtons)) {
        for (int k = 0; k < ntabs; k++) {
            const Tab &t = tabs[k];
            ImGuiTabItemFlags f = g_tab_request == t.id && t.on ? ImGuiTabItemFlags_SetSelected : 0;
            char lbl[64];
            snprintf(lbl, sizeof lbl, prelaunch ? " %s " : "  %s  ", t.name);  // (ten tabs: tighter, so none is cut short)
            ImGui::BeginDisabled(!t.on);  // (out of the game: Save Editor, Warp, Cheats)
            // focus (controller / keyboard): the tab lights up a little with a cyan bar along its bottom, instead of
            // ImGui's outline (it sits 4 px outside the tab and the tab bar's clipping could cut its top off on macOS)
            // (focused_tab: from the frame before - colors go in before the tab is drawn)
            bool lit = focused_tab == t.id && ImGui::GetCurrentContext()->NavCursorVisible;
            ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
            if (lit) {  // (ImGui's own tab clear: the shape drawn below shows it lit)
                ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_TabHovered, ImVec4(0, 0, 0, 0));
            }
            if (g_focus_tab == -1 && !prelaunch) g_focus_tab = order[0];  // (no Prelaunch in game: the first tab)
            bool focus_here = g_focus_tab == t.id || (g_focus_tab == -100 && t.id == g_tab);
            bool open = ImGui::BeginTabItem(lbl, NULL, f);
            ImGui::PopStyleColor(lit ? 3 : 1);
            if (focus_here) {  // the controller's cursor starts on this tab (SetKeyboardFocusHere skips tabs: no tab stop)
                ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
                ImGui::SetNavCursorVisible(true);
                // a few frames: the page's child window appearing makes ImGui pick its first widget once it's laid out
                if (++g_focus_frames >= 4) g_focus_tab = -99, g_focus_frames = 0;
                else g_focus_tab = t.id;
            }
            {   // its shape: dim orange-brown; the open page's lit, with a glowing outline; the cursor's (controller /
                // keyboard focus) or the mouse's a little lit
                ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                a.x += 2 * scale, b.x -= 2 * scale, b.y -= 3 * scale;
                bool hot = lit || ImGui::IsItemHovered();
                float cut = (b.y - a.y) * 0.32f;
                ImVec4 fill = open ? theme::mp_fill_hot : hot ? ImVec4(0.16f, 0.26f, 0.46f, 0.88f) : theme::mp_fill;
                if (!t.on) fill.w *= 0.45f;
                tsplit.SetCurrentChannel(tdl, 0);
                theme::chamfer_fill(tdl, a, b, cut, theme::u32(fill));
                if (open || lit) theme::chamfer_glow(tdl, a, b, cut, theme::mp_bright, 2.0f * scale, scale, open ? 1 : 0.6f);
                else theme::chamfer_line(tdl, a, b, cut, theme::u32(theme::mp_line, t.on ? 0.6f : 0.25f), 1.2f * scale);
                tsplit.SetCurrentChannel(tdl, 1);
                if (b.y > tab_bottom) tab_bottom = b.y;
            }
            if (ImGui::IsItemFocused()) focused_tab = t.id;
            else if (focused_tab == t.id) focused_tab = -99;
            ImGui::EndDisabled();
            if (open) {
                g_tab = t.id;
                ImGui::Spacing();
                ImGui::BeginChild("##page", ImVec2(0, 0), ImGuiChildFlags_None,  // (the rest of the window: no hint line)
                                  ImGuiWindowFlags_NavFlattened);
                // Down from the tab bar, pages that aren't option rows (Prelaunch, Controls, Motion): their first control
                // (option-row pages: opt_focus_first)
                if (down_from_tab && (t.id == -1 || t.id == 8 || t.id == 13)) {
                    opt_focus_first(false);
                    ImGui::SetKeyboardFocusHere();
                    ImGui::SetNavCursorVisible(true);
                }
                // Down from the tab bar, pages that aren't option rows (Prelaunch, Controls, Motion): their first control
                // (option-row pages: opt_focus_first)
                if (down_from_tab && (t.id == -1 || t.id == 8 || t.id == 13)) {
                    opt_focus_first(false);
                    ImGui::SetKeyboardFocusHere();
                    ImGui::SetNavCursorVisible(true);
                }
                switch (t.id) {
                case -1: prelaunch(scale); break;
                case 0: tab_display(); break;
                case 1: tab_audio(); break;
                case 2: tab_mods(); break;
                case 5: tab_cheats(); break;
                case 6: tab_gameplay(); break;
                case 7: tab_advanced(); break;
                case 8: tab_about(); break;
                case 9: tab_quit(scale, in_game); break;
                case 10: tab_report(in_game); break;
                case 11: achievements_tab(ImGui::GetFontSize() / 34); break;
                case 12: completion_tab(ImGui::GetFontSize() / 34); break;
                case 13: tab_motion(in_game); break;
                }
                if (t.id == -1 || t.id == 8 || t.id == 13) {
                    // pages of ImGui's own controls (Prelaunch, Controls): Down with nowhere further down to go - text
                    // after the last control, as Prelaunch's About - scrolls the page instead (a controller couldn't
                    // reach it; user 2026-11-13). The move is ImGui's a frame later: unmoved two frames on, scroll.
                    static ImGuiID down_from;
                    static int down_wait;
                    bool down = ImGui::GetCurrentContext()->NavCursorVisible && !any_popup &&
                                ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                                (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown) ||
                                 ImGui::IsKeyPressed(ImGuiKey_DownArrow));
                    if (down) down_from = ImGui::GetFocusID(), down_wait = 2;
                    else if (down_wait > 0 && --down_wait == 0 && ImGui::GetFocusID() == down_from &&
                             ImGui::GetScrollY() < ImGui::GetScrollMaxY())
                        ImGui::SetScrollY(fminf(ImGui::GetScrollY() + ImGui::GetWindowHeight() * 0.3f, ImGui::GetScrollMaxY()));
                }
                static const char *scroll_test = getenv("LARECOMP_MENU_SCROLL");  // test hook: page scroll, 0..1
                if (scroll_test) ImGui::SetScrollY(ImGui::GetScrollMaxY() * (float)atof(scroll_test));
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        }
        g_tab_request = -2;
        opt_focus_first(false);  // (a page without option rows: nothing took it)
        ImGui::EndTabBar();
    }
    tsplit.Merge(tdl);
    if (tab_bottom > 0) {  // (a line under the tabs, across the window, as the pause screens' frames)
        float x0 = ImGui::GetWindowPos().x + ImGui::GetStyle().WindowPadding.x * 0.5f;
        float x1 = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x * 0.5f;
        tdl->AddLine(ImVec2(x0, tab_bottom + 2 * scale), ImVec2(x1, tab_bottom + 2 * scale), theme::u32(theme::mp_line, 0.7f),
                     1.5f * scale);
    }
}

void menu_tabs_draw(float scale, ImFont *font, ImFont *font_big, bool in_game, void (*prelaunch)(float)) {
    ImFont *f0 = g_font, *f1 = g_font_big;
    g_font = font, g_font_big = font_big;
    ImGuiStyle saved = ImGui::GetStyle();  // the menu's look (the start screen has its own style)
    style_init();
    ImGui::GetStyle().ScaleAllSizes(scale);
    tabs_body(scale, in_game, prelaunch);
    ImGui::GetStyle() = saved;
    g_font = f0, g_font_big = f1;
}

// The settings window's look and header, here and on the start screen (launcher.mm), as the game's pause screens: a
// dark panel with a dot grid, cut corners, a glowing orange frame and a fainter one inside it; the title in the middle
// between two lines (as their "Inventory"), and a close X in the corner. Drawn into the current window (its background
// left clear); true when the X was clicked.
bool menu_window_header(float scale, ImFont *title_font, const char *title) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    {
        ImVec2 a = ImGui::GetWindowPos(), b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
        float cut = 34 * scale, in = 9 * scale;
        theme::chamfer_fill(dl, a, b, cut, theme::u32(theme::mp_bg));
        theme::dot_grid(dl, ImVec2(a.x + in, a.y + in), ImVec2(b.x - in, b.y - in), 26 * scale, theme::u32(theme::mp_line, 0.07f));
        theme::chamfer_glow(dl, a, b, cut, theme::mp_line, 2.5f * scale, scale, 1.4f);
        theme::chamfer_line(dl, ImVec2(a.x + in, a.y + in), ImVec2(b.x - in, b.y - in), cut - in * 0.4f,
                            theme::u32(theme::mp_line, 0.35f), 1.2f * scale);
    }
    ImGui::PushFont(title_font);
    {
        float tw = ImGui::CalcTextSize(title).x, ww = ImGui::GetWindowWidth();
        ImGui::SetCursorPosX((ww - tw) * 0.5f);
        ImVec2 tp = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImGui::CalcTextSize(title));
        // (a paper cut-out, as the start screen's words: the logo's yellow to orange on white paper)
        theme::paper_text(dl, ImGui::GetFont(), ImGui::GetFontSize(), tp, IM_COL32(255, 228, 90, 255),
                          IM_COL32(246, 120, 28, 255), title, ImGui::GetFontSize() * 0.07f, 255, IM_COL32(112, 42, 8, 255));
        ImVec2 ta = ImGui::GetItemRectMin(), tb = ImGui::GetItemRectMax();
        float y = (ta.y + tb.y) * 0.5f, gap = 26 * scale, wx = ImGui::GetWindowPos().x, edge = 96 * scale;
        ImU32 lc = theme::u32(theme::mp_line, 0.8f);
        dl->AddLine(ImVec2(wx + edge, y), ImVec2(ta.x - gap, y), lc, 2 * scale);  // (with a bracket at the title)
        dl->AddLine(ImVec2(ta.x - gap, y - 9 * scale), ImVec2(ta.x - gap, y + 9 * scale), lc, 2 * scale);
        dl->AddLine(ImVec2(tb.x + gap, y), ImVec2(wx + ww - edge, y), lc, 2 * scale);
        dl->AddLine(ImVec2(tb.x + gap, y - 9 * scale), ImVec2(tb.x + gap, y + 9 * scale), lc, 2 * scale);
    }
    ImGui::PopFont();
    float bx = 44 * scale;
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - bx);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
    bool close = ImGui::InvisibleButton("##close", ImVec2(bx, bx), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    ImU32 col = hot ? theme::u32(theme::mp_bright) : theme::u32(theme::mp_line);
    float m = bx * 0.3f, t = (hot ? 3.0f : 2.4f) * scale * 1.5f;
    if (hot) theme::chamfer_fill(dl, p, ImVec2(p.x + bx, p.y + bx), bx * 0.25f, theme::u32(theme::mp_fill_hot));
    dl->AddLine(ImVec2(p.x + m, p.y + m), ImVec2(p.x + bx - m, p.y + bx - m), col, t);
    dl->AddLine(ImVec2(p.x + bx - m, p.y + m), ImVec2(p.x + m, p.y + bx - m), col, t);
    return close;
}

void menu_render(void *cmd, uint32_t target_w, uint32_t target_h) {
    const double tw = target_w, th = target_h;
    bool open = g_open.load();
    bool kbd = g_kbd.load() == 1;
    bool popup = achievements_popup_active(!open && !kbd);  // (one just earned: over the game, not over the menu)
    if (!open && !kbd && !g_settings.show_fps && !popup) {
        if (g_inited) { pthread_mutex_lock(&q_lock); q_events.clear(); pthread_mutex_unlock(&q_lock); }
        return;
    }
    if (!g_inited) init();
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)tw, (float)th);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    static double last;
    double now = SDL_GetTicks() / 1000.0;
    io.DeltaTime = last > 0 && now > last ? (float)(now - last) : 1.0f / 60;
    last = now;
    drain_events(io);
    // fonts are built at 34/56 px for a ~1080 px tall output; scale to the window
    float scale = (float)(th / 1080.0);
    if (scale < 0.45f) scale = 0.45f;
    io.FontGlobalScale = scale;

    // spacing/rounding follow the output size too (style tuned for 1080 p)
    static ImGuiStyle base;
    static float style_scale = -1;
    if (style_scale < 0) base = ImGui::GetStyle();
    if (fabsf(style_scale - scale) > 0.01f) {
        ImGui::GetStyle() = base;
        ImGui::GetStyle().ScaleAllSizes(scale);
        style_scale = scale;
    }
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();

    if (g_settings.show_fps) {
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 16 * scale, 16 * scale), 0, ImVec2(1, 0));
        ImGui::SetNextWindowBgAlpha(0.5f);
        ImGui::Begin("##fps", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::Text("%.0f fps", io.Framerate);
#ifndef __APPLE__
        float ms[3];  // (game update / render thread / GPU per frame: runtime/nvn/vulkan/exec.c vk_pace_frame)
        renderer_frame_times(ms);
        if (ms[1] >= 0) {
            ImGui::SetWindowFontScale(0.6f);
            ImGui::TextDisabled("game %.1f  render %.1f", ms[0], ms[1]);
            if (ms[2] >= 0) ImGui::TextDisabled("GPU %.1f ms", ms[2]);
            ImGui::SetWindowFontScale(1.0f);
        }
#endif
        ImGui::End();
    }

    if (open) {
        // dim the game behind the menu
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 110));
        float w = fminf(io.DisplaySize.x * 0.9f, 1500 * scale), h = io.DisplaySize.y - 2 * 18 * scale;  // (all the height: a slim margin)
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));  // (drawn below: the panel has cut corners)
        ImGui::Begin("##menu", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        ImGui::PopStyleColor();
        ImFont *keep_big = g_font_big;  // (the window in the menu's font; header() uses g_font_big)
        g_font_big = g_menu_font_big;
        ImGui::PushFont(g_menu_font);
        // (B / Esc close it too. "Title screen" - rt_request_reboot(RT_REBOOT_TITLE) - is to find a new home; user
        // 2026-10-11.)
        if (menu_window_header(scale, g_font_big, "SETTINGS")) set_open(false);

        bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId), typing = ui_text_busy();  // (before the
        tabs_body(scale, true, NULL);                                                                          //  pages run)
        // B with nothing focused-deeper closes the menu (not the Esc / B that ends typing: typing is from the frame
        // before, so it's still true the frame a field lets go)
        if (!any_popup && !typing && !ui_text_busy() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
            (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
            set_open(false);
        ImGui::PopFont();
        g_font_big = keep_big;
        ImGui::End();
        osk_draw(g_font_big, scale);  // (a text field activated with the controller)
    }

    if (popup && !open && !kbd) achievements_popup_draw(io.DisplaySize, g_menu_font, g_menu_font_big, scale);
    if (kbd) keyboard_draw(io, scale);
    ImGui::Render();
    g_text_busy = open && ui_text_busy();
    g_text_field = open && GImGui->PlatformImeData.WantVisible;  // (an InputText being edited this frame)
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)cmd);  // inside the window image's rendering
}
