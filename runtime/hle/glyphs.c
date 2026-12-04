// Button prompt icons for the controller in use (the Controls tab's "Button icons"). Origami King, like TTYD, sets
// most of its prompts as characters of its button font, whose glyph sheets are redrawn (the last section below:
// glyph_font_match / _redraw; its _blur twin's too), and draws a few as pictures (the 1000-Fold Arms window's A, ZL,
// ZR and left stick, the fishing bubble's A: k_pics, glyph_art_picture). Nothing of the game's is changed but the
// images it uploads and, while a bare + or - is drawn as a round button, that glyph's width in its font.
// The 36 x 36 images matched first are Metroid Prime Remastered's (this runtime started as PrimeRecomp's); Origami
// King has none of them. Prime draws its prompts with the Switch's buttons: 36 x 36 BC7 images (a blue set in play - the pause
// screens, the map, the HUD -, a gold one on the start screen and for highlighted prompts, a red one in the front
// end's menus), and 128 x 36 ones with two
// buttons ("X + d-pad right", "ZR / A": the HUD's hints that name two - k_wide), placed in its text and UI. As
// one is uploaded, runtime/nvn/vulkan/textures.c asks glyph_match whether it's one of them (by its contents: the
// table below, from the game's own files), and glyph_redraw has it drawn again (runtime/nvn/glyph_art.c) with what
// the player presses for that Switch button - through their bindings (runtime/hle/bindings.c): an Xbox controller's
// button, a PlayStation controller's, a Switch controller's (the game's own icon unless rebound), the key or mouse
// button, or the Wii Remote's (runtime/hle/input.c's layout for it). In the game's menus (not in play) A / B / X / Y
// are the face buttons labeled so (Face buttons: Labels), and Esc is B - as input.c takes them there. Auto follows whatever was used last.
#include <SDL3/SDL.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../glyphs.h"
#include "../hle.h"
#include "../input_bind.h"
#include "../nvn/glyph_art.h"
#include "../paths.h"
#include "../settings.h"

// The game's prompt icons: FNV-1a (64-bit) of level 0 as linear BC7 blocks (1296 bytes), the icon's shape, the
// Switch input it shows (BIND_*: a stick's own entry for its stick), and for the four dots - the d-pad, drawn as a
// Joy-Con's four buttons (the visors: "Use [up] or ZR / A to return to the Combat Visor"; issue #32, they were taken
// for the face buttons, so keys showed X for d-pad up and Enter for right) - the one lit (-1: none, the d-pad as a
// whole), for a stick whether it's the press (1). From the game's paks (GuiSysMP1, PreloadFrontEndMPT, UI_FrontEnd,
// DuplicateData). Its other 36 x 36 images (the map's legend, arrows, the stick-rotate icon, a Joy-Con's motion)
// aren't buttons: every 36 x 36 BC7 image in all 340 paks was checked (2026-11-12).
typedef struct { uint64_t hash; uint8_t shape; int8_t input; int8_t extra; } GameIcon;
static const GameIcon k_icons[] = {
    {0x00cd94c75c5e7bc1ull, GA_TRIGGER, BIND_ZR, 0},  // red
    {0x07611242e899b58full, GA_DOTS, BIND_DOWN, GD_DOWN},  // red
    {0x0831a6decb6409dbull, GA_STICK, BIND_RSTICK, 0},  // blue
    {0x09f2ee2416abe8bcull, GA_STICK, BIND_RSTICK, 0},  // blue
    {0x100ee24bbaac7ba7ull, GA_CIRCLE, BIND_PLUS, 0},  // gold
    {0x11c8332ce0e431b5ull, GA_STICK, BIND_LSTICK, 0},  // red
    {0x173a17950258f8d2ull, GA_CIRCLE, BIND_A, 0},  // red
    {0x17dd7cdb95a11d6eull, GA_STICK, BIND_LSTICK, 0},  // blue
    {0x19b57a235fc2c475ull, GA_RECT, BIND_R, 0},  // gold
    {0x26c45825c650650dull, GA_STICK, BIND_LSTICK, 0},  // blue
    {0x28f5f058152df467ull, GA_STICK, BIND_LSTICK, 0},  // blue
    {0x294dc8d0022185caull, GA_DOTS, BIND_UP, -1},  // red (the d-pad: no dot lit)
    {0x347bb64c1419fbb5ull, GA_RECT, BIND_L, 0},  // red
    {0x34a416909a9fd66aull, GA_STICK, BIND_LSTICK, 0},  // red
    {0x36d78d439e9374c3ull, GA_CIRCLE, BIND_MINUS, 0},  // gold
    {0x3d3c04f4c075e30full, GA_CIRCLE, BIND_B, 0},  // gold
    {0x3d92c915b782b3ecull, GA_TRIGGER, BIND_ZL, 0},  // gold
    {0x3e2dae0dbde0bf64ull, GA_STICK, BIND_LSTICK, 0},  // blue
    {0x417a8036c1355aabull, GA_DOTS, BIND_LEFT, GD_LEFT},  // red
    {0x44026fdd80a4796dull, GA_STICK, BIND_LSTICK, 0},  // red
    {0x443f50443fc20f3bull, GA_CIRCLE, BIND_A, 0},  // blue
    {0x46367daae070346cull, GA_STICK, BIND_RSTICK, 0},  // red
    {0x46e1027d9e278107ull, GA_STICK, BIND_RSTICK, 0},  // blue
    {0x4a097e2e28720a99ull, GA_CIRCLE, BIND_X, 0},  // red
    {0x4c78e77035db04faull, GA_STICK, BIND_LSTICK, 0},  // red
    {0x4d3a8ac05ec5c7d0ull, GA_CIRCLE, BIND_MINUS, 0},  // gold
    {0x4fae82d2c180214full, GA_DOTS, BIND_RIGHT, GD_RIGHT},  // blue
    {0x529423f3dcb45d36ull, GA_DOTS, BIND_LEFT, GD_LEFT},  // blue
    {0x55050f284c260bd8ull, GA_DOTS, BIND_DOWN, GD_DOWN},  // blue
    {0x5b696a7b1b6a66c4ull, GA_STICK, BIND_RSTICK, 0},  // red
    {0x5d805ef9d2841e9eull, GA_STICK, BIND_LSTICK, 0},  // blue
    {0x5e97df6473cf1114ull, GA_STICK, BIND_LSTICK, 0},  // red
    {0x62564d472a9d68d2ull, GA_DOTS, BIND_UP, GD_UP},  // red
    {0x63b80b88962e7a7dull, GA_DOTS, BIND_RIGHT, GD_RIGHT},  // red
    {0x683aa4b551a67980ull, GA_STICK, BIND_LSTICK, 0},  // blue
    {0x689d4a34210cf50bull, GA_STICK, BIND_RSTICK, 1},  // blue
    {0x68d0ddc5e4f8981cull, GA_STICK, BIND_RSTICK, 0},  // blue
    {0x68f455f982de82d0ull, GA_CIRCLE, BIND_B, 0},  // blue
    {0x739ae500ebc55838ull, GA_CIRCLE, BIND_A, 0},  // gold
    {0x75ccd177da93c4a0ull, GA_RECT, BIND_L, 0},  // gold
    {0x76a0559ad91850a6ull, GA_CIRCLE, BIND_X, 0},  // gold
    {0x78294360a3ee0bd3ull, GA_CIRCLE, BIND_PLUS, 0},  // red
    {0x81920650deeb2439ull, GA_RECT, BIND_R, 0},  // red
    {0x8413773693587dc1ull, GA_CIRCLE, BIND_MINUS, 0},  // blue
    {0x8535febb320db893ull, GA_STICK, BIND_RSTICK, 0},  // red
    {0x8a28bf4573d37d9cull, GA_CIRCLE, BIND_PLUS, 0},  // gold
    {0x8c60df67fc2c169full, GA_TRIGGER, BIND_ZL, 0},  // blue
    {0x8ce314f5e4f51fe5ull, GA_STICK, BIND_RSTICK, 0},  // red
    {0x8dd431a904d7ad72ull, GA_STICK, BIND_RSTICK, 0},  // red
    {0x9011bcc20657eecbull, GA_RECT, BIND_R, 0},  // gold
    {0x978c812108e288bfull, GA_STICK, BIND_LSTICK, 0},  // blue
    {0x97af6ae8086e374dull, GA_STICK, BIND_RSTICK, 0},  // red
    {0x9988890bb9153d4aull, GA_STICK, BIND_RSTICK, 0},  // red
    {0x99a1ec5be55aac6dull, GA_RECT, BIND_L, 0},  // gold
    {0x9a25d45a80ae11a3ull, GA_STICK, BIND_RSTICK, 0},  // blue
    {0x9a59c3ae509603efull, GA_CIRCLE, BIND_B, 0},  // gold
    {0x9cc9567a62f6a00eull, GA_TRIGGER, BIND_ZR, 0},  // gold
    {0x9e7b3a90e3226745ull, GA_CIRCLE, BIND_X, 0},  // blue
    {0xa20390fea6f59570ull, GA_STICK, BIND_LSTICK, 0},  // red
    {0xa4ea4c612e42af6full, GA_RECT, BIND_L, 0},  // blue
    {0xa8f2ca0f58598752ull, GA_DOTS, BIND_UP, -1},  // blue (the d-pad: no dot lit)
    {0xabfae820dbd8d1e9ull, GA_STICK, BIND_RSTICK, 0},  // blue
    {0xac9b77fafd718b08ull, GA_RECT, BIND_R, 0},  // blue
    {0xaf602390ccc62f29ull, GA_STICK, BIND_LSTICK, 0},  // blue
    {0xb5c778ad809ad069ull, GA_STICK, BIND_LSTICK, 0},  // red
    {0xbc7861f7881f45a3ull, GA_STICK, BIND_RSTICK, 0},  // blue
    {0xbf9092afded3cb79ull, GA_TRIGGER, BIND_ZL, 0},  // red
    {0xc122468b5b65b56dull, GA_TRIGGER, BIND_ZR, 0},  // blue
    {0xc811ed98cd0b73c0ull, GA_STICK, BIND_RSTICK, 0},  // red
    {0xc9165ffc054d694dull, GA_STICK, BIND_RSTICK, 1},  // red
    {0xd6b65b5d19f10756ull, GA_STICK, BIND_LSTICK, 0},  // blue
    {0xde979200a0830396ull, GA_TRIGGER, BIND_ZL, 0},  // gold
    {0xe3781f074067f067ull, GA_CIRCLE, BIND_A, 0},  // gold
    {0xe7feb0e2aaf0c2d0ull, GA_CIRCLE, BIND_PLUS, 0},  // blue
    {0xe9cc0f5563dfe35dull, GA_CIRCLE, BIND_B, 0},  // red
    {0xea261c1e13dfd631ull, GA_CIRCLE, BIND_Y, 0},  // blue
    {0xefeb938a6eae4566ull, GA_DOTS, BIND_UP, GD_UP},  // blue
    {0xf22c90a21a406f15ull, GA_STICK, BIND_RSTICK, 0},  // blue
    {0xf3c490cc45ca69d4ull, GA_STICK, BIND_LSTICK, 0},  // red
    {0xfa88849fde76f4b1ull, GA_STICK, BIND_LSTICK, 0},  // red
    {0xfa94a30572a242bbull, GA_STICK, BIND_RSTICK, 0},  // red
    {0xfc3867fe048b55c0ull, GA_CIRCLE, BIND_Y, 0},  // red
    {0xfc96cae11b55cb3cull, GA_TRIGGER, BIND_ZR, 0},  // gold
    {0xffcef528274f1511ull, GA_CIRCLE, BIND_MINUS, 0},  // red
    {0xffee2ce306eae5e1ull, GA_STICK, BIND_RSTICK, 0},  // blue
};
#define N_ICONS ((int)(sizeof k_icons / sizeof *k_icons))

// Two buttons in one image, 128 x 36 BC7 (4608 bytes as linear blocks): the HUD hints that name two - "Use [X +
// d-pad right] to switch to the Scan Visor", "Use the Beam [ZR / A] to open doors" kept the Switch's buttons on keys
// and every controller (user 2026-11-12: only the 36 x 36 icons were known). The left button lies in the 36 x 36 at
// x 8 (block columns 2-10: its pixels 10-43), the right one in the 36 x 36 at x 84 (columns 21-29: pixels 84-117), a
// '+' or '/' between them (51-75). All 18 such
// images in the game's paks (UIMP1, GuiSysMP1; input -1: a Joy-Con's motion, no button - left as it is). Ids after
// the icons' (N_ICONS + i).
typedef struct { uint64_t hash; GameIcon l, r; } WideIcon;
static const WideIcon k_wide[] = {
    {0x2b0564224dc0a9afull, {0, GA_RECT, BIND_R, 0}, {0, GA_DOTS, BIND_UP, -1}},              // R + d-pad
    {0x0dcc7b4c7a07aa39ull, {0, GA_RECT, BIND_R, 0}, {0, GA_TRIGGER, BIND_ZR, 0}},            // R / ZR
    {0x67d2ae987d72b9e1ull, {0, GA_CIRCLE, BIND_X, 0}, {0, GA_DOTS, BIND_RIGHT, GD_RIGHT}},   // X + right
    {0xea18cf4c3a38435eull, {0, GA_CIRCLE, BIND_X, 0}, {0, GA_DOTS, BIND_LEFT, GD_LEFT}},     // X + left
    {0xe3031c5c564d6560ull, {0, GA_CIRCLE, BIND_X, 0}, {0, GA_DOTS, BIND_DOWN, GD_DOWN}},     // X + down
    {0x476c89033a9cec3bull, {0, GA_RECT, BIND_R, 0}, {0, GA_DOTS, BIND_RIGHT, GD_RIGHT}},     // R + right
    {0x1f75531e44023390ull, {0, GA_RECT, BIND_R, 0}, {0, GA_DOTS, BIND_UP, GD_UP}},           // R + up
    {0x1df27279bf4ad0cdull, {0, GA_CIRCLE, BIND_X, 0}, {0, GA_DOTS, BIND_UP, -1}},            // X + d-pad
    {0x5d34bc4238162cf7ull, {0, GA_CIRCLE, BIND_PLUS, 0}, {0, GA_RECT, BIND_R, 0}},           // Plus / R
    {0x5e108d030dea71deull, {0, GA_RECT, BIND_R, 0}, {0, GA_DOTS, BIND_DOWN, GD_DOWN}},       // R + down
    {0x8d843583d7c92c9aull, {0, GA_CIRCLE, BIND_X, 0}, {0, GA_DOTS, BIND_UP, GD_UP}},         // X + up
    {0x50d9e53d1cb406b0ull, {0, GA_RECT, BIND_R, 0}, {0, GA_DOTS, BIND_LEFT, GD_LEFT}},       // R + left
    {0xcdccb6e98703d822ull, {0, GA_CIRCLE, BIND_PLUS, 0}, {0, GA_TRIGGER, BIND_ZR, 0}},       // Plus / ZR
    {0xfbe329e555528a72ull, {0, GA_RECT, BIND_L, 0}, {0, GA_RECT, BIND_R, 0}},                // L + R
    {0x3c80068583bfadc1ull, {0, GA_CIRCLE, -1, 0}, {0, GA_CIRCLE, BIND_X, 0}},                // motion / X
    {0xe8da0744379a5ca4ull, {0, GA_TRIGGER, BIND_ZR, 0}, {0, GA_CIRCLE, BIND_A, 0}},          // ZR / A
    {0xfea00ff7e0008bfaull, {0, GA_RECT, BIND_L, 0}, {0, GA_CIRCLE, BIND_B, 0}},              // L / B
    {0x25a2fb7ae4114298ull, {0, GA_RECT, BIND_L, 0}, {0, GA_TRIGGER, BIND_ZL, 0}},            // L / ZL
};
#define N_WIDE ((int)(sizeof k_wide / sizeof *k_wide))

// Origami King's button pictures (romfs ui/cmn/Wdw_AccessGodHand: the 1000-Fold Arms prompts - A, ZL, ZR, ZL and ZR
// together, and pressed: A with a red arrow, ZL and ZR side by side with one or both pressed; the left stick, with a red
// arrow each way -, ui/field/Bln_FishOn: the fishing bubble's A, 8 levels: its smaller ones made again from the redrawn
// one). Its other prompts are text (the button font, below). FNV-1a of level 0 as linear blocks
// (private/tools/art_dump prints it), the format (GF_*: BC5 - the shade and the alpha - or BC3 sRGB), and the buttons
// in it left to right. Ids after the two-button icons' (N_ICONS + N_WIDE + i). A stick stays a stick on every
// controller; with keys it becomes the four keys that move it.
typedef struct { uint64_t hash; uint16_t w, h; uint8_t fmt, n; GameIcon b[2]; } PicIcon;
#define PIC_A {0, GA_CIRCLE, BIND_A, 0}
#define PIC_ZL {0, GA_TRIGGER, BIND_ZL, 0}
#define PIC_ZR {0, GA_TRIGGER, BIND_ZR, 0}
#define PIC_LS {0, GA_STICK, BIND_LSTICK, 0}
static const PicIcon k_pics[] = {
    {0x6338d5c9b59ac65cull, 272, 144, GF_BC5, 1, {PIC_A}},          // Access_ButtonA
    {0x6c32f36ad5f45cb2ull, 272, 144, GF_BC3, 1, {PIC_A}},          // Access_ButtonA_Push
    {0x18932b25d7035bffull, 272, 144, GF_BC5, 1, {PIC_ZL}},         // Access_ButtonZL
    {0x6d955886b8acdc48ull, 272, 144, GF_BC5, 2, {PIC_ZL, PIC_ZR}}, // Access_ButtonZL_Push (both, one pressed)
    {0x7ba6a34fc3630cf1ull, 272, 144, GF_BC5, 1, {PIC_ZR}},         // Access_ButtonZR
    {0xccf2db5126a1a056ull, 272, 144, GF_BC5, 2, {PIC_ZL, PIC_ZR}}, // Access_ButtonZR_Push (both, one pressed)
    {0xa5bd72570669d462ull, 272, 144, GF_BC5, 2, {PIC_ZL, PIC_ZR}}, // Access_ButtonZLZR
    {0x16b5dab910e3c748ull, 272, 144, GF_BC5, 2, {PIC_ZL, PIC_ZR}}, // Access_ButtonZLZR_Push
    {0x13ef3cd554b88eefull, 272, 144, GF_BC5, 1, {PIC_LS}},         // Access_StickL
    {0x10c691956cefe6e7ull, 128, 128, GF_BC5, 1, {PIC_LS}},         // Access_StickL_Big
    {0xe810975bf1168e22ull, 272, 144, GF_BC3, 1, {PIC_LS}},         // Access_StickL_Down
    {0x59b7cefb48caab23ull, 272, 144, GF_BC3, 1, {PIC_LS}},         // Access_StickL_Left
    {0x6baf827a4bd6a47dull, 272, 144, GF_BC3, 1, {PIC_LS}},         // Access_StickL_LeftDown
    {0x0e997df5631f8784ull, 272, 144, GF_BC3, 1, {PIC_LS}},         // Access_StickL_LeftUp
    {0x4586ba9c1166f443ull, 272, 144, GF_BC3, 1, {PIC_LS}},         // Access_StickL_Right
    {0x8304aee40e512f39ull, 272, 144, GF_BC3, 1, {PIC_LS}},         // Access_StickL_RightDown
    {0xfeacbe44f49b4defull, 272, 144, GF_BC3, 1, {PIC_LS}},         // Access_StickL_RightUp
    {0x41df93900f63b426ull, 272, 144, GF_BC3, 1, {PIC_LS}},         // Access_StickL_Up
    {0x7dad6b536f32e530ull, 240, 240, GF_BC3, 1, {PIC_A}},          // FishOn_Button (8 levels)
};
#define N_PICS ((int)(sizeof k_pics / sizeof *k_pics))
#define PIC_ID0 (N_ICONS + N_WIDE)
static uint8_t *g_pic_rgba[N_PICS];  // each picture's level 0 as last drawn (its smaller levels are made from it)

const char *const g_icons_names[ICONS_COUNT] = {"auto", "switch", "xbox", "playstation", "keyboard", "wii", "gamecube"};
static const char *const k_set_names[ICONS_COUNT] = {"", "Switch", "Xbox", "PlayStation", "keyboard", "Wii Remote", "GameCube"};

static int log_on(void) {  // LARECOMP_LOG_GLYPHS=1: the icons found and what they became
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_LOG_GLYPHS") ? 1 : 0;
    return on;
}

// ------------------------------------------------------------------ which set, by what was used last
static _Atomic int g_dev = -1;            // GLYPH_DEV_*, -1: nothing used yet
static _Atomic uint32_t g_gen = 1;
static _Atomic int g_set = ICONS_SWITCH;  // the set shown (Auto resolved)

void glyphs_note_device(int dev) { g_dev = dev; }
int glyphs_last_device(void) { return g_dev; }

// A controller's set: its family's (bindings.c: Xbox, PlayStation); of the rest, a Switch controller keeps the
// game's own, and an unnamed one (most PC pads) is shown as an Xbox controller
static int pad_set(void) {
    extern int input_pad_family(void), input_pad_type(void);  // runtime/hle/input.c
    if (bind_gamecube_active()) return ICONS_GAMECUBE;  // (the GameCube layout: bindings.c)
    int f = input_pad_family(), t = input_pad_type();
    if (f == 1) return ICONS_XBOX;
    if (f == 2) return ICONS_PLAYSTATION;
    if (t < 0) return ICONS_SWITCH;  // (LARECOMP_PAD_TYPE=nintendo, or none)
    return t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO || t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT ||
           t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT || t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR
               ? ICONS_SWITCH : ICONS_XBOX;
}

static int resolve_set(void) {
    int s = g_settings.button_icons;
    if (s > ICONS_AUTO && s < ICONS_COUNT) return s;
    extern int input_pad_type(void);
    int d = g_dev;
    if (d < 0) d = input_pad_type() >= 0 ? GLYPH_DEV_PAD : GLYPH_DEV_KEYS;  // (nothing pressed yet: a controller if one is there)
    return d == GLYPH_DEV_KEYS ? ICONS_KEYBOARD : d == GLYPH_DEV_WII ? ICONS_WII : pad_set();
}

int glyphs_current(void) { return g_set; }
uint32_t glyph_generation(void) { return g_gen; }

// What each Switch button is pressed with now (glyphs_frame), on a controller and with keys: its binding - but in
// the game's menus (game_in_play false: runtime/hle/input.c's menu face buttons and menu keys) A / B / X / Y are the
// controller's face buttons labeled so (bind_label_host; Face buttons: Labels), and a button a menu key means shows
// that key (Enter A, Esc B, Delete Minus, Q / E the pause screen's pages - L / R -, the arrows the d-pad: issue #32, Shift / F were
// shown for the pages); of the rest, one whose key means another button there (Space: A) shows none (the game's own),
// and so does a mouse button or the wheel while the mouse is the menus' pointer (input.c input_mouse_to_game: Prime's;
// TTYD's menus don't take the mouse, so its clicks are their bindings everywhere), and a stick's keys leave out the
// menu keys (the arrows, the right stick's by default, are the d-pad there). TTYD's play isn't known yet (game.c
// game_in_play): all of it is menus, to input.c and here alike.
// The game's paused messages (an item's "acquired" text: game_message_screen) count as play: their text says what
// to press in play ("Press [Y] to activate Morph Ball mode" showed the button labeled Y - a PlayStation controller's
// triangle - where morphing is the left button, square; issue #52). input.c lets the A-labeled button confirm there too.
static int16_t g_pad_now[BIND_PAD_COUNT], g_key_now[BIND_PAD_COUNT], g_mod_now[BIND_PAD_COUNT][BIND_MODS];
static _Atomic bool g_now_set;  // (before the first glyphs_frame an icon stays the game's; that frame redraws it)
static bool g_menu_now;          // (the game's menus: what the keys mean there)
extern int input_menu_key(int sc);  // runtime/hle/input.c
extern bool input_mouse_to_game(void);

void glyphs_frame(void) {  // what the icons depend on: the set, the bindings, menu or play; changed -> redraw
    extern bool game_in_play(void), game_message_screen(void);  // runtime/hle/game.c
    static uint64_t sig;
    int set = resolve_set();
    bool menu = !game_in_play() && !game_message_screen();
    static int menu_for[BIND_PAD_COUNT];  // the first menu key meaning each button (Enter before Space: their scancodes)
    static bool menu_for_set;
    if (!menu_for_set) {
        menu_for_set = true;
        for (int sc = SDL_SCANCODE_COUNT - 1; sc > 0; sc--)
            if (input_menu_key(sc) >= 0 && input_menu_key(sc) < BIND_PAD_COUNT) menu_for[input_menu_key(sc)] = sc;
    }
    // A and B: the keyboard's Menus: accept / back bindings (Space / Left Alt by default), as they are now
    for (int i = 0; i < 2; i++) {
        int k = g_bind_key[i ? BIND_MENU_BACK : BIND_MENU_ACCEPT];
        if (k > 0 && k < SDL_SCANCODE_COUNT) menu_for[i ? BIND_B : BIND_A] = k;
    }
    int16_t pad_now[BIND_PAD_COUNT], key_now[BIND_PAD_COUNT], mod_now[BIND_PAD_COUNT][BIND_MODS] = {{0}};
    for (int i = 0; i < BIND_PAD_COUNT; i++) {
        pad_now[i] = menu && (g_settings.face_buttons == FACE_LABELS || bind_gamecube_active()) && i <= BIND_Y
                         ? (int16_t)bind_label_host(i) : g_bind_pad[i];
        int k = g_bind_key[i];
        if (menu && menu_for[i]) k = menu_for[i];
        else if (menu && input_menu_key(k) >= 0) k = 0;  // (none: the game's own icon)
        else if (k >= BIND_MOUSE_LEFT && k <= BIND_WHEEL_DOWN && !input_mouse_to_game()) k = 0;  // (the menus' pointer)
        else memcpy(mod_now[i], g_bind_key_mod[i], sizeof mod_now[i]);  // (a combo: E + 1)
        key_now[i] = (int16_t)k;
    }
    uint64_t h = 0xcbf29ce484222325ull;
#define MIX(v) (h = (h ^ (uint64_t)(v)) * 0x100000001b3ull)
    MIX(set), MIX(menu);
    for (int i = 0; i < BIND_PAD_COUNT; i++) MIX(pad_now[i]), MIX(key_now[i]), MIX(mod_now[i][0]), MIX(mod_now[i][1]);
    for (int i = BIND_PAD_COUNT; i < BIND_KEY_COUNT; i++) MIX(g_bind_key[i]), MIX(g_bind_key_mod[i][0]), MIX(g_bind_key_mod[i][1]);
#undef MIX
    static int logged = -1;  // (the play log says which set is shown, as it changes: bug reports)
    if (set != logged) {
        LOG("[glyphs] button icons: %s (setting %s, last used %s)\n", k_set_names[set],
            g_icons_names[g_settings.button_icons >= 0 && g_settings.button_icons < ICONS_COUNT ? g_settings.button_icons : 0],
            g_dev == GLYPH_DEV_KEYS ? "keys" : g_dev == GLYPH_DEV_WII ? "Wii Remote" : g_dev == GLYPH_DEV_PAD ? "controller" : "nothing");
        logged = set;
    }
    if (h != sig) {
        if (sig && log_on()) LOG("[glyphs] button icons: %s%s\n", k_set_names[set], menu ? " (menus)" : "");
        sig = h;
        g_set = set;
        g_menu_now = menu;
        memcpy(g_pad_now, pad_now, sizeof pad_now);
        memcpy(g_key_now, key_now, sizeof key_now);
        memcpy(g_mod_now, mod_now, sizeof mod_now);
        g_now_set = true;
        g_gen++;
    }
}

// ------------------------------------------------------------------ what to draw
static void text(GaSpec *s, const char *t) { s->sym = GS_TEXT; snprintf(s->text, sizeof s->text, "%s", t); }

// a controller button (an SDL_GamepadButton or a trigger) in a set's own marks
static void pad_symbol(GaSpec *s, int host, int set) {
    if (set == ICONS_GAMECUBE) switch (host) {  // (SDL's positions on a GameCube controller: bindings.c; its L / R
                                                 // as triggers or their clicks alike; Switch 2's ZL, Home, Capture, C)
    case SDL_GAMEPAD_BUTTON_SOUTH: text(s, "A"); return;
    case SDL_GAMEPAD_BUTTON_EAST: text(s, "X"); return;
    case SDL_GAMEPAD_BUTTON_WEST: text(s, "B"); return;
    case SDL_GAMEPAD_BUTTON_NORTH: text(s, "Y"); return;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: text(s, "Z"); return;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: text(s, "ZL"); return;
    case SDL_GAMEPAD_BUTTON_START: text(s, "Start"); return;
    case SDL_GAMEPAD_BUTTON_MISC3: case PADB_LTRIGGER: text(s, "L"); return;
    case SDL_GAMEPAD_BUTTON_MISC4: case PADB_RTRIGGER: text(s, "R"); return;
    case SDL_GAMEPAD_BUTTON_MISC2: text(s, "C"); return;
    case SDL_GAMEPAD_BUTTON_MISC1: text(s, "Cap"); return;
    case SDL_GAMEPAD_BUTTON_GUIDE: text(s, "Home"); return;
    default: break;  // (the d-pad: as any controller's)
    }
    switch (host) {
    case SDL_GAMEPAD_BUTTON_SOUTH: if (set == ICONS_PLAYSTATION) s->sym = GS_CROSS; else text(s, set == ICONS_XBOX ? "A" : "B"); return;
    case SDL_GAMEPAD_BUTTON_EAST: if (set == ICONS_PLAYSTATION) s->sym = GS_RING; else text(s, set == ICONS_XBOX ? "B" : "A"); return;
    case SDL_GAMEPAD_BUTTON_WEST: if (set == ICONS_PLAYSTATION) s->sym = GS_SQUARE; else text(s, set == ICONS_XBOX ? "X" : "Y"); return;
    case SDL_GAMEPAD_BUTTON_NORTH: if (set == ICONS_PLAYSTATION) s->sym = GS_TRIANGLE; else text(s, set == ICONS_XBOX ? "Y" : "X"); return;
    case SDL_GAMEPAD_BUTTON_BACK: if (set == ICONS_SWITCH) text(s, "-"); else s->sym = set == ICONS_XBOX ? GS_VIEW : GS_SHARE; return;
    case SDL_GAMEPAD_BUTTON_START: if (set == ICONS_SWITCH) text(s, "+"); else s->sym = GS_MENU; return;
    case SDL_GAMEPAD_BUTTON_GUIDE: text(s, set == ICONS_PLAYSTATION ? "PS" : "Home"); return;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: text(s, set == ICONS_PLAYSTATION ? "L3" : "LS"); return;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: text(s, set == ICONS_PLAYSTATION ? "R3" : "RS"); return;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: text(s, set == ICONS_PLAYSTATION ? "L1" : set == ICONS_XBOX ? "LB" : "L"); return;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: text(s, set == ICONS_PLAYSTATION ? "R1" : set == ICONS_XBOX ? "RB" : "R"); return;
    case PADB_LTRIGGER: text(s, set == ICONS_PLAYSTATION ? "L2" : set == ICONS_XBOX ? "LT" : "ZL"); return;
    case PADB_RTRIGGER: text(s, set == ICONS_PLAYSTATION ? "R2" : set == ICONS_XBOX ? "RT" : "ZR"); return;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: s->sym = GS_DPAD, s->dir = GD_UP; return;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: s->sym = GS_DPAD, s->dir = GD_DOWN; return;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: s->sym = GS_DPAD, s->dir = GD_LEFT; return;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: s->sym = GS_DPAD, s->dir = GD_RIGHT; return;
    case SDL_GAMEPAD_BUTTON_MISC1: text(s, set == ICONS_PLAYSTATION ? "Mic" : set == ICONS_XBOX ? "Shr" : "Cap"); return;
    case SDL_GAMEPAD_BUTTON_TOUCHPAD: text(s, "Pad"); return;
    case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1: text(s, "P1"); return;
    case SDL_GAMEPAD_BUTTON_LEFT_PADDLE1: text(s, "P3"); return;
    case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2: text(s, "P2"); return;
    case SDL_GAMEPAD_BUTTON_LEFT_PADDLE2: text(s, "P4"); return;
    default: text(s, "?"); return;
    }
}

// a key's label as short as a key's top has room for
static void key_label(char *out, size_t n, int sc) {
    static const struct { int sc; const char *t; } names[] = {
        {SDL_SCANCODE_RETURN, "Enter"}, {SDL_SCANCODE_SPACE, "Space"}, {SDL_SCANCODE_ESCAPE, "Esc"},
        {SDL_SCANCODE_TAB, "Tab"}, {SDL_SCANCODE_BACKSPACE, "Bksp"}, {SDL_SCANCODE_LSHIFT, "Shift"},
        {SDL_SCANCODE_RSHIFT, "Shift"}, {SDL_SCANCODE_LCTRL, "Ctrl"}, {SDL_SCANCODE_RCTRL, "Ctrl"},
        {SDL_SCANCODE_LALT, "Alt"}, {SDL_SCANCODE_RALT, "Alt"}, {SDL_SCANCODE_LGUI, "Win"}, {SDL_SCANCODE_RGUI, "Win"},
        {SDL_SCANCODE_CAPSLOCK, "Caps"}, {SDL_SCANCODE_DELETE, "Del"}, {SDL_SCANCODE_INSERT, "Ins"},
        {SDL_SCANCODE_HOME, "Home"}, {SDL_SCANCODE_END, "End"}, {SDL_SCANCODE_PAGEUP, "PgUp"},
        {SDL_SCANCODE_PAGEDOWN, "PgDn"}, {SDL_SCANCODE_KP_ENTER, "Ent"}, {SDL_SCANCODE_GRAVE, "`"},
        {SDL_SCANCODE_PRINTSCREEN, "PrtSc"}, {SDL_SCANCODE_SCROLLLOCK, "ScrLk"}, {SDL_SCANCODE_PAUSE, "Pause"},
        {SDL_SCANCODE_NUMLOCKCLEAR, "Num"}, {SDL_SCANCODE_MENU, "Menu"},
    };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (names[i].sc == sc) { snprintf(out, n, "%s", names[i].t); return; }
    const char *nm = SDL_GetScancodeName((SDL_Scancode)sc);
    if (!nm || !*nm) { snprintf(out, n, "?"); return; }
    if (!strncmp(nm, "Keypad ", 7)) { snprintf(out, n, "KP%s", nm + 7); return; }  // "Keypad 1" -> "KP1"
    snprintf(out, n, "%s", nm);
}

// a key in a combo's label: at most `max` characters
static void short_label(char *out, size_t n, int key, int max) {
    static const struct { int k; const char *t; } names[] = {
        {BIND_MOUSE_LEFT, "LMB"}, {BIND_MOUSE_RIGHT, "RMB"}, {BIND_MOUSE_MIDDLE, "MMB"}, {BIND_MOUSE_X1, "M4"},
        {BIND_MOUSE_X2, "M5"}, {BIND_WHEEL_UP, "WhU"}, {BIND_WHEEL_DOWN, "WhD"}, {SDL_SCANCODE_UP, "^"},
        {SDL_SCANCODE_DOWN, "v"}, {SDL_SCANCODE_LEFT, "<"}, {SDL_SCANCODE_RIGHT, ">"}, {SDL_SCANCODE_LSHIFT, "Sh"},
        {SDL_SCANCODE_RSHIFT, "Sh"}, {SDL_SCANCODE_LCTRL, "Ctl"}, {SDL_SCANCODE_RCTRL, "Ctl"}, {SDL_SCANCODE_SPACE, "Spc"},
        {SDL_SCANCODE_RETURN, "Ent"},
    };
    char l[16] = "?";
    bool named = false;
    for (size_t i = 0; i < sizeof names / sizeof *names && !named; i++)
        if (names[i].k == key) snprintf(l, sizeof l, "%s", names[i].t), named = true;
    if (!named && key > 0 && key < SDL_SCANCODE_COUNT) key_label(l, sizeof l, key);
    snprintf(out, n, "%.*s", max, l);
}

// a combo (the keys held, then `key`) on one key's top: "E+1", "Sh+F" - the held keys cut to one character if the
// whole is too long ("C+S+1")
static void combo_label(char *out, size_t n, int key, const int16_t *mods) {
    for (int pass = 0; pass < 2; pass++) {
        size_t at = 0;
        char l[16];
        for (int m = 0; m < BIND_MODS; m++)
            if (mods[m]) short_label(l, sizeof l, mods[m], pass ? 1 : 3), at += (size_t)snprintf(out + at, at < n ? n - at : 0, "%s+", l);
        short_label(l, sizeof l, key, 3);
        at += (size_t)snprintf(out + at, at < n ? n - at : 0, "%s", l);
        if (at < n) return;
    }
}

// a key or mouse button (a keyboard binding value), with the keys held with it (mods: a combo, or NULL): false if
// none is bound
static bool key_symbol(GaSpec *s, int key, const int16_t *mods) {
    if (key > 0 && mods && mods[0]) {
        s->sym = GS_KEY;
        combo_label(s->text, sizeof s->text, key, mods);
        return true;
    }
    switch (key) {
    case 0: return false;
    case BIND_MOUSE_LEFT: s->sym = GS_MOUSE, s->dir = GM_LEFT; return true;
    case BIND_MOUSE_RIGHT: s->sym = GS_MOUSE, s->dir = GM_RIGHT; return true;
    case BIND_MOUSE_MIDDLE: s->sym = GS_MOUSE, s->dir = GM_MIDDLE; return true;
    case BIND_WHEEL_UP: s->sym = GS_MOUSE, s->dir = GM_WHEEL_UP; return true;
    case BIND_WHEEL_DOWN: s->sym = GS_MOUSE, s->dir = GM_WHEEL_DOWN; return true;
    case BIND_MOUSE_X1: s->sym = GS_KEY, snprintf(s->text, sizeof s->text, "M4"); return true;
    case BIND_MOUSE_X2: s->sym = GS_KEY, snprintf(s->text, sizeof s->text, "M5"); return true;
    case SDL_SCANCODE_UP: s->sym = GS_ARROW_KEY, s->dir = GD_UP; return true;
    case SDL_SCANCODE_DOWN: s->sym = GS_ARROW_KEY, s->dir = GD_DOWN; return true;
    case SDL_SCANCODE_LEFT: s->sym = GS_ARROW_KEY, s->dir = GD_LEFT; return true;
    case SDL_SCANCODE_RIGHT: s->sym = GS_ARROW_KEY, s->dir = GD_RIGHT; return true;
    default:
        if (key < 0 || key >= SDL_SCANCODE_COUNT) return false;
        s->sym = GS_KEY;
        key_label(s->text, sizeof s->text, key);
        return true;
    }
}

// four keys standing in for a stick or the d-pad (labels: one or two chars; the arrow keys "^" "v" "<" ">", drawn as
// arrows): up, left, down, right
// (a combo's key: the first held key's first character before it, "E1" for E + 1)
static void keys4_of(GaSpec *s, const int k[4], const int16_t *const mods[4]) {
    s->sym = GS_KEYS4;
    for (int i = 0; i < 4; i++) {
        char l[16];
        if (k[i] > 0 && mods[i] && mods[i][0]) {
            char m[4];
            short_label(m, sizeof m, mods[i][0], 1);
            short_label(l + 1, sizeof l - 1, k[i], 1);
            l[0] = m[0];
        } else if (k[i] == SDL_SCANCODE_UP || k[i] == SDL_SCANCODE_DOWN || k[i] == SDL_SCANCODE_LEFT || k[i] == SDL_SCANCODE_RIGHT)
            snprintf(l, sizeof l, "%s", k[i] == SDL_SCANCODE_UP ? "^" : k[i] == SDL_SCANCODE_DOWN ? "v" : k[i] == SDL_SCANCODE_LEFT ? "<" : ">");
        else if (k[i] > 0 && k[i] < SDL_SCANCODE_COUNT) key_label(l, sizeof l, k[i]);
        else snprintf(l, sizeof l, " ");
        snprintf(s->keys[i], sizeof s->keys[i], "%.2s", l);
    }
}
// a stick's four bindings; in menus without the menu keys (the arrows there are the d-pad). False: none left.
static bool keys4(GaSpec *s, int up, int left, int down, int right) {
    int k[4] = {g_bind_key[up], g_bind_key[left], g_bind_key[down], g_bind_key[right]};
    const int16_t *const m[4] = {g_bind_key_mod[up], g_bind_key_mod[left], g_bind_key_mod[down], g_bind_key_mod[right]};
    bool any = false;
    for (int i = 0; i < 4; i++) {
        if (g_menu_now && input_menu_key(k[i]) >= 0) k[i] = 0;
        any |= k[i] > 0 && k[i] < SDL_SCANCODE_COUNT;
    }
    if (any) keys4_of(s, k, m);
    return any;
}

// The icon's own label in the Switch set, to tell whether a Switch controller's icon would change at all
static const char *const k_switch_label[BIND_PAD_COUNT] = {"A", "B", "X", "Y", "LS", "RS", "L", "R", "ZL", "ZR", "+", "-"};

// What icon `ic` becomes in `set`; false: the game's own stays
static bool icon_spec(const GameIcon *ic, int set, GaSpec *s) {
    memset(s, 0, sizeof *s);
    // the sticks are the sticks on every controller; with keys, the four keys that stand in for one (the right
    // stick's, the arrows by default, rather than the mouse: its prompts are in menus - the map -, where the mouse
    // is let go; in menus the arrows are the d-pad, so there the right stick keeps the game's icon)
    if (ic->shape == GA_STICK) {
        if (set != ICONS_KEYBOARD) return false;
        if (ic->extra == 1) return key_symbol(s, g_key_now[ic->input], g_mod_now[ic->input]);  // (pressing it in)
        if (ic->input == BIND_LSTICK) return keys4(s, BIND_LS_UP, BIND_LS_LEFT, BIND_LS_DOWN, BIND_LS_RIGHT);
        return keys4(s, BIND_RS_UP, BIND_RS_LEFT, BIND_RS_DOWN, BIND_RS_RIGHT);
    }
    if (ic->shape == GA_DOTS && ic->extra < 0) {  // the d-pad as a whole: its four keys, or a d-pad
        if (set == ICONS_SWITCH) return false;
        if (set == ICONS_KEYBOARD) {
            const int k[4] = {g_key_now[BIND_UP], g_key_now[BIND_LEFT], g_key_now[BIND_DOWN], g_key_now[BIND_RIGHT]};
            const int16_t *const m[4] = {g_mod_now[BIND_UP], g_mod_now[BIND_LEFT], g_mod_now[BIND_DOWN], g_mod_now[BIND_RIGHT]};
            keys4_of(s, k, m);
            return true;
        }
        s->sym = GS_DPAD, s->dir = -1;  // (no arm lit)
        return true;
    }
    if (set == ICONS_KEYBOARD) return key_symbol(s, g_key_now[ic->input], g_mod_now[ic->input]);
    if (set == ICONS_WII) {  // (input.c wiimote_buttons: + = X, 2 = Plus, 1 = Minus, C = Y, Z = ZL; A, B and the
                             // d-pad are themselves; L, R and ZR have nothing)
        if (ic->shape == GA_DOTS) { s->sym = GS_DPAD, s->dir = ic->extra; return true; }  // (the remote's cross)
        const char *w = ic->input == BIND_X ? "+" : ic->input == BIND_Y ? "C" : ic->input == BIND_ZL ? "Z" :
                        ic->input == BIND_A ? "A" : ic->input == BIND_B ? "B" : ic->input == BIND_PLUS ? "2" :
                        ic->input == BIND_MINUS ? "1" : NULL;
        if (!w || !strcmp(w, k_switch_label[ic->input])) return false;
        text(s, w);
        return true;
    }
    int host = g_pad_now[ic->input];
    if (ic->shape == GA_DOTS) {  // the d-pad as a Joy-Con's four buttons, the one meant lit
        int dir = host == SDL_GAMEPAD_BUTTON_DPAD_UP ? GD_UP : host == SDL_GAMEPAD_BUTTON_DPAD_DOWN ? GD_DOWN :
                  host == SDL_GAMEPAD_BUTTON_DPAD_LEFT ? GD_LEFT : host == SDL_GAMEPAD_BUTTON_DPAD_RIGHT ? GD_RIGHT : -1;
        if (set == ICONS_SWITCH && dir >= 0) {  // (rebound to another direction: that one lit)
            if (dir == ic->extra) return false;
            s->sym = GS_DOT, s->dir = dir;
            return true;
        }
        pad_symbol(s, host, set);  // (an Xbox / PlayStation d-pad, or the button it's bound to)
        return true;
    }
    pad_symbol(s, host, set);
    if (set == ICONS_SWITCH && s->sym == GS_TEXT && !strcmp(s->text, k_switch_label[ic->input])) return false;
    return true;
}

// ------------------------------------------------------------------ the textures
static uint64_t fnv(const uint8_t *p, uint64_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static int pic_format(uint32_t format) {  // an NVN format -> GF_*, -1: not one the pictures come in
    return format == 0x47 || format == 0x48 ? GF_BC3 : format == 0x4B ? GF_BC5 : -1;
}

bool glyph_candidate(uint32_t w, uint32_t h, uint32_t format) {
    int f = pic_format(format);
    for (int i = 0; i < N_PICS && f >= 0; i++)
        if (k_pics[i].w == w && k_pics[i].h == h && k_pics[i].fmt == f) return true;
    return false;
}

int glyph_match(uint32_t w, uint32_t h, uint32_t format, uint32_t levels, const uint8_t *lin, uint64_t size) {
    if (glyph_candidate(w, h, format) && size == (uint64_t)w * h) {  // (BC3, BC5: a byte a texel)
        uint64_t f = fnv(lin, size);
        for (int i = 0; i < N_PICS; i++)
            if (k_pics[i].hash == f) return PIC_ID0 + i;
        return -1;
    }
    if (format == 0x4E && w == 128 && h == 36 && levels == 1 && size == 4608) {  // (two buttons: k_wide)
        uint64_t f = fnv(lin, size);
        for (int i = 0; i < N_WIDE; i++)
            if (k_wide[i].hash == f) return N_ICONS + i;
        if (log_on()) LOG("[glyphs] a 128 x 36 BC7 image that isn't a known two-button icon: %016llx\n", (unsigned long long)f);
        return -1;
    }
    if (w == 36 && h == 36 && (format != 0x4E || levels != 1 || size != 1296) && log_on())
        LOG("[glyphs] a 36 x 36 image not checked: format %#x, %u levels, %llu bytes\n", format, levels,
            (unsigned long long)size);
    if (format != 0x4E || w != 36 || h != 36 || levels != 1 || size != 1296) return -1;  // (BC7 sRGB, 36 x 36)
    uint64_t f = fnv(lin, size);
    int lo = 0, hi = N_ICONS - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (k_icons[m].hash == f) return m;
        if (k_icons[m].hash < f) lo = m + 1;
        else hi = m - 1;
    }
    if (log_on()) LOG("[glyphs] a 36 x 36 BC7 image that isn't a known button icon: %016llx\n", (unsigned long long)f);
    return -1;
}

static const uint8_t *font(void) {  // Baloo 2 SemiBold (the menus' font, shipped with the game)
    static uint8_t *data;
    static bool tried;
    if (tried) return data;
    tried = true;
    char path[1024];
    if (!rt_resource("Baloo2-SemiBold.ttf", "third_party/fonts/Baloo2/Baloo2-SemiBold.ttf", path, sizeof path)) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc(n > 0 ? (size_t)n : 1);
    if (n <= 0 || fread(data, 1, (size_t)n, f) != (size_t)n) free(data), data = NULL;
    fclose(f);
    if (!data) LOG("[glyphs] can't read %s: button icons drawn without labels\n", path);
    return data;
}

// A 36 x 36 part of a 128 x 36 image (block column bx0 .. bx0 + 8), out of / into its linear BC7 blocks
static void wide_part(uint8_t *lin, uint8_t part[1296], int bx0, bool put) {
    for (int by = 0; by < 9; by++) {
        uint8_t *row = lin + by * 512 + bx0 * 16;
        if (put) memcpy(row, part + by * 144, 144);
        else memcpy(part + by * 144, row, 144);
    }
}

// a two-button image (k_wide) drawn again: each button as the icon it is; on keys, X + a d-pad direction is the one key
// bound to it (the beam / visor shortcuts - X held and that direction: BIND_BEAM_*, Power up, Wave right, Ice down,
// Plasma left), and X + the whole d-pad their four, in the middle of the image with the rest cleared
static bool wide_redraw(const WideIcon *wi, uint8_t *lin, int set) {
    static const int beam_of[4] = {BIND_BEAM_POWER, BIND_BEAM_ICE, BIND_BEAM_PLASMA, BIND_BEAM_WAVE};  // (GD_ order)
    uint8_t part[1296];
    GaSpec s;
    if (set == ICONS_KEYBOARD && wi->l.input == BIND_X && wi->r.shape == GA_DOTS) {
        bool one = false;
        memset(&s, 0, sizeof s);
        if (wi->r.extra >= 0 && wi->r.extra < 4) {
            int slot = beam_of[wi->r.extra];
            one = key_symbol(&s, g_bind_key[slot], g_bind_key_mod[slot]);
        } else {
            const int k[4] = {g_bind_key[BIND_BEAM_POWER], g_bind_key[BIND_BEAM_PLASMA], g_bind_key[BIND_BEAM_ICE],
                              g_bind_key[BIND_BEAM_WAVE]};
            const int16_t *const m[4] = {g_bind_key_mod[BIND_BEAM_POWER], g_bind_key_mod[BIND_BEAM_PLASMA],
                                         g_bind_key_mod[BIND_BEAM_ICE], g_bind_key_mod[BIND_BEAM_WAVE]};
            one = k[0] && k[1] && k[2] && k[3];
            if (one) keys4_of(&s, k, m);
        }
        if (one) {
            wide_part(lin, part, 2, false);  // (drawn on the X button: its colors)
            glyph_art_render(part, 36, 36, wi->l.shape, 0, &s, font());
            static const uint8_t clear[16] = {0x40};  // (BC7 mode 6, all zero: transparent)
            for (int i = 0; i < 4608; i += 16) memcpy(lin + i, clear, 16);
            wide_part(lin, part, 12, true);  // (pixels 48-83: the middle)
            return true;
        }
    }
    bool any = false;
    for (int side = 0; side < 2; side++) {
        const GameIcon *ic = side ? &wi->r : &wi->l;
        if (ic->input < 0 || !icon_spec(ic, set, &s)) continue;
        wide_part(lin, part, side ? 21 : 2, false);
        if (glyph_art_render(part, 36, 36, ic->shape, ic->extra, &s, font())) wide_part(lin, part, side ? 21 : 2, true), any = true;
    }
    return any;
}

// a picture (k_pics) drawn again for the controller in use: each button in it as the icon it is
static bool pic_redraw(int i, uint8_t *lin, uint32_t w, uint32_t h) {
    const PicIcon *pi = &k_pics[i];
    int set = g_set;
    GaPart parts[2];
    bool any = false;
    memset(parts, 0, sizeof parts);
    for (int k = 0; k < pi->n; k++) {
        bool on = icon_spec(&pi->b[k], set, &parts[k].s);
        parts[k].shape = pi->b[k].shape, parts[k].keep = pi->b[k].shape != GA_STICK, parts[k].skip = !on;
        any |= on;
    }
    free(g_pic_rgba[i]), g_pic_rgba[i] = NULL;
    if (!any || w != pi->w || h != pi->h) return false;
    uint8_t *rgba = glyph_blocks_decode(lin, (int)w, (int)h, pi->fmt), *was = rgba ? malloc((size_t)w * h * 4) : NULL;
    if (!was) { free(rgba); return false; }
    memcpy(was, rgba, (size_t)w * h * 4);
    int r = glyph_art_picture(rgba, (int)w, (int)h, parts, pi->n, font());
    if (r > 0) glyph_blocks_encode(rgba, was, lin, (int)w, (int)h, pi->fmt), g_pic_rgba[i] = rgba;
    else free(rgba);
    free(was);
    if (log_on() || r <= 0)
        LOG("[glyphs] picture %016llx (%s%s%s) %s for %s\n", (unsigned long long)pi->hash, bind_input_name(pi->b[0].input),
            pi->n > 1 ? " / " : "", pi->n > 1 ? bind_input_name(pi->b[1].input) : "",
            r > 0 ? "drawn" : r < 0 ? "left: not the buttons expected" : "left", k_set_names[set]);
    return r > 0;
}

void glyph_redraw_level(int id, uint32_t lv, uint8_t *lin, uint32_t w, uint32_t h) {
    int i = id - PIC_ID0;
    if (i < 0 || i >= N_PICS || !lv || !g_pic_rgba[i]) return;
    glyph_art_mip(g_pic_rgba[i], k_pics[i].w, k_pics[i].h, (int)lv, lin, (int)w, (int)h, k_pics[i].fmt);
}

bool glyph_redraw(int id, uint8_t *lin, uint32_t w, uint32_t h) {
    if (id >= PIC_ID0 && id < PIC_ID0 + N_PICS) return g_now_set && pic_redraw(id - PIC_ID0, lin, w, h);
    if (id >= N_ICONS && id < N_ICONS + N_WIDE && w == 128 && h == 36 && g_now_set) {
        const WideIcon *wi = &k_wide[id - N_ICONS];
        int set = g_set;
        bool done = wide_redraw(wi, lin, set);
        if (log_on()) LOG("[glyphs] two-button icon %016llx (%s / %s) %s for %s\n", (unsigned long long)wi->hash,
                          wi->l.input >= 0 ? bind_input_name(wi->l.input) : "motion", bind_input_name(wi->r.input),
                          done ? "drawn" : "left", k_set_names[set]);
        return done;
    }
    if (id < 0 || id >= N_ICONS || !g_now_set) return false;
    const GameIcon *ic = &k_icons[id];
    GaSpec s;
    int set = g_set;
    if (!icon_spec(ic, set, &s)) return false;
    bool done = glyph_art_render(lin, (int)w, (int)h, ic->shape, ic->extra, &s, font());
    if (log_on()) LOG("[glyphs] icon %016llx (%s) drawn for %s: symbol %d %s\n", (unsigned long long)ic->hash,
                      bind_input_name(ic->input), k_set_names[set],
                      s.sym, s.sym == GS_TEXT || s.sym == GS_KEY ? s.text : "");
    return done;
}

// ------------------------------------------------------------------ TTYD: the button font's glyphs
// TTYD's prompts are text: its messages set the buttons as private-use characters of the button font it ships
// (romfs font/nintendo_ext_003.bffnt, the Switch's extended font): U+E0E0 A, E0E1 B, E0E2 X, E0E3 Y, E0E4 L, E0E5 R,
// E0E6 ZL, E0E7 ZR, E0EB - E0EE the d-pad's up / down / left / right (round buttons with an arrow), E0F1 Plus and
// E0F2 Minus (a bare + and -), E101 / E102 the left / right stick (the HUD's "[L] Partner Ring", the file select's
// "[Y] Copy [X] Erase [B] Back [A] Confirm", the pause menu's Controls page). The font also has E0EF / E0F0 (plus and
// minus in a circle) and E100 (a stick), which TTYD's text doesn't use. They're drawn white on its glyph sheets (BC4,
// one channel - the text's color is the game's: A red, B yellow, X blue, Y green) and set in its text.
// A font's sheets are one texture over the font file in memory: as one is uploaded, glyph_font_match finds the file's
// header before them, and the font's own character map says which cells are buttons; glyph_font_redraw draws those
// cells again (glyph_art_mask) in the game's own shape, its letter swapped (PlayStation's shapes, a key or the mouse
// for keys and mouse buttons). A bare + or - has too little ink to make a button of (the minus is a thin bar): they
// start from the circled one's cell (like). The arrows around a stick (E0C8 / E0C9), SL / SR, Home, Capture and the
// console pictures are left as they are.
// Origami King ships the same font (one 512 x 1024 sheet of 40 x 52 cells) and its text uses the same characters
// (romfs msg/*: A B X Y L R ZL ZR, d-pad down, the circled plus, the bare plus and minus - the field guide's Menu and
// Help -, the left stick) and E104 / E105, the left / right stick pressed in (a stick with an arrow down at it: drawn
// again only for keys). Its font also has an outlined set at E0A0 - E0C5 its text doesn't use. A bare + or -
// drawn as a round button is wider than the game draws that glyph (each glyph is drawn only as wide as its entry in
// the font's width table, CWDH: 30 pixels of the cell for these, 38 for the circled ones - the field guide's
// buttons were cut off at the right): while it is, its entry says the circled one's left and width (the advance stays,
// so nothing moves), and its own again when the game's glyph is back.
typedef struct { uint16_t code, like; bool keep; GameIcon ic; } FontButton;
static const FontButton k_font_buttons[] = {
    {0xE0E0, 0, true, {0, GA_CIRCLE, BIND_A, 0}},     {0xE0E1, 0, true, {0, GA_CIRCLE, BIND_B, 0}},
    {0xE0E2, 0, true, {0, GA_CIRCLE, BIND_X, 0}},     {0xE0E3, 0, true, {0, GA_CIRCLE, BIND_Y, 0}},
    {0xE0E4, 0, true, {0, GA_RECT, BIND_L, 0}},       {0xE0E5, 0, true, {0, GA_RECT, BIND_R, 0}},
    {0xE0E6, 0, true, {0, GA_TRIGGER, BIND_ZL, 0}},   {0xE0E7, 0, true, {0, GA_TRIGGER, BIND_ZR, 0}},
    {0xE0EB, 0, true, {0, GA_DOTS, BIND_UP, GD_UP}},  {0xE0EC, 0, true, {0, GA_DOTS, BIND_DOWN, GD_DOWN}},
    {0xE0ED, 0, true, {0, GA_DOTS, BIND_LEFT, GD_LEFT}}, {0xE0EE, 0, true, {0, GA_DOTS, BIND_RIGHT, GD_RIGHT}},
    {0xE0EF, 0, true, {0, GA_CIRCLE, BIND_PLUS, 0}},  {0xE0F0, 0, true, {0, GA_CIRCLE, BIND_MINUS, 0}},
    {0xE0F1, 0xE0EF, true, {0, GA_CIRCLE, BIND_PLUS, 0}}, {0xE0F2, 0xE0F0, true, {0, GA_CIRCLE, BIND_MINUS, 0}},
    {0xE100, 0, false, {0, GA_STICK, BIND_LSTICK, 0}}, {0xE101, 0, false, {0, GA_STICK, BIND_LSTICK, 0}},
    {0xE102, 0, false, {0, GA_STICK, BIND_RSTICK, 0}},
    {0xE104, 0, false, {0, GA_STICK, BIND_LSTICK, 1}}, {0xE105, 0, false, {0, GA_STICK, BIND_RSTICK, 1}},
};
#define N_FONT_BUTTONS ((int)(sizeof k_font_buttons / sizeof *k_font_buttons))

typedef struct {
    uint64_t sheets;  // the glyph sheets' guest address
    int cw, ch, cols, rows, nsheets, sw, sh;
    int bpb;  // bytes per block: 8 BC4 (one channel), 16 BC5 (two: Origami King's _blur fonts)
    int n;
    // each button glyph's cell, and its entry in the font's width table (guest memory: left, glyph width, advance)
    // with the values the game's file has
    struct { uint16_t glyph; uint8_t button; uint8_t *width, width0[3]; } cells[N_FONT_BUTTONS];
} FontSheets;
#define MAX_FONTS 16  // (Origami King: the button font, its _blur, four MARIO fonts with an A)
static FontSheets g_fonts[MAX_FONTS];
static int g_nfonts;
static SDL_SpinLock g_fonts_lock;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int font_button_of(uint32_t code) {
    for (int i = 0; i < N_FONT_BUTTONS; i++)
        if (k_font_buttons[i].code == code) return i;
    return -1;
}

static void font_cell(FontSheets *f, uint32_t code, uint32_t glyph) {
    int b = font_button_of(code);
    if (b < 0 || glyph == 0xFFFF || f->n >= N_FONT_BUTTONS) return;
    for (int i = 0; i < f->n; i++) if (f->cells[i].button == b) return;
    f->cells[f->n].glyph = (uint16_t)glyph, f->cells[f->n].button = (uint8_t)b, f->n++;
}

static int font_glyph_of(const FontSheets *f, uint32_t code) {  // a button character's glyph, -1: not in the font
    int b = font_button_of(code);
    for (int i = 0; i < f->n && b >= 0; i++)
        if (f->cells[i].button == b) return f->cells[i].glyph;
    return -1;
}

// the font file (a little-endian FFNT) at `file`, whose sheets are at `sheets`: its sheets' layout and button cells
static bool font_parse(const uint8_t *file, uint64_t sheets_addr, uint32_t w, uint32_t h, uint32_t layers, FontSheets *f) {
    memset(f, 0, sizeof *f);
    uint32_t hsize = rd16(file + 6), fsize = rd32(file + 0xC);
    uint64_t at = sheets_addr - (uint64_t)(uintptr_t)file;
    if (hsize < 0x10 || hsize > 0x40 || fsize <= at || fsize > (64u << 20)) return false;
    bool tglp = false, bad = false;
    const uint8_t *cwdh[16];
    int ncwdh = 0;
    for (uint32_t off = hsize; off + 8 <= fsize && !bad;) {
        const uint8_t *b = file + off;
        uint32_t size = rd32(b + 4);
        for (int i = 0; i < 4; i++) if (b[i] < 'A' || b[i] > 'Z') bad = true;
        if (bad || size < 8 || size > fsize - off) break;
        if (!memcmp(b, "CWDH", 4) && size >= 16 && ncwdh < 16) cwdh[ncwdh++] = b;
        if (!memcmp(b, "TGLP", 4) && size >= 32) {
            f->cw = b[8], f->ch = b[9], f->nsheets = b[10];
            // (+12 sheet size, +16 baseline, +18 sheet format)
            f->cols = rd16(b + 20), f->rows = rd16(b + 22), f->sw = rd16(b + 24), f->sh = rd16(b + 26);
            uint32_t data = rd32(b + 28);
            if ((uint32_t)f->sw != w || (uint32_t)f->sh != h || (uint32_t)f->nsheets != layers || data >= at ||
                !f->cw || !f->ch || !f->cols || !f->rows)
                return false;
            tglp = true;
        } else if (!memcmp(b, "CMAP", 4) && size >= 24) {
            uint32_t first = rd32(b + 8), last = rd32(b + 12);
            int method = rd16(b + 16);
            const uint8_t *body = b + 24;
            uint32_t room = size - 24;
            if (last < first || last - first > 0x10000) { off += size; continue; }
            bool ours = last >= 0xE000 && first <= 0xE1FF;  // (the buttons' range)
            if (ours && method == 0 && room >= 2) {  // direct
                uint32_t g0 = rd16(body);
                for (uint32_t c = first; c <= last; c++) font_cell(f, c, g0 + (c - first));
            } else if (ours && method == 1 && room >= 2 * (last - first + 1)) {  // table
                for (uint32_t c = first; c <= last; c++) font_cell(f, c, rd16(body + 2 * (c - first)));
            } else if (method == 2 && room >= 4) {  // scan
                uint32_t n = rd32(body);
                for (uint32_t i = 0; i < n && 4 + 8 * i + 6 <= room; i++)
                    font_cell(f, rd32(body + 4 + 8 * i), rd16(body + 4 + 8 * i + 4));
            }
        }
        off += size;
    }
    // each button glyph's width entry (CWDH: +8 first glyph, +10 last, entries of 3 bytes from +16)
    for (int i = 0; i < f->n; i++)
        for (int k = 0; k < ncwdh; k++) {
            int g0 = rd16(cwdh[k] + 8), g1 = rd16(cwdh[k] + 10), g = f->cells[i].glyph;
            if (g < g0 || g > g1 || 16 + 3u * (uint32_t)(g1 - g0 + 1) > rd32(cwdh[k] + 4)) continue;
            f->cells[i].width = (uint8_t *)(uintptr_t)(cwdh[k] + 16 + 3 * (g - g0));
            memcpy(f->cells[i].width0, f->cells[i].width, 3);
            break;
        }
    return tglp && f->n > 0;
}

int glyph_font_match(const uint8_t *base, uint32_t w, uint32_t h, uint32_t format, uint32_t layers) {
    if ((format != 0x49 && format != 0x4B) || !base || w > 4096 || h > 4096 || !layers || layers > 64) return -1;  // (BC4, BC5)
    uint64_t a = (uint64_t)(uintptr_t)base;
    SDL_LockSpinlock(&g_fonts_lock);
    for (int i = 0; i < g_nfonts; i++)
        if (g_fonts[i].sheets == a) { SDL_UnlockSpinlock(&g_fonts_lock); return i; }
    SDL_UnlockSpinlock(&g_fonts_lock);
    // the font file's header, before its sheets (in TTYD's: 0x2000 before them; the file and the sheets aligned to
    // 0x100 at least) - guest memory, which reads safely anywhere in the window
    for (uint64_t back = 0x100; back <= 0x10000 && back < a; back += 0x100) {
        const uint8_t *file = base - back;
        if (memcmp(file, "FFNT", 4) || file[4] != 0xFF || file[5] != 0xFE) continue;
        FontSheets f;
        if (!font_parse(file, a, w, h, layers, &f)) {
            if (log_on())
                LOG("[glyphs] %ux%u x%u %s at %llx: a font %#llx before it, not read (sheets %d of %dx%d, %d buttons)\n",
                    w, h, layers, format == 0x4B ? "BC5" : "BC4", (unsigned long long)a, (unsigned long long)back,
                    f.nsheets, f.sw, f.sh, f.n);
            return -1;
        }
        f.sheets = a;
        f.bpb = format == 0x4B ? 16 : 8;
        SDL_LockSpinlock(&g_fonts_lock);
        int id = g_nfonts < MAX_FONTS ? g_nfonts++ : -1;
        if (id >= 0) g_fonts[id] = f;
        SDL_UnlockSpinlock(&g_fonts_lock);
        LOG("[glyphs] a font's glyph sheets with %d button glyphs: %d sheets of %ux%u %s, cells %dx%d\n", f.n,
            f.nsheets, w, h, f.bpb == 16 ? "BC5" : "BC4", f.cw, f.ch);
        return id;
    }
    if (log_on() && w >= 128 && h >= 512) LOG("[glyphs] %ux%u x%u BC4 at %llx: no font header before it\n", w, h, layers,
                                    (unsigned long long)a);
    return -1;
}

// A glyph's cell on a sheet (lin: linear BC4 blocks - or BC5, two BC4 blocks each, chan 0 or 1 -, the sheet stored
// rows bottom first) as 8-bit coverage, rows top first (put: written back, only the blocks that changed). False: the
// cell isn't on that sheet.
typedef struct { int x, y, bx0, by0, tw, th, chan; uint8_t *tex, *was; } FontCell;
static bool cell_open(const FontSheets *f, int glyph, uint32_t layer, const uint8_t *lin, uint32_t w, uint32_t h,
                      FontCell *c, uint8_t *m, int chan) {
    int per = f->cols * f->rows;
    if (glyph < 0 || glyph / per != (int)layer) return false;
    int i = glyph % per, x = (i % f->cols) * (f->cw + 1) + 1, y = (i / f->cols) * (f->ch + 1) + 1;
    if (x + f->cw > (int)w || y + f->ch > (int)h) return false;
    int sy0 = (int)h - (y + f->ch), sy1 = (int)h - 1 - y, wb = (int)w / 4;
    c->x = x, c->y = y, c->bx0 = x / 4, c->by0 = sy0 / 4;
    c->tw = ((x + f->cw - 1) / 4 - c->bx0 + 1) * 4, c->th = (sy1 / 4 - c->by0 + 1) * 4;
    c->chan = chan;
    c->tex = malloc((size_t)c->tw * c->th), c->was = malloc((size_t)c->tw * c->th);
    for (int by = 0; by < c->th / 4; by++)
        for (int bx = 0; bx < c->tw / 4; bx++) {
            uint8_t px[16];
            glyph_bc4_decode(lin + ((size_t)(c->by0 + by) * wb + c->bx0 + bx) * f->bpb + chan * 8, px);
            for (int j = 0; j < 16; j++) c->tex[(by * 4 + j / 4) * c->tw + bx * 4 + j % 4] = px[j];
        }
    memcpy(c->was, c->tex, (size_t)c->tw * c->th);
    for (int r = 0; r < f->ch; r++)
        for (int q = 0; q < f->cw; q++) m[r * f->cw + q] = c->tex[(h - 1 - (y + r) - c->by0 * 4) * c->tw + x + q - c->bx0 * 4];
    return true;
}

static void cell_close(const FontSheets *f, FontCell *c, const uint8_t *m, uint8_t *lin, uint32_t w, uint32_t h) {
    if (m) {
        int wb = (int)w / 4;
        for (int r = 0; r < f->ch; r++)
            for (int q = 0; q < f->cw; q++)
                c->tex[(h - 1 - (c->y + r) - c->by0 * 4) * c->tw + c->x + q - c->bx0 * 4] = m[r * f->cw + q];
        for (int by = 0; by < c->th / 4; by++)
            for (int bx = 0; bx < c->tw / 4; bx++) {
                uint8_t px[16];
                bool changed = false;
                for (int j = 0; j < 16; j++) {
                    size_t t = (size_t)(by * 4 + j / 4) * c->tw + bx * 4 + j % 4;
                    px[j] = c->tex[t];
                    changed |= c->tex[t] != c->was[t];
                }
                if (changed) glyph_bc4_encode(px, lin + ((size_t)(c->by0 + by) * wb + c->bx0 + bx) * f->bpb + c->chan * 8);
            }
    }
    free(c->tex), free(c->was);
}

// The sheet as it is now (debug, LARECOMP_GLYPH_SHEET=<dir>): <dir>/font<id>_<set>_<layer>.pgm, upright (BC5: .ppm,
// its two channels as red and green)
static void sheet_save(const FontSheets *f, int id, int set, uint32_t layer, const uint8_t *lin, uint32_t w, uint32_t h) {
    const char *dir = getenv("LARECOMP_GLYPH_SHEET");
    if (!dir) return;
    char path[1024];
    int nch = f->bpb == 16 ? 2 : 1;
    snprintf(path, sizeof path, "%s/font%d_%s_%u.%s", dir, id, g_icons_names[set], layer, nch == 2 ? "ppm" : "pgm");
    FILE *o = fopen(path, "wb");
    uint8_t *img = calloc((size_t)w * h, nch == 2 ? 3 : 1);
    if (o && img) {
        for (uint32_t by = 0; by < h / 4; by++)
            for (uint32_t bx = 0; bx < w / 4; bx++)
                for (int c = 0; c < nch; c++) {
                    uint8_t px[16];
                    glyph_bc4_decode(lin + ((size_t)by * (w / 4) + bx) * f->bpb + c * 8, px);
                    for (int j = 0; j < 16; j++) {
                        size_t at = (size_t)(h - 1 - (by * 4 + j / 4)) * w + bx * 4 + j % 4;  // (upright)
                        img[nch == 2 ? at * 3 + c : at] = px[j];
                    }
                }
        fprintf(o, "P%d %u %u 255\n", nch == 2 ? 6 : 5, w, h);
        fwrite(img, nch == 2 ? 3 : 1, (size_t)w * h, o);
        LOG("[glyphs] font %d sheet %u for %s saved: %s\n", id, layer, k_set_names[set], path);
    }
    if (o) fclose(o);
    free(img);
}

void glyph_font_redraw(int id, uint32_t layer, uint8_t *lin, uint32_t w, uint32_t h) {
    if (id < 0 || id >= g_nfonts || !g_now_set || (w & 3) || (h & 3)) return;
    FontSheets *f = &g_fonts[id];
    if ((uint32_t)f->sw != w || (uint32_t)f->sh != h) return;
    int set = g_set, drawn = 0, nch = f->bpb == 16 ? 2 : 1;  // (BC5: the glyph, its silhouette - glyph_art_silhouette)
    size_t cell = (size_t)f->cw * f->ch;
    // the cells others start from (a bare + / -: the circled one's), as the game has them - before any is redrawn
    uint8_t *like[N_FONT_BUTTONS][2] = {{0}};
    for (int b = 0; b < N_FONT_BUTTONS; b++) {
        if (!k_font_buttons[b].like) continue;
        for (int ch = 0; ch < nch; ch++) {
            FontCell c;
            uint8_t *m = malloc(cell);
            if (cell_open(f, font_glyph_of(f, k_font_buttons[b].like), layer, lin, w, h, &c, m, ch)) cell_close(f, &c, NULL, lin, w, h), like[b][ch] = m;
            else free(m);
        }
    }
    uint8_t *m = malloc(cell), *m0 = malloc(cell), *g = malloc(cell);
    for (int i = 0; i < f->n; i++) {
        const FontButton *fb = &k_font_buttons[f->cells[i].button];
        GaSpec s;
        FontCell c, cg;
        if (!cell_open(f, f->cells[i].glyph, layer, lin, w, h, &c, m, 0)) continue;  // (on another sheet)
        bool done = false, has_g = nch == 2 && cell_open(f, f->cells[i].glyph, layer, lin, w, h, &cg, g, 1);
        if (icon_spec(&fb->ic, set, &s) && (!fb->like || like[f->cells[i].button][0]) &&
            (!has_g || !fb->like || like[f->cells[i].button][1])) {  // (no circle to start from: left)
            if (fb->like) {
                memcpy(m, like[f->cells[i].button][0], cell);
                if (has_g) memcpy(g, like[f->cells[i].button][1], cell);
            }
            memcpy(m0, m, cell);
            done = glyph_art_mask(m, f->cw, f->ch, fb->ic.shape, fb->keep, &s, font());
            if (done && has_g) glyph_art_silhouette(m0, m, g, f->cw, f->ch, fb->keep && s.sym < GS_KEY);
        }
        cell_close(f, &c, done ? m : NULL, lin, w, h);
        if (has_g) cell_close(f, &cg, done ? g : NULL, lin, w, h);
        // a bare + / - drawn as the circled one: drawn as wide as that (its left and width; the advance stays)
        uint8_t *wd = f->cells[i].width;
        if (fb->like && wd) {
            const uint8_t *lw = NULL;
            for (int j = 0; j < f->n; j++)
                if (k_font_buttons[f->cells[j].button].code == fb->like && f->cells[j].width) lw = f->cells[j].width0;
            if (done && lw) wd[0] = lw[0], wd[1] = lw[1];
            else wd[0] = f->cells[i].width0[0], wd[1] = f->cells[i].width0[1];
        }
        if (!done) continue;
        drawn++;
        if (log_on()) LOG("[glyphs] font glyph U+%04X (%s) drawn for %s: symbol %d %s\n", fb->code,
                          bind_input_name(fb->ic.input), k_set_names[set], s.sym,
                          s.sym == GS_TEXT || s.sym == GS_KEY ? s.text : "");
    }
    free(m), free(m0), free(g);
    for (int b = 0; b < N_FONT_BUTTONS; b++) free(like[b][0]), free(like[b][1]);
    if (drawn && log_on()) LOG("[glyphs] font sheet %u: %d button glyphs drawn for %s\n", layer, drawn, k_set_names[set]);
    if (drawn) sheet_save(f, id, set, layer, lin, w, h);
}
