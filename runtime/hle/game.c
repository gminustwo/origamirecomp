// What the runtime asks about the running game: the renderers' frame logs, frame pacing and the window's framing.
// Paper Mario: The Origami King's main has no symbols of its own (46 exports): its hooks are found by address in
// v1.0.1 (build id E74395F066FD8CCB) as they're worked out. Until then the answers here are the neutral ones - no
// area name, never "in play", the game's own frame rate and picture shape.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "../hle.h"
#include "../kernel.h"
#include "../platform.h"
#include "../settings.h"
#include "atmocheats.h"

int g_start_screen;  // runtime/ui/launcher.mm: the start screen is up - before the first boot nothing is loaded

// Current area, for the logs ("-": not known yet): the field map whose collision the game last read from its RomFS
// (services/fs.c calls game_romfs_read with each file it reads): map/field/<area>.csb.zst, read once by the map being
// entered. (Not any of a map's files: entering Overlook Mountain's top, W1G3_Observatory, also reads its neighbours'
// - W1G2_Hill's items, W1G3_GondolaLift's camera -, and the tower's lobby reads its elevator's model. Not battle
// stages, map/battle/Btl_*: a field map's are read as it loads, before any battle.) Each change is a [state] line.
static char g_area[2][96] = {"-", "-"};
static _Atomic int g_area_cur;
const char *game_level_name(void) { return g_area[g_area_cur]; }

void game_romfs_read(const char *path) {
    char name[64] = "";
    if (strncmp(path, "map/field/", 10)) return;
    const char *p = path + 10;
    size_t n = strcspn(p, "/.");
    if (!n || n >= sizeof name || strcmp(p + n, ".csb.zst")) return;
    memcpy(name, p, n);
    name[n] = 0;
    char now[96];
    snprintf(now, sizeof now, "%s", name);
    int cur = g_area_cur;
    if (!strcmp(g_area[cur], now)) return;
    snprintf(g_area[!cur], sizeof g_area[0], "%s", now);
    g_area_cur = !cur;
    LOG("[state] area %s\n", now);
}

// Frame rate (Video tab "Frame rate", LARECOMP_FPS): the game's frames per second - 30, its own; 60 (rt_mod
// MOD_FPS60: the game presents every vsync and steps its world one 60 Hz vsync a frame); 90, 120 or 144 (MOD_FPS_FREE
// too: its step the time since the last frame, a fraction of a vsync, and game_pace_present paces the frames).
static bool fps_valid(int f) { return f == 30 || f == 60 || f == 90 || f == 120 || f == 144; }
int game_frame_rate(void) {
    static int env = -2;
    if (env == -2) {
        int e = getenv("LARECOMP_FPS") ? atoi(getenv("LARECOMP_FPS")) : -1;
        env = fps_valid(e) ? e : -1;
    }
    return env > 0 ? env : fps_valid(g_settings.frame_rate) ? g_settings.frame_rate : 30;
}

// Built-in mods: tools/patches.py VARIANTS puts each mod's instructions in the game's code beside the game's own, and
// the game runs the mod's while this says so - checked each time, so a setting applies at once. The ids are
// patches.py's MOD_*.
enum { MOD_FPS60 = 1, MOD_FPS_FREE, MOD_N };
// The instructions those mods put in the game's code (as tools/patches.py VARIANTS has them): a mod folder in mods/
// whose code patches are all among these turns their mods on (runtime/mods.c mods_code_mask).
static const struct { uint64_t addr; uint32_t word; int id; } known_patches[] = {
    {0x70001babdc, 0x52800035, MOD_FPS60}, {0x700043eadc, 0x1a88c108, MOD_FPS60},
    {0x700043eac4, 0xd503201f, MOD_FPS_FREE}, {0x700043eae0, 0xd503201f, MOD_FPS_FREE},
};
int rt_known_patch(uint64_t addr, uint32_t word) {
    for (unsigned i = 0; i < sizeof known_patches / sizeof known_patches[0]; i++)
        if (known_patches[i].addr == addr) return known_patches[i].word == word ? known_patches[i].id : 0;
    return 0;
}

int rt_mod(int id) {
    static _Atomic int seen;  // (each mod's first look, logged: the game reached that code)
    int on;
    extern uint32_t mods_code_mask(void);
    switch (id) {
    case MOD_FPS60: on = game_frame_rate() >= 60; break;
    case MOD_FPS_FREE: on = game_frame_rate() > 60; break;
    default: return 0;
    }
    if (mods_code_mask() & (1u << id)) on = 1;  // (a mod folder's code patches)
    if (!(seen & (1 << id))) {
        static const char *const names[MOD_N] = {"", "60 FPS", "frame step as measured (above 60 FPS)"};
        seen |= 1 << id;
        LOG("[mods] built-in %s: the game's code reached, %s\n", names[id], on ? "on" : "off");
    }
    return on;
}

// Whole frame steps (tools/patches.py WHOLE_STEP_SITES): the game's clocks (the frame-step object [main + 0x184a020]:
// four at +0x20, +0x58, +0x90, +0xc8, each with the frame number at +8, a speed at +0xc and the frame's step at +0x10,
// in 60 Hz vsyncs) give a step of 2 at 30 FPS and 1 at 60, and some countdowns take it as a whole number (`fcvtzs`):
// the battle's ring timer (0x70008da720 / 0x70008da79c, in 1/60 s), the HUD's (0x70008d5660, 0x70008d70f0,
// 0x7000444e88, 0x7000444f80) and two counters (0x7000340844, 0x700056c4d8). Above 60 FPS the step is a fraction (0.5
// at 120) and that whole number 0 - they stood still. There, each clock's steps add up from frame to frame and each
// frame's whole ones are given (at 120: 0, 1, 0, 1, ...; one sum per clock and frame, the same to every reader of it
// that frame). At 30 and 60 FPS the game's own number, as it was.
int32_t rt_whole_steps(uint64_t key, float step) {
    int32_t own = step != step ? 0 : step >= 2147483647.0f ? INT32_MAX : step <= -2147483648.0f ? INT32_MIN
                : (int32_t)step;
    static int off = -1;  // (test) LARECOMP_NO_WHOLE_STEPS=1: the game's own number, to compare
    if (off < 0) off = getenv("LARECOMP_NO_WHOLE_STEPS") != NULL;
    if (off || !(step >= 0 && step < 1000) || !rt_mod(MOD_FPS_FREE)) return own;
    static struct { uint64_t key; uint32_t frame; float acc; int32_t whole; } slot[32];
    uint32_t frame = *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a000);  // (the game's frame number)
    unsigned i = 0;
    while (i < 32 && slot[i].key && slot[i].key != key) i++;
    if (i == 32) return own;
    if (!slot[i].key) slot[i].key = key, slot[i].frame = frame - 1;
    if (slot[i].frame != frame) {
        slot[i].frame = frame;
        slot[i].acc += step;
        slot[i].whole = (int32_t)slot[i].acc;
        slot[i].acc -= (float)slot[i].whole;
        static int log = -1;  // (test) LARECOMP_LOG_STEPS=1: each clock's sums, every 1000 of its frames
        if (log < 0) log = getenv("LARECOMP_LOG_STEPS") != NULL;
        if (log) {
            static struct { uint32_t frames; double steps; uint64_t whole, ns0; float lo, hi; } sum[32];
            if (!sum[i].frames) sum[i].ns0 = plat_now_ns(), sum[i].lo = 1e9f, sum[i].hi = 0;
            sum[i].frames++, sum[i].steps += step, sum[i].whole += (uint64_t)slot[i].whole;
            if (step < sum[i].lo) sum[i].lo = step;
            if (step > sum[i].hi) sum[i].hi = step;
            if (sum[i].frames == 1000) {
                double s = (plat_now_ns() - sum[i].ns0) / 1e9;
                LOG("[steps] clock %llx: %u frames in %.2f s, steps %.1f (each %.3f to %.3f), whole %llu (%.1f a "
                    "second)\n", (unsigned long long)key, sum[i].frames, s, sum[i].steps, (double)sum[i].lo,
                    (double)sum[i].hi, (unsigned long long)sum[i].whole, sum[i].whole / s);
                sum[i].frames = 0, sum[i].steps = 0, sum[i].whole = 0;
            }
        }
    }
    return slot[i].whole;
}

// The battle ring's timer counting down (tools/patches.py RING_COUNTDOWN: 0x70008da79c, the timer object's +0x220,
// in 1/60 s): its whole steps, or none while the Cheats tab's Infinite ring time is on - the timer stands still where
// the battle set it (and the steps still add up, so it goes on evenly when the cheat is turned off).
int32_t rt_ring_countdown(uint64_t key, float step) {
    int32_t n = rt_whole_steps(key, step);
    return g_settings.cheat_inf_ring_time ? 0 : n;
}

// Changes to the game's own files as it opens them (services/fs.c builtin_file_changes): none
int rt_file_changes(const char *path, const RtWordChange **out) { (void)path, (void)out; return 0; }

// The simulation's stats (runtime/nvn/vulkan/exec.c renderer_stats): not hooked yet, so presented frames stand in
static _Atomic uint64_t g_ticks_total, g_sim_ns;
uint64_t game_ticks_total(void) { return g_ticks_total; }
uint64_t game_sim_ns(void) { return g_sim_ns; }

// The update thread's work per frame (the FPS overlay: runtime/nvn/vulkan/exec.c vk_pace_frame): not known yet
uint64_t game_update_busy_ns(void) { return 0; }

// The Cheats tab (runtime/ui/menu.mm tab_cheats_origami), each frame: through the game's pointer to Mario's own
// record (main + 0x184a078; found 2026-12-01 with LARECOMP_MEMSCAN on a save at 50/70 HP and 9921 coins, and checked
// by writing them: the HUD showed what was written), HP (+0x140) kept at its most (+0x144) and coins (+0x148) at
// 999,999; the confetti in the bag (+0x150, a double) at what the bag holds (+0x158, a double: 500 on that save;
// 100 written there showed the HUD's bag deflated and red, the game's own look for a bag running low - 2026-12-02).
// Nothing written while the record isn't there or isn't one (the title screen; a most HP or bag that can't be).
static void cheats_frame(void) {
    if (!g_settings.cheat_inf_hp && !g_settings.cheat_max_coins && !g_settings.cheat_inf_confetti) return;
    uint64_t p = *(volatile uint64_t *)(uintptr_t)(MAIN_BASE + 0x184a078);
    if (p < HEAP_BASE || p >= HEAP_BASE + HEAP_MAX - 0x200) return;
    volatile int32_t *hp = (volatile int32_t *)(uintptr_t)(p + 0x140), *max_hp = hp + 1, *coins = hp + 2;
    if (*max_hp <= 0 || *max_hp > 9999 || *hp < 0 || *coins < 0) return;
    if (g_settings.cheat_inf_hp && *hp != *max_hp) *hp = *max_hp;
    if (g_settings.cheat_max_coins && *coins != 999999) *coins = 999999;
    if (g_settings.cheat_inf_confetti) {
        volatile double *confetti = (volatile double *)(uintptr_t)(p + 0x150), *bag = confetti + 1;
        double most = *bag;
        if (most > 0 && most <= 1e6 && *confetti != most) *confetti = most;
    }
}

// The Switch presents at the display's vsync times the window's present interval and blocks until then; the host
// waits for the frame's deadline the same way (runtime/nvn/objects.c nvnQueuePresentTexture). A frame later than a
// few periods starts the schedule over instead of rushing to catch up. The present is also the game's one known
// per-frame point on its own thread: the mods' Atmosphere cheats run there (runtime/hle/atmocheats.c).
static void ui_side_pieces_frame(void);  // (the 2D pieces moved to the window's right side: below)
void game_pace_present(int interval) {
    static int once;
    if (!once++) {
        extern KThread *kernel_current_thread(void);
        KThread *t = kernel_current_thread();
        LOG("[pace] frames presented by thread %x\n", t ? t->handle : 0);
    }
    atmo_cheats_frame();
    cheats_frame();
    ui_side_pieces_frame();
    {   // (test) LARECOMP_MEMSCAN: runtime/hle/memscan.c
        extern void memscan_frame(uint64_t);
        extern uint64_t renderer_present_count(void);
        memscan_frame(renderer_present_count());
    }
    // (the Switch's display: 60 Hz; the game presents every second vsync - its present interval - or every one at 60
    // FPS. Above 60 the game steps its world by the time each frame took, so the frames are paced at that rate.)
    static uint64_t next;
    int fps = game_frame_rate();
    static int log_steps = -1;  // (test) LARECOMP_LOG_STEPS=1: the game's frame steps (clock 0's, in vsyncs), how even
    if (log_steps < 0) log_steps = getenv("LARECOMP_LOG_STEPS") != NULL;
    if (log_steps) {
        uint64_t o = *(volatile uint64_t *)(uintptr_t)(MAIN_BASE + 0x184a020);
        if (o >= HEAP_BASE && o < HEAP_BASE + HEAP_MAX) {
            static uint32_t n, off25, off50;
            static double sum;
            static float lo = 1e9f, hi;
            float s = *(volatile float *)(uintptr_t)(o + 0x30), want = 60.0f / (fps > 60 ? fps : 60 / (interval > 0 ? interval : 1));
            n++, sum += s;
            if (s < lo) lo = s;
            if (s > hi) hi = s;
            if (s < want * 0.75f || s > want * 1.25f) off25++;
            if (s < want * 0.5f || s > want * 1.5f) off50++;
            if (n == 1200) {
                LOG("[steps] frame steps: %u, mean %.3f (want %.3f), %.3f to %.3f, %u off by over 25%%, %u by over 50%%\n",
                    n, sum / n, (double)want, (double)lo, (double)hi, off25, off50);
                n = off25 = off50 = 0, sum = 0, lo = 1e9f, hi = 0;
            }
        }
    }
    uint64_t period = fps > 60 ? (uint64_t)(1e9 / fps) : (uint64_t)(1e9 * (interval > 0 ? interval : 1) / 60);
    uint64_t now = plat_now_ns();
    if (!next || now > next + 4 * period) next = now;
    else plat_sleep_until_ns(next);
    // (idle, not work: the frame pacing's busy time - runtime/nvn/vulkan/exec.c vk_pace_frame - leaves it out)
    extern __thread uint64_t g_blocked_ns;
    g_blocked_ns += plat_now_ns() - now;
    next += period;
    g_ticks_total++;
    g_sim_ns += period;
}

// Cutscene skipping (LARECOMP_SKIP_CINEMATICS): not hooked yet
int rt_skip_cinematics(void) { return 0; }

// Field of view: the game's own until its camera is found
int rt_fov(void) { return g_settings.fov; }

// In play (not a menu, the map, a cutscene or loading): not known yet, so never - the menus' face buttons and keys
// (runtime/hle/input.c) and the mouse left alone
bool game_in_play(void) { return false; }
bool game_played_recently(uint64_t frames) { (void)frames; return false; }

// The game's own screens (Prime's in-game GUI states): none known
uint64_t game_screens_seen_ns(void) { return 0; }
void game_gui_screen(int *now, int *before) { *now = *before = 0; }
bool game_message_screen(void) { return false; }
bool game_map_screen(void) { return false; }

// (Prime's arm cannon field of view: no such draw here)
float rt_gun_view_scale(void) { return 1.0f; }

// The player object, for debug tools: not known yet
uint64_t game_player(void) { return 0; }

// The picture as wide as the window (Video tab "Aspect ratio": Unlocked, the default): the 3D camera's projection is
// widened (rt_cam_aspect) and the game's 2D boxed into the 16:9 middle (exec.c ui_boxed). Original: 16:9 with bars.
bool widescreen_allowed(void) { return g_settings.aspect == ASPECT_UNLOCKED; }

void game_hooks_init(void) {  // (each boot, after dispatch_init)
    extern void motion_hooks_init(void);  // runtime/hle/motion.c
    motion_hooks_init();
}

// The game's allocator reserves `want` bytes of address space for itself at startup (tools/patches.py, 62 GB): it
// gets 4 GB. The Switch gives the game about 3.2 GB of memory in all, so that holds whatever it allocates; and the
// allocator puts its fixed blocks at the bottom of the reservation and everything else top-down from the top, so the
// memory the GPU addresses (the renderer's window onto the heap, exec.c gmem_want: the span of the game's memory
// pools) is as large as the reservation - with 10 GB, the pools spanned 9.8 GB. (test) LARECOMP_VAMM_MB=<n>.
uint64_t rt_vamm_reserve(uint64_t want) {
    uint64_t fit = ALIAS_SIZE - (2ull << 30), cap = 4ull << 30;
    const char *e = getenv("LARECOMP_VAMM_MB");
    if (e && atoi(e) > 0) cap = (uint64_t)atoi(e) << 20;
    if (cap < fit) fit = cap;
    uint64_t got = want < fit ? want : fit;
    LOG("[game] allocator reserves %llu MB of address space (asked for %llu MB)\n", (unsigned long long)(got >> 20),
        (unsigned long long)(want >> 20));
    return got;
}

// The game's allocator (0x7000313828: heaps, size, alignment, heap index - 0 the address-space one, 1-3 the fixed
// blocks nninitStartup carves from it), right after its nn::mem::StandardAllocator::Allocate (tools/patches.py):
// every request that fails is logged (the game crashes on most of them), and with LARECOMP_LOG_ALLOC=<MB> each one of
// at least that many MB. x22 the size, w21 the heap, x0 the block.
void rt_game_alloc_done(Cpu *c) {
    static int64_t min = -2;
    if (min == -2) min = getenv("LARECOMP_LOG_ALLOC") ? (int64_t)atoi(getenv("LARECOMP_LOG_ALLOC")) << 20 : -1;
    uint64_t size = c->x[22];
    if (!size || (c->x[0] && (min < 0 || size < (uint64_t)min))) return;
    static _Atomic int failed;
    if (!c->x[0] && failed++ >= 20) return;
    uint64_t caller = *(uint64_t *)(uintptr_t)(c->x[29] + 8);  // (the function's frame: its caller's lr)
    LOG("[alloc] heap %u: %llu bytes -> %llx%s, from %llx\n", (unsigned)c->x[21], (unsigned long long)size,
        (unsigned long long)c->x[0], c->x[0] ? "" : " (out of memory)", (unsigned long long)caller);
}

// The 3D camera's aspect ratio as its projection is made (tools/patches.py, each time a camera's projection is worked
// out): a camera with the game's 16:9 (1.7777778f, what a room's camera is given) gets the window's shape when the
// picture is wider (Video tab "Aspect ratio": Unlocked; runtime/nvn/output_scale.c widens the render targets to
// match). Other shapes - cameras of the game's own for something else - stay as they are. A change of the widening is
// logged, and (test) LARECOMP_LOG_CAM=1 logs how many projections are worked out, every 300 frames.
static double g_cam_k = 1.0;  // (the widening rt_cam_aspect last applied: rt_proj_out_entered)
uint32_t rt_cam_aspect(uint64_t cam, uint32_t aspect) {
    extern double output_scale_shape(void);
    extern uint64_t renderer_present_count(void);
    static int log_cam = -1;
    static uint64_t counted_at, n;
    static double last_k = 1.0;
    if (log_cam < 0) log_cam = getenv("LARECOMP_LOG_CAM") != NULL;
    if (log_cam) {
        uint64_t fr = renderer_present_count();
        n++;
        if (fr >= counted_at + 300) {
            LOG("[camera] frames %llu-%llu: %llu projections (camera %#llx)\n", (unsigned long long)counted_at,
                (unsigned long long)fr, (unsigned long long)n, (unsigned long long)cam);
            counted_at = fr, n = 0;
        }
    }
    if (aspect != 0x3FE38E39u) return aspect;
    double k = widescreen_allowed() ? output_scale_shape() : 1.0;
    if (!(k > 1.005)) k = 1.0;
    if (k != last_k) {  // (a new window shape or setting: once)
        if (k > 1.0) LOG("[camera] 16:9 projections widened by %.3f (to %.3f:1; camera %#llx)\n", k, 16.0 / 9.0 * k,
                         (unsigned long long)cam);
        else LOG("[camera] 16:9 projections as the game has them\n");
        last_k = k;
    }
    g_cam_k = k;
    if (k == 1.0) return aspect;
    float a = (float)(16.0 / 9.0 * k);
    uint32_t bits;
    memcpy(&bits, &a, sizeof bits);
    return bits;
}

// The game's 2D projections as their matrices are made (tools/patches.py ORTHO_X_LOADS: each load of an orthographic
// camera's left or right bound): the UI's - "camera2d" (the field) and "btlCamera2d" (battles), -960..960 by
// -540..540, the 1920x1080 screen - are as wide as the window when the picture is wider (Video tab "Aspect ratio":
// Unlocked), their bounds times the window's widening (1.33 at 21:9). The UI is then drawn in the window's shape, its
// middle where it was: not stretched, and with what the game places past the 16:9 screen's sides (bars that run off
// its edge) in view. runtime/nvn/vulkan/exec.c ui_boxed stops boxing the 2D into the 16:9 middle once they are
// (game_ui_widened); the 2D the game draws through its other 16:9 projection, "fade_camera" - fades, and the battle's
// paper-folding transition made of a picture of the screen - is then stretched across the window, as it should be.
// Which projections are the UI's: the ones made while those cameras are (rt_camera_making, from their creation:
// tools/patches.py). (test) LARECOMP_NO_UI_WIDEN=1: the 2D as the game has it (boxed).
static _Atomic uint32_t g_ui_k_bits;  // (the widening last given to a 2D projection, as float bits: 0 none)
static _Atomic int g_making_ui_camera;  // (0 no camera being made, 1 a UI one, 2 another)
static uint64_t g_ui_projections[8];  // (the UI cameras' projection parameters; areas make theirs anew: the last 8)
static _Atomic int g_n_ui_projections;

void rt_camera_making(uint64_t settings) {
    if (!settings) { g_making_ui_camera = 0; return; }
    uint64_t name = *(volatile uint64_t *)(uintptr_t)settings;
    char n[24] = "";
    if (name >= MAIN_BASE && name < HEAP_BASE + HEAP_MAX) snprintf(n, sizeof n, "%s", (const char *)(uintptr_t)name);
    g_making_ui_camera = !strcmp(n, "camera2d") || !strcmp(n, "btlCamera2d") ? 1 : 2;
    static int log_cam = -1;  // (test) LARECOMP_LOG_CAM=1: each camera made
    if (log_cam < 0) log_cam = getenv("LARECOMP_LOG_CAM") != NULL;
    if (log_cam) LOG("[camera] making \"%s\"%s\n", n, g_making_ui_camera == 1 ? " (UI)" : "");
}

uint32_t rt_ortho_x(uint64_t params, uint32_t bits) {
    static int off = -1;
    if (off < 0) off = getenv("LARECOMP_NO_UI_WIDEN") != NULL;
    if (off) return bits;
    int making = g_making_ui_camera, n = g_n_ui_projections, i = 0;
    while (i < n && i < 8 && g_ui_projections[i] != params) i++;
    bool known = i < n && i < 8;
    if (known && making == 2) g_ui_projections[i] = 0, known = false;  // (its memory is another camera's now)
    if (!known) {
        if (making != 1) return bits;
        g_ui_projections[n % 8] = params;
        g_n_ui_projections = n + 1;
        static int said;
        if (said++ < 8) LOG("[camera] UI camera %d's 2D projection: %llx\n", n + 1, (unsigned long long)params);
    }
    float l, r, b, t;
    memcpy(&l, (void *)(uintptr_t)(params + 8), 4), memcpy(&r, (void *)(uintptr_t)(params + 0xc), 4);
    memcpy(&b, (void *)(uintptr_t)(params + 0x10), 4), memcpy(&t, (void *)(uintptr_t)(params + 0x14), 4);
    if (!(r > 0 && t > 0 && l == -r && b == -t && fabsf(r / t - 16.0f / 9.0f) < 1e-3f)) return bits;
    extern double output_scale_shape(void);
    double k = widescreen_allowed() ? output_scale_shape() : 1.0;
    if (!(k > 1.005)) k = 1.0;
    float kf = (float)k;
    uint32_t kb;
    memcpy(&kb, &kf, 4);
    if (atomic_exchange(&g_ui_k_bits, kb) != kb) {
        if (k > 1.0) LOG("[camera] 2D projections widened by %.3f (%.0f by %.0f)\n", k, 2 * r * k, 2 * t);
        else LOG("[camera] 2D projections as the game has them\n");
    }
    if (k == 1.0) return bits;
    float v;
    memcpy(&v, &bits, 4);
    v *= kf;
    memcpy(&bits, &v, 4);
    return bits;
}
// A HUD piece's x as the game places it (tools/patches.py HUD_POS_STORES: the field HUD's HP, coins, confetti bag,
// timer; UI units, the 16:9 screen's middle at 0, its sides at +-960): with the UI widened (rt_ortho_x), out toward the
// side it's on by the room the widening made (Video tab "HUD": at the window's edges, the default; within 21:9; or
// left in the middle) - 320 units at 21:9 with the edges, 960 at 32:9.
double game_ui_widened(void);
static struct { float x, y; } g_hud_put[16];  // (the last places rt_hud_pos put HUD pieces; y NAN: any)
static float g_hud_y = NAN;  // (the y of the piece rt_hud_pos is placing)
float rt_hud_x(float x) {
    double k = game_ui_widened();
    static int env = -2;  // (test) LARECOMP_HUD=edges|21:9|middle: instead of the setting
    if (env == -2) {
        const char *e = getenv("LARECOMP_HUD");
        env = !e ? -1 : !strcmp(e, "middle") ? HUD_MIDDLE : !strcmp(e, "21:9") ? HUD_21_9 : HUD_EDGES;
    }
    int place = env >= 0 ? env : g_settings.hud;
    bool game_ui_menu(void);
    if (place == HUD_MIDDLE || !(k > 1.0) || game_ui_menu()) return x;
    if (place == HUD_21_9 && k > (21.0 / 9.0) / (16.0 / 9.0)) k = (21.0 / 9.0) / (16.0 / 9.0);
    float d = (float)(960.0 * (k - 1.0));
    float out = x < 0 ? x - d : x > 0 ? x + d : x;
    static _Atomic unsigned next;  // (where the pieces were put: game_hud_near)
    bool seen = false;
    for (int i = 0; i < 16; i++) seen |= fabsf(g_hud_put[i].x - out) < 1 && (g_hud_put[i].y == g_hud_y ||
                                                                           (isnan(g_hud_put[i].y) && isnan(g_hud_y)));
    if (!seen) {
        unsigned j = next++ % 16;
        g_hud_put[j].x = out, g_hud_put[j].y = g_hud_y;
        static int log_ui = -1;
        if (log_ui < 0) log_ui = getenv("LARECOMP_LOG_UI") != NULL;
        if (log_ui) LOG("[ui] HUD piece at x %.0f (was %.0f)\n", out, x);
    }
    return out;
}

static struct { uint64_t piece; float moved, x; } g_side[32];  // (right-hand pieces: ui_side_pieces_frame)
static int g_n_side;

// A 2D piece the game has just made (tools/patches.py: the piece object, its model's name): the battle's pieces at the
// screen's right side - the Hint / Cheer / Flee / Buy Time buttons ("MeterButton"), the Ring Moves panel ("RingInfo")
// and the guide along the bottom ("KeyGuideBar") - go to the window's right side with the HUD's setting (their
// position, +0x30, the model's offset: 0 as made; ui_side_pieces_frame). (test) LARECOMP_LOG_UI=1 logs each model's
// name the first time one is made.
void rt_ui_piece_made(uint64_t piece, uint64_t name_ptr) {
    char n[48] = "";
    if (name_ptr >= MAIN_BASE && name_ptr < HEAP_BASE + HEAP_MAX)
        snprintf(n, sizeof n, "%s", (const char *)(uintptr_t)name_ptr);
    static int log_ui = -1;
    if (log_ui < 0) log_ui = getenv("LARECOMP_LOG_UI") != NULL;
    if (log_ui) {
        static char seen[256][48];
        static int nseen;
        bool was = false;
        for (int i = 0; i < nseen && !was; i++) was = !strcmp(seen[i], n);
        if (!was && nseen < 256) {
            snprintf(seen[nseen++], 48, "%s", n);
            LOG("[ui] piece \"%s\" (%llx)\n", n, (unsigned long long)piece);
        }
    }
    static const char *const right[] = {"MeterButton", "RingInfo", "KeyGuideBar"};
    bool is_right = false;
    for (unsigned i = 0; i < sizeof right / sizeof right[0]; i++) is_right |= !strcmp(n, right[i]);
    const char *more = getenv("LARECOMP_UI_RIGHT");  // (test) more models' names, "a,b,c": right-hand pieces too
    for (const char *p = more; p && *p && !is_right;) {
        size_t l = strcspn(p, ",");
        is_right = l == strlen(n) && !strncmp(p, n, l);
        p += l + (p[l] == ',');
    }
    int i = 0;
    while (i < g_n_side && g_side[i].piece != piece) i++;
    if (is_right && piece) {
        if (i == g_n_side && g_n_side < 32) g_n_side++;
        if (i < 32) g_side[i].piece = piece, g_side[i].moved = 0, g_side[i].x = NAN;
    } else if (i < g_n_side) {
        g_side[i] = g_side[--g_n_side];  // (its pool slot is another piece now)
    }
}

// Each frame (game_pace_present): the right-hand pieces as far right as the HUD's setting puts the HUD (rt_hud_x) -
// again after the game moves one itself (its position isn't where this left it)
static void ui_side_pieces_frame(void) {
    for (int i = 0; i < g_n_side; i++) {
        volatile float *px = (volatile float *)(uintptr_t)(g_side[i].piece + 0x30);
        float now = *px;
        if (now != g_side[i].x) g_side[i].moved = 0;  // (the game's own position: from it)
        float base = now - g_side[i].moved;
        float want = rt_hud_x(base + 0.5f) - 0.5f - base;  // (0 as made: counted as the right side's)
        *px = base + want;
        g_side[i].moved = want, g_side[i].x = base + want;
    }
}

// A 2D draw from x0 to x1 (UI units) is at a HUD piece rt_hud_pos put out past the 16:9 screen's side - exec.c leaves
// it, not 2D parked out of view: a left-hand piece's text and icons are from a little left of its place to 450 right
// of it, a right-hand piece's the other way round
// (and within 150 up or down of it, when its y is known)
bool game_hud_near(float x0, float x1, float y0, float y1) {
    for (int i = 0; i < 16; i++) {
        float p = g_hud_put[i].x, py = g_hud_put[i].y;
        if (!isnan(py) && (y1 < py - 150 || y0 > py + 150)) continue;
        if (p < 0 && x1 >= p - 100 && x0 <= p + 450) return true;
        if (p > 0 && x0 <= p + 100 && x1 >= p - 450) return true;
    }
    return false;
}

// A field HUD piece's position as the game places it (tools/patches.py HUD_POS_STORES: x, y, ... at pos): its x out to
// the side (rt_hud_x)
void rt_hud_pos(uint64_t pos) {
    volatile float *p = (volatile float *)(uintptr_t)pos;
    static int watch = -1;  // (test) LARECOMP_WATCH_HUD=1: who reads a HUD piece's position (runtime/dispatch.c watch)
    if (watch < 0) watch = getenv("LARECOMP_WATCH_HUD") != NULL;
    if (watch == 1) {
        extern uint64_t g_watch_lo, g_watch_hi;
        extern void watch_arm(void);
        g_watch_lo = pos, g_watch_hi = pos + 16, watch = 2;
        LOG("[ui] watching HUD piece position %llx\n", (unsigned long long)pos);
        watch_arm();
    }
    g_hud_y = p[1];
    p[0] = rt_hud_x(p[0]);
    g_hud_y = NAN;
}

// 2D past the 16:9 screen's sides is out of view as the game means it (exec.c): in the field - not in battles, where
// its pieces at the side are moved there (ui_side_pieces_frame), nor in menus (kept to the 16:9 middle)
bool game_ui_hide_parked(void) { return (*(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a0d8) & 0x48) == 0; }

// A menu is up (the pause menu: the game's pause flags, [main + 0x184a0d8], have bit 3 - 0x9 with the menu, 0x5 in
// talks and events, 0x41 in battles, 0 in play): exec.c keeps its 2D to the 16:9 middle, the HUD stays in place.
bool game_ui_menu(void) { return (*(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a0d8) & 8) != 0; }

// The widening the game's UI was last drawn with (1: none, or not yet)
double game_ui_widened(void) {
    uint32_t kb = g_ui_k_bits;
    float k;
    memcpy(&k, &kb, 4);
    return kb && k > 1.0f ? k : 1.0;
}

// The game's world-to-screen projection, as it stores its result (tools/patches.py; the point's x and y on the
// screen, -1..1, through the camera's view and projection): for the UI that places things over characters - speech
// bubbles' tails, prompts - x goes into the middle 16:9's terms when the camera's projection is widened
// (rt_cam_aspect): the UI is boxed into that middle (exec.c ui_boxed), so a bubble over someone out to the side was
// pulled in toward the middle by the widening (1.33 at 21:9, 2 at 32:9); with this it's over them, past the box if
// need be. Only the callers below (return addresses, less 0x7000000000; sorted) - the game's others (game logic: what
// is on screen) keep the wider picture's values. (test) LARECOMP_LOG_PROJ=1 logs each caller the first times it
// projects (with the frame), LARECOMP_PROJ_UI=<hex,hex,...> takes those return addresses instead of the list.
static const uint32_t proj_ui_callers[] = {0};
static _Thread_local uint64_t g_proj_cam;  // (the camera of the projection running)

static bool proj_ui_caller(uint32_t lr) {
    static int init;
    static uint32_t env[64];
    static int nenv = -1;
    if (!init) {
        init = 1;
        const char *e = getenv("LARECOMP_PROJ_UI");
        if (e) {
            nenv = 0;
            for (const char *p = e; *p && nenv < 64;) {
                char *end;
                unsigned long v = strtoul(p, &end, 16);
                if (end == p) break;
                env[nenv++] = (uint32_t)v;
                p = *end == ',' ? end + 1 : end;
            }
        }
    }
    if (nenv >= 0) {
        for (int i = 0; i < nenv; i++) if (env[i] == lr) return true;
        return false;
    }
    size_t lo = 0, hi = sizeof proj_ui_callers / sizeof proj_ui_callers[0];
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (proj_ui_callers[m] < lr) lo = m + 1;
        else hi = m;
    }
    return lo < sizeof proj_ui_callers / sizeof proj_ui_callers[0] && proj_ui_callers[lo] == lr && lr;
}

static void proj_probe(uint32_t lr, uint64_t cam, const float *out) {
    static int log_proj = -1;
    if (log_proj < 0) log_proj = getenv("LARECOMP_LOG_PROJ") != NULL;
    if (!log_proj) return;
    static struct { uint32_t lr; uint8_t n; uint32_t calls; float x; } seen[1024];
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint64_t window_at;
    extern uint64_t renderer_present_count(void);
    uint64_t fr = renderer_present_count();
    pthread_mutex_lock(&lock);
    unsigned h = (lr * 2654435761u) >> 22;
    while (seen[h].lr && seen[h].lr != lr) h = (h + 1) & 1023;
    seen[h].lr = lr;
    seen[h].calls++, seen[h].x = out[0];
    if (seen[h].n < 2) {
        seen[h].n++;
        uint64_t params = cam ? *(uint64_t *)(uintptr_t)(cam + 0x200) : 0;
        LOG("[proj] frame %llu from %x: camera %llx aspect %08x, x %.4f y %.4f\n", (unsigned long long)fr, lr,
            (unsigned long long)cam, params ? *(uint32_t *)(uintptr_t)(params + 0x20) : 0u, out[0], out[1]);
    }
    if (fr >= window_at + 300) {  // (each 300 frames: who projected, how often, the last x)
        char line[1500];
        int l = snprintf(line, sizeof line, "[proj] frames %llu-%llu:", (unsigned long long)window_at,
                         (unsigned long long)fr);
        for (int i = 0; i < 1024; i++)
            if (seen[i].calls) {
                if (l < (int)sizeof line - 40)
                    l += snprintf(line + l, sizeof line - l, " %x x%u (%.2f)", seen[i].lr, seen[i].calls, seen[i].x);
                seen[i].calls = 0;
            }
        LOG("%s\n", line);
        window_at = fr;
    }
    pthread_mutex_unlock(&lock);
}

void rt_proj_enter(uint64_t cam) { g_proj_cam = cam; }

void rt_proj_out_entered(uint64_t ret, uint64_t out_addr) {
    uint64_t cam = g_proj_cam;
    float *out = (float *)(uintptr_t)out_addr;
    uint32_t lr = (uint32_t)(ret - 0x7000000000ull);
    proj_probe(lr, cam, out);
    double k = g_cam_k;
    if (k == 1.0 || !proj_ui_caller(lr)) return;
    uint64_t params = cam ? *(uint64_t *)(uintptr_t)(cam + 0x200) : 0;  // (the camera's: near, far, field of view, aspect)
    if (!params || *(uint32_t *)(uintptr_t)(params + 0x20) != 0x3FE38E39u) return;  // (not a widened camera)
    out[0] = (float)(out[0] * k);
}

// Reboot: the UI cameras are made again
RT_ON_RESET(ui_cameras_reset) {
    g_n_ui_projections = 0;
    g_making_ui_camera = 0;
    g_ui_k_bits = 0;
    g_n_side = 0;
}
