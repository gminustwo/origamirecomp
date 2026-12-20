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
static _Atomic bool g_area_in;  // a map has been entered since the game booted
const char *game_level_name(void) { return g_area[g_area_cur]; }
// The same for the Discord status: "-" again after a reboot (the save sync still wants the last one then, as it
// uploads what was saved there)
const char *game_map_now(void) { return g_area_in ? g_area[g_area_cur] : "-"; }

void game_romfs_read(const char *path) {
    char name[64] = "";
    extern void presence_romfs_read(const char *path);  // runtime/hle/presence.c: the places' names
    presence_romfs_read(path);
    if (strncmp(path, "map/field/", 10)) return;
    const char *p = path + 10;
    size_t n = strcspn(p, "/.");
    if (!n || n >= sizeof name || strcmp(p + n, ".csb.zst")) return;
    memcpy(name, p, n);
    name[n] = 0;
    char now[96];
    snprintf(now, sizeof now, "%s", name);
    int cur = g_area_cur;
    if (g_area_in && !strcmp(g_area[cur], now)) return;
    snprintf(g_area[!cur], sizeof g_area[0], "%s", now);
    g_area_cur = !cur;
    g_area_in = true;
    LOG("[state] area %s\n", now);
}

// A battle is going (the game's pause flags, [main + 0x184a0d8], bit 6: game_ui_menu), as of the last frame presented:
// for the Discord status' thread (runtime/hle/presence.c), which reads none of the game's memory itself
static _Atomic bool g_battle;
bool game_in_battle(void) { return g_battle; }

RT_ON_RESET(area_reset) { g_area_in = false, g_battle = false; }  // (reboot: Quit to Start Screen)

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

extern _Atomic int g_game_turbo;  // (fast-forward's speed: game_ff_frame below)
int rt_mod(int id) {
    static _Atomic int seen;  // (each mod's first look, logged: the game reached that code)
    int on;
    extern uint32_t mods_code_mask(void);
    switch (id) {
    // (fast-forward: the game's own 30 FPS stepping, whatever the setting - game_ff_frame)
    case MOD_FPS60: on = game_frame_rate() >= 60 && !g_game_turbo; break;
    case MOD_FPS_FREE: on = game_frame_rate() > 60 && !g_game_turbo; break;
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

// The step for a loop that runs once for each vsync in it (tools/patches.py JUMP_STEP_READS: Mario's jump): the whole
// steps above 60 FPS. At 30 and 60 the game's own step as it is, not cut to a whole number: were the game's clock slowed,
// its 0.6 would be 0 there and Mario would hang in the air.
float rt_loop_steps(uint64_t key, float step) {
    return rt_mod(MOD_FPS_FREE) ? (float)rt_whole_steps(key, step) : step;
}

// The game's frame step at 30 and 60 FPS (tools/patches.py FRAME_VSYNCS): the 60 Hz vsyncs since its last frame as it
// counts them - plus 0.1, truncated: `counted` is the sum before the truncation - with what the truncation drops
// carried into the next frame, so a frame rate under the setting keeps the game's speed (issue #14: at the 60 FPS
// setting, 50 FPS ran the game at 50/60 of it). Whole steps still, at least the game's own (1 at 60, 2 at 30): at 50
// FPS 1, 1, 1, 1, 2. A frame within a fiftieth of a vsync of whole ones is taken as on time (the pacer's 60.000 Hz
// against the game's 59.94 Hz vsync would otherwise add up to a step of 2 every 20 s or so), and frames quicker than
// the least step (the pacer catching up after a late one) are owed back, up to a vsync: the late frame's time isn't
// counted twice. The game's own number above 60 FPS (its step the fraction) and in fast-forward (its 30 FPS steps, two
// a frame however soon the frames come). The log's speed is the game's own step (game_pace_present).
static struct { uint64_t obj; float carry; } g_step_carry[8];  // (each frame-step object its own: rt_frame_vsyncs)
RT_ON_RESET(step_carry_reset) { memset(g_step_carry, 0, sizeof g_step_carry); }  // (reboot: the objects made again)
uint32_t rt_frame_vsyncs(uint64_t obj, float counted) {
    int32_t own = counted != counted ? 0 : counted >= 2147483647.0f ? INT32_MAX : counted <= -2147483648.0f ? INT32_MIN
                : (int32_t)counted;
    // (the game's frame-step object, [main + 0x184a020], and any other the function is called for)
    __typeof__(g_step_carry[0]) *slot = g_step_carry;
    unsigned i = 0;
    while (i < 8 && slot[i].obj && slot[i].obj != obj) i++;
    if (i == 8) return (uint32_t)own;
    if (!slot[i].obj) {
        slot[i].obj = obj;
        LOG("[steps] frame-step object %u at %llx%s\n", i, (unsigned long long)obj,
            obj == *(volatile uint64_t *)(uintptr_t)(MAIN_BASE + 0x184a020) ? " (the game's)" : "");
    }
    float *carry = &slot[i].carry;
    static int off = -1;  // (test) LARECOMP_NO_STEP_CARRY=1: truncated as the game does, to compare
    if (off < 0) off = getenv("LARECOMP_NO_STEP_CARRY") != NULL;
    if (off || g_game_turbo || rt_mod(MOD_FPS_FREE) || !(counted >= 0 && counted < 1000)) {
        *carry = 0;
        return (uint32_t)own;
    }
    int32_t least = rt_mod(MOD_FPS60) ? 1 : 2;
    float took = counted - 0.1f, whole = rintf(took);  // (the game's +0.1, [main + 0xb00914])
    if (fabsf(took - whole) < 0.02f) took = whole;
    float sum = *carry + took;
    int32_t steps = (int32_t)floorf(sum + 1e-4f);
    if (steps < least) steps = least;
    *carry = fmaxf(sum - (float)steps, -1.0f);
    if (steps > 8) *carry = 0;  // (a load or a hitch: the game holds its step to a limit, and the time is let go)
    static bool told;
    if (steps > (own > least ? own : least) && !told) {
        told = true;
        LOG("[steps] a frame took %.2f vsyncs at the %d FPS setting: what the game's whole steps leave over is carried "
            "into the next frames, so it keeps its speed (LARECOMP_NO_STEP_CARRY=1: not)\n", (double)(counted - 0.1f),
            least == 1 ? 60 : 30);
    }
    return (uint32_t)steps;
}

// The step as a 30 FPS frame has it, for a distance per frame (tools/patches.py CONFETTI_STEP_READ)
float rt_step_at_30(float step) {
    float scaled = step * (float)game_frame_rate() / 30.0f;
    float at_30 = scaled <= 2.0f ? scaled : step > 2.0f ? step : 2.0f;  // (fast-forward already steps 2)
    static int log = -1, logged;  // (test) LARECOMP_LOG_STEPS=1: the first few, as the vacuum gets them
    if (log < 0) log = getenv("LARECOMP_LOG_STEPS") != NULL;
    if (log && logged < 3) {
        logged++;
        LOG("[steps] confetti vacuum at %d FPS: step %.3f -> %.3f\n", game_frame_rate(), (double)step, (double)at_30);
    }
    return at_30;
}

// Where an attack screen's enemy name tag goes (tools/patches.py NAME_TAG_STATES, NAME_TAG_STORES). Each frame the game
// slides the tag toward home by the time passed, then moves it back by its row's whole stagger however short the frame
// was: above 30 FPS the back rows' tags never arrived. Here the stagger is scaled by the time passed too, giving 30 FPS's
// motion at any.
static __thread const uint32_t *name_tag_state;  // (the tag being moved: the game reuses the register before it stores)
void rt_name_tag_state(uint64_t at) { name_tag_state = (const uint32_t *)(uintptr_t)at; }
float rt_name_tag_x(uint64_t was_at, float now, float slide) {
    const float home = 870.0f, slide_30 = 160.0f;  // (the game's: its rest position, and the slide of a 30 FPS frame)
    static int off = -1;  // (test) LARECOMP_NO_NAME_TAG_FIX=1: the game's own, to compare
    if (off < 0) off = getenv("LARECOMP_NO_NAME_TAG_FIX") != NULL;
    if (off || *name_tag_state != 1) return now;   // (only a tag sliding in or resting is staggered)
    float was = *(const float *)(uintptr_t)was_at;
    float stagger = now - fmaxf(was > home ? was - slide : was, home);
    return fmaxf(was - slide + stagger * (slide / slide_30), home + stagger);
}

// The same for a step handed to an animation (tools/patches.py WHOLE_STEP_ARGS: the battle's action list sliding in),
// added up per animation (obj) instead of per clock: a table of the animations stepped lately (each frame's first call
// adds that frame's step; another call in the same frame gets the same whole steps). An animation not stepped for 10 s
// gives its place up. (The game's own number at 30 and 60 FPS, a step of 0 - nothing to add - and when the table is
// full.)
uint32_t rt_whole_steps_of(uint64_t obj, float step) {
    uint32_t own = !(step > 0) ? 0 : step >= 4294967295.0f ? UINT32_MAX : (uint32_t)step;
    static int off = -1;  // (test) LARECOMP_NO_WHOLE_STEPS=1: the game's own number, to compare
    if (off < 0) off = getenv("LARECOMP_NO_WHOLE_STEPS") != NULL;
    if (off || !(step > 0 && step < 1000) || !rt_mod(MOD_FPS_FREE)) return own;
    enum { N = 512 };
    static struct { uint64_t obj; uint32_t frame; float acc; uint32_t whole; } slot[N];
    uint32_t frame = *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a000);  // (the game's frame number)
    unsigned h = (unsigned)((obj >> 4) * 2654435761u) % N, i = h, free = N;
    for (unsigned n = 0; n < 32; n++, i = (i + 1) % N) {
        if (slot[i].obj == obj) break;
        if (free == N && (!slot[i].obj || frame - slot[i].frame > 1200)) free = i;  // (empty, or long unused)
    }
    if (slot[i].obj != obj) {
        if (free == N) return own;
        i = free, slot[i].obj = obj, slot[i].frame = frame - 1, slot[i].acc = 0;
    }
    if (slot[i].frame != frame) {
        slot[i].frame = frame;
        slot[i].acc += step;
        slot[i].whole = (uint32_t)slot[i].acc;
        slot[i].acc -= (float)slot[i].whole;
    }
    return slot[i].whole;
}

// Scripts' frames above 30 FPS. The game's events, puzzles and many objects are AngelScript (romfs script/**), run as
// script threads the game resumes once a frame; `next_frame()` (0x70005c5db0) gives up the rest of the frame. Most
// scripts that loop on it scale what they do by the frame's time (get_field_frame_count() and the like: the frame's
// step), but some count frames: Overlook Tower's 3rd floor moves its pencil missiles a fixed distance a frame and
// times their waves in frames (THIRDFLOOR_MISSILE::UpdateMissile, Phase_INSIDE, cMissile::Update_Curve, ...), so at 60
// FPS they flew twice as fast and the ladder switch was never hit. Above 30 FPS (tools/patches.py SCRIPT_NEXT_FRAME)
// next_frame() called by a script function that hasn't read the frame's time returns once 2 vsyncs of the script's
// clock have passed - one of the game's own 30 FPS frames; what's left over is carried into the next one, so 90 and
// 144 FPS keep 30 a second on average. A function that reads the frame's time (SCRIPT_TIME_READS: the
// get_*_frame_count / get_*_msec_count natives) runs every frame from then on, as before. While a script waits that
// way, button presses (SCRIPT_PAD_LOADS: the trigger, repeat and release words its IsTrig* / IsRepeat* / IsRelease*
// natives read) are kept, and it sees those of the frames it waited through: a press lasts one frame at 60, and a
// script looking every second frame would miss half of them. 30 FPS: the game's own. LARECOMP_NO_SCRIPT_PACE=1 (test)
// turns it off, to compare.
// The calling script function: the script thread's AngelScript context ([thread + 0x18], AngelScript 2.30.2's
// asCContext: +0x10 its engine, +0x20 the function running), checked against the function's own engine pointer (+0x18
// of an asCScriptFunction; its name, an asCString, at +0x48). Not found: the game's own next frame.
typedef struct {
    uint64_t thread, func;
    uint32_t call_frame, last_frame, end_frame, resume_frame;
    float rem, carry;
    uint8_t waiting, time_read;
} PaceThread;
typedef struct { uint64_t func; uint32_t steps; uint8_t time_aware, seen; } PaceFunc;  // (steps: LARECOMP_LOG_PACE)
// Script functions that count frames only for looks and run every frame anyway: smoother above 30 FPS, a little
// quicker. Run_DistantViewRotate (Overlook Tower's floors): the far scenery turned after the camera through a low-pass
// filter, set each frame - at 30 FPS frames it stepped behind the camera as it turned.
static const char *const g_pace_smooth[] = {"Run_DistantViewRotate"};
static PaceThread g_pace_t[512];
static PaceFunc g_pace_f[4096];
static struct { uint32_t frame; uint8_t lo[12], hi[12]; } g_pace_pad[16];  // each frame's pad words, by frame & 15
static atomic_flag g_pace_lock = ATOMIC_FLAG_INIT;
static void pace_lock(void) { while (atomic_flag_test_and_set_explicit(&g_pace_lock, memory_order_acquire)) {} }
static void pace_unlock(void) { atomic_flag_clear_explicit(&g_pace_lock, memory_order_release); }
static int pace_off(void) {
    static int off = -1;
    if (off < 0) off = getenv("LARECOMP_NO_SCRIPT_PACE") != NULL;
    return off || !rt_mod(MOD_FPS60);
}
static int guest_ptr(uint64_t p) { return p >= MAIN_BASE && p < HEAP_BASE + HEAP_MAX && !(p & 7); }
static uint32_t pace_frame(void) { return *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a000); }

static PaceThread *pace_thread(uint64_t thread, uint32_t frame, int add) {
    unsigned n = sizeof g_pace_t / sizeof g_pace_t[0], i = (unsigned)((thread >> 4) * 2654435761u) % n, free = n;
    for (unsigned k = 0; k < 32; k++, i = (i + 1) % n) {
        if (g_pace_t[i].thread == thread) return &g_pace_t[i];
        if (free == n && (!g_pace_t[i].thread || frame - g_pace_t[i].last_frame > 3600)) free = i;  // (empty, or long idle)
    }
    if (!add || free == n) return NULL;
    memset(&g_pace_t[free], 0, sizeof g_pace_t[free]);
    g_pace_t[free].thread = thread, g_pace_t[free].last_frame = frame;
    return &g_pace_t[free];
}
static PaceFunc *pace_func(uint64_t func) {
    unsigned n = sizeof g_pace_f / sizeof g_pace_f[0], i = (unsigned)((func >> 4) * 2654435761u) % n;
    for (unsigned k = 0; k < 64; k++, i = (i + 1) % n) {
        if (g_pace_f[i].func == func) return &g_pace_f[i];
        if (!g_pace_f[i].func) { g_pace_f[i].func = func; return &g_pace_f[i]; }
    }
    return NULL;
}
static uint64_t pace_script_func(uint64_t thread) {
    uint64_t ctx = LD64(thread + 0x18);
    if (!guest_ptr(ctx)) return 0;
    uint64_t engine = LD64(ctx + 0x10), f = LD64(ctx + 0x20);
    return guest_ptr(f) && guest_ptr(engine) && LD64(f + 0x18) == engine ? f : 0;
}
static void pace_func_name(uint64_t f, char *out, size_t cap) {
    uint32_t len = LD32(f + 0x48);
    const char *s = len <= 11 ? (const char *)(uintptr_t)(f + 0x50) : NULL;
    if (len > 11 && guest_ptr(LD64(f + 0x50) & ~7ull)) s = (const char *)(uintptr_t)LD64(f + 0x50);
    if (!s || len >= cap) { snprintf(out, cap, "?"); return; }
    for (uint32_t i = 0; i < len; i++) out[i] = s[i] >= 32 && s[i] < 127 ? s[i] : '?';
    out[len] = 0;
}
static void pace_log(uint64_t f, const char *what) {
    static int lines;
    char name[64];
    if (lines >= 200) return;
    if (++lines == 200) { LOG("[script] (no more lines about script frames)\n"); return; }
    pace_func_name(f, name, sizeof name);
    LOG("[script] %s (%llx): %s\n", name, (unsigned long long)f, what);
}
// The pad's words for this frame (the first look at it this frame): [main + 0x184a010], +0xc.. and +0x32c.. (repeat,
// trigger, release; the two sets of pad natives)
static void pace_pad_sample(uint32_t frame) {
    unsigned k = frame & 15;
    if (g_pace_pad[k].frame == frame) return;
    uint64_t pad = LD64(MAIN_BASE + 0x184a010);
    if (!guest_ptr(pad)) return;
    memcpy(g_pace_pad[k].lo, (const void *)(uintptr_t)(pad + 0xc), 12);
    memcpy(g_pace_pad[k].hi, (const void *)(uintptr_t)(pad + 0x32c), 12);
    g_pace_pad[k].frame = frame;
}

// (test) LARECOMP_LOG_SCRIPT_PACE=1: every 10 s, how many times a second each script function went on from next_frame()
static void pace_rates(void) {
    static int on = -1;
    static uint64_t t0;
    if (on < 0) on = getenv("LARECOMP_LOG_SCRIPT_PACE") != NULL;
    if (!on) return;
    uint64_t now = plat_now_ns();
    if (!t0) t0 = now;
    if (now - t0 < 10000000000ull) return;
    double s = (now - t0) / 1e9;
    t0 = now;
    for (unsigned i = 0; i < sizeof g_pace_f / sizeof g_pace_f[0]; i++) {
        PaceFunc *pf = &g_pace_f[i];
        if (!pf->func || !pf->steps) continue;
        char name[64];
        pace_func_name(pf->func, name, sizeof name);
        LOG("[script] %s: %.1f a second (%s)\n", name, pf->steps / s, pf->time_aware ? "every frame" : "30 FPS frames");
        pf->steps = 0;
    }
}

// next_frame()'s step (its `ldr s8, [x8]`, the script's clock's step this frame; the script thread x22): the step - it
// goes on next frame - or 0, asked again next frame (the game's own way with a stopped clock).
uint32_t rt_script_next_frame(uint64_t thread, uint32_t step_bits) {
    float step;
    memcpy(&step, &step_bits, 4);
    if (pace_off()) return step_bits;
    uint32_t frame = pace_frame();
    pace_lock();
    pace_pad_sample(frame);
    PaceThread *t = pace_thread(thread, frame, 1);
    if (!t) { pace_unlock(); return step_bits; }
    if (!t->waiting || frame - t->last_frame > 1) {  // a new call (not this one asked again)
        uint64_t f = pace_script_func(thread);
        PaceFunc *pf = f ? pace_func(f) : NULL;
        if (pf && t->time_read && !pf->time_aware) {
            pf->time_aware = 1;
            if (pf->seen) pace_log(f, "reads the frame's time: every frame");
        }
        if (pf && !pf->seen) {
            pf->seen = 1;
            char name[64];
            pace_func_name(f, name, sizeof name);
            for (unsigned i = 0; i < sizeof g_pace_smooth / sizeof g_pace_smooth[0]; i++)
                if (!strcmp(name, g_pace_smooth[i])) pf->time_aware = 1;
            pace_log(f, pf->time_aware ? "every frame" : "counts frames: one every 1/30 s");
        }
        t->time_read = 0, t->func = f, t->resume_frame = 0;
        if (!pf || pf->time_aware) {  // the game's own next frame
            t->waiting = 0, t->last_frame = frame;
            if (pf) pf->steps++;
            pace_rates();
            pace_unlock();
            return step_bits;
        }
        t->rem = 2.0f + (t->end_frame + 1 == frame ? t->carry : 0.0f);  // (straight back: the last one's overshoot)
        t->call_frame = frame, t->waiting = 1;
    }
    t->last_frame = frame;
    if (!(step > 0)) { pace_unlock(); return 0; }  // (the clock stopped: no time passed)
    t->rem -= step;
    if (t->rem > 0.001f) { pace_unlock(); return 0; }
    t->carry = t->rem < -1.0f ? 0.0f : t->rem;
    t->waiting = 0, t->end_frame = frame, t->resume_frame = frame + 1;
    PaceFunc *pf = t->func ? pace_func(t->func) : NULL;
    if (pf) pf->steps++;
    pace_rates();
    pace_unlock();
    return step_bits;
}

// A script reading the frame's time (the get_*_frame_count / get_*_msec_count natives, as they find the script
// thread's clock): its function runs every frame from its next next_frame() on.
static _Thread_local uint64_t g_time_thread;  // (the script thread that asked last here: field_step_whole)
void rt_script_time_read(uint64_t thread) {
    g_time_thread = thread;
    if (pace_off()) return;
    pace_lock();
    PaceThread *t = pace_thread(thread, pace_frame(), 1);
    if (t) t->time_read = 1;
    pace_unlock();
}

// Scripts that count frames in whole numbers, above 60 FPS. get_field_frame_count() (0x70005c6b70) gives the field's step
// this frame, in 60 Hz vsyncs: 2 at 30 FPS, 1 at 60, a fraction above (0.5 at 120). Nearly all scripts keep it a float;
// four make it whole at once - `count += int(get_field_frame_count())` - and got 0 every frame there, so that count never
// ended or what it moves stood still: the Earth Vellumental Temple's sliding rocks (W1C3_BigTurtle_MoveRock), a wall of
// Thwomps (W2C4_PressWall), what rains down in W6C1 (W6C1_RainFallUnit) and characters on patrol (npc_pat). A script about
// to make the step whole gets whole steps instead, added up from frame to frame (rt_whole_steps); every other script gets
// the step as it is. (Found with TTYD's issue #13, the same in its scripts: its runtime/hle/scriptstep.c.)
#define FIELD_STEP 0x70005c6b70ull
enum { BC_CALLSYS = 61, BC_CpyRtoV4 = 85, BC_fTOi = 102, BC_ADDf = 120 };  // (AngelScript's, a word's low byte)
static GuestFn g_field_step;

// The calling script's next instructions: the step into a variable (CpyRtoV4), then it or a sum with it (ADDf, two
// words) made whole (fTOi). The context's program pointer (+0x1f0) is still at the call itself, two words.
static bool field_step_whole(void) {
    uint64_t ctx = g_time_thread ? LD64(g_time_thread + 0x18) : 0, pc = guest_ptr(ctx) ? LD64(ctx + 0x1f0) : 0;
    if ((pc & 3) || pc < HEAP_BASE || pc + 24 > HEAP_BASE + HEAP_MAX) return false;
    if ((LD32(pc) & 0xff) != BC_CALLSYS || (LD32(pc + 8) & 0xff) != BC_CpyRtoV4) return false;
    uint32_t next = LD32(pc + 12) & 0xff;
    return next == BC_fTOi || (next == BC_ADDf && (LD32(pc + 20) & 0xff) == BC_fTOi);
}

static void rt_field_step(Cpu *c) {
    g_time_thread = 0;
    g_field_step(c);
    float step;  // (returned in s0)
    memcpy(&step, &c->v[0], sizeof step);
    if (step == truncf(step) || !field_step_whole()) return;  // (whole already at 30 and 60 FPS)
    static int off = -1;  // (test) LARECOMP_NO_SCRIPT_WHOLE=1: the step as it is, to compare
    if (off < 0) off = getenv("LARECOMP_NO_SCRIPT_WHOLE") != NULL;
    if (off) return;
    static uint64_t seen[16];  // (each such function's first time, logged)
    uint64_t f = pace_script_func(g_time_thread);
    for (unsigned i = 0; f && i < 16; i++)
        if (seen[i] == f) break;
        else if (!seen[i]) { seen[i] = f, pace_log(f, "counts whole steps, added up from frame to frame"); break; }
    step = (float)rt_whole_steps(FIELD_STEP, step);
    uint32_t bits;
    memcpy(&bits, &step, sizeof bits);
    c->v[0] = bits;
}

static void script_step_hooks_init(void) {
    static bool hooked;
    if (hooked) return;
    g_field_step = dispatch_lookup(FIELD_STEP);
    if (!g_field_step) return;
    hle_override(FIELD_STEP, rt_field_step, "get_field_frame_count");
    hooked = true;
}

// (test) LARECOMP_PICTURE_LIMIT=<bytes>: less room for a save slot's picture (a JPEG, 24 KB at most) than the game
// gives, so it doesn't fit anywhere: the encoder fails by longjmp (runtime/dispatch.c rt_setjmp) and the game tries a
// lower quality. 0: the game's own room. Either way each try is logged.
static GuestFn g_picture_encode;
static uint64_t g_picture_limit;
static void rt_picture_encode(Cpu *c) {  // (encoder, &size, out, room, ...) -> 0, -65: doesn't fit
    uint64_t size = c->x[1], room = c->x[3], sp = c->sp, x19 = c->x[19], x29 = c->x[29];
    if (g_picture_limit && g_picture_limit < room) c->x[3] = room = g_picture_limit;
    g_picture_encode(c);
    LOG("[picture] room for %llu bytes: %d, %llu bytes; registers %s\n", (unsigned long long)room, (int32_t)c->x[0],
        (unsigned long long)(c->x[0] ? 0 : LD64(size)), c->sp == sp && c->x[19] == x19 && c->x[29] == x29 ? "kept" : "CHANGED");
}

static void picture_hook_init(void) {
    const char *e = getenv("LARECOMP_PICTURE_LIMIT");
    if (!e || g_picture_encode) return;
    g_picture_limit = strtoull(e, NULL, 0);
    uint64_t a = loader_find_symbol("_ZN2nn5image11JpegEncoder6EncodeEPmPvmS3_mPNS0_11ExifBuilderE");
    if (a && (g_picture_encode = dispatch_lookup(a))) hle_override(a, rt_picture_encode, "JpegEncoder::Encode");
}

// A script's pad native loading a byte or word of the repeat / trigger / release words (thread: the script thread):
// as it is, or - on the frame a script waiting for its next 30 FPS frame goes on - with the presses of the frames it
// waited through.
uint32_t rt_script_pad(uint64_t thread, uint64_t ea, int size, uint32_t live) {
    if (pace_off()) return live;
    uint64_t pad = LD64(MAIN_BASE + 0x184a010);
    int off = (int)(ea - pad), lo = off >= 0xc && off + size <= 0x18, hi = off >= 0x32c && off + size <= 0x338;
    if (!lo && !hi) return live;
    uint32_t frame = pace_frame(), v = live;
    pace_lock();
    PaceThread *t = pace_thread(thread, frame, 0);
    if (t && t->resume_frame == frame && frame - t->call_frame <= 16) {
        for (uint32_t f = t->call_frame + 1; f != frame; f++) {
            unsigned k = f & 15;
            if (g_pace_pad[k].frame != f) continue;
            uint32_t w = 0;
            memcpy(&w, (lo ? g_pace_pad[k].lo + (off - 0xc) : g_pace_pad[k].hi + (off - 0x32c)), (size_t)size);
            v |= w;
        }
    }
    pace_unlock();
    return v;
}

// The battle ring's timer counting down (tools/patches.py RING_COUNTDOWN: 0x70008da79c, the timer object's +0x220,
// in 1/60 s): its whole steps, or none while the Cheats tab's Infinite ring time is on - the timer stands still where
// the battle set it (and the steps still add up, so it goes on evenly when the cheat is turned off).
int32_t rt_ring_countdown(uint64_t key, float step) {
    int32_t n = rt_whole_steps(key, step);
    return g_settings.cheat_inf_ring_time ? 0 : n;
}

// The battle ring taking a move (tools/patches.py RING_MOVE_TAKEN: wld::btl::seq::PuzzleMoveRing's update storing the
// moves left, wld::btl::mr::MagicRing's +0x1c): the count it would store, or the count as it was while the Cheats
// tab's Infinite ring moves is on.
uint32_t rt_ring_move_taken(uint32_t left, uint32_t was) {
    return g_settings.cheat_inf_ring_moves ? was : left;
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

// The game's own Motion Controls option (its pause menu's Settings; "enable_sixaxis_sensor" in the save's cf.bin), kept
// as the Motion tab's "Motion controls" says (g_settings.motion_controls), each frame: a byte in the same record as
// the cheats', + 0x226c (the config's JSON read and write, 0x70002b6ae8, names it; the game's menu toggle,
// 0x700092d9b0, writes it). The game's default is on, and with it the 1000-Fold Arms move only by the controller's
// motion: on a controller without a gyro (an Xbox pad, Steam Input's stand-in) they didn't move at all, stuck at the
// first magic circle in Whispering Woods (2026-12-06: shots of the stick moving them with it off and not with it on).
// The setting (on by default, as the game's own; the Motion tab, on the start screen too, has it before the game
// starts, for a controller without a gyro) wins over a save's cf.bin; a change made in the game's own menu (while
// its pause menu is up) becomes the setting.
static void motion_option_frame(void) {
    uint64_t p = *(volatile uint64_t *)(uintptr_t)(MAIN_BASE + 0x184a078);
    if (p < HEAP_BASE || p >= HEAP_BASE + HEAP_MAX - 0x2300) return;
    volatile uint8_t *opt = (volatile uint8_t *)(uintptr_t)(p + 0x226c);
    uint8_t now = *opt, want = g_settings.motion_controls ? 1 : 0;
    if (now > 1) return;  // (not the record)
    static int kept = -1;  // (the value last written or taken)
    if (now == want) { kept = want; return; }
    extern bool game_ui_menu(void);
    if (kept == want && game_ui_menu()) {  // the player switched it in the game's own menu
        g_settings.motion_controls = now;
        kept = now;
        LOG("[settings] motion controls %s in the game's menu: the Motion tab's Motion controls follows\n",
            now ? "on" : "off");
        settings_save();
        return;
    }
    static int nlog;
    if (nlog++ < 20)
        LOG("[settings] the game's Motion Controls %s -> %s (the Motion tab's Motion controls)\n", now ? "on" : "off",
            want ? "on" : "off");
    *opt = want;
    kept = want;
}

// The Switch presents at the display's vsync times the window's present interval and blocks until then; the host
// waits for the frame's deadline the same way (runtime/nvn/objects.c nvnQueuePresentTexture). A frame later than a
// few periods starts the schedule over instead of rushing to catch up. The present is also the game's one known
// per-frame point on its own thread: the mods' Atmosphere cheats run there (runtime/hle/atmocheats.c).
static void ui_side_pieces_frame(void);  // (the 2D pieces moved to the window's right side: below)
// Fast-forward (Gameplay tab; its binding on the Controls tab: the right stick's press, ` on the keyboard): while it's
// held - or from one press to the next, with Fast-forward: Press - the game's frames come g_settings.ff_speed times
// as often (0: as fast as the computer goes), game_pace_present's deadline and the display's vsync (runtime/hle/vi.c,
// which the game's frame loop waits for) both sooner. The game steps its world by the 60 Hz vsyncs since its last
// frame, truncated (tools/patches.py VARIANTS) and held to at least 2 at its own 30 FPS: frames come sooner, the steps
// stay 2, and it all goes that much faster - walking, animations, the scripts' waits, text. At 60 FPS and above (the
// 60 FPS mod lets the step go below 2) frames sooner than a vsync stepped 0 - the world stood still (LARECOMP_LOG_STEPS,
// 120 FPS): so fast-forward runs the game at its own 30 FPS whatever the setting (rt_mod: both frame-rate mods off),
// its frames speed times 30 a second. Not on the start screen, nor while the overlay menu is up. Measured unpaced
// (2026-12-09, this port's dev PC): ~100 fps in Toad Town drawing everything (3x), 500-650 in the opening's lighter
// scenes.
// With it on, A held repeats (input.c fill_state): text goes by without pressing A for every line.
_Atomic int g_game_turbo;  // fast-forward's speed now: 0 off, else times the game's own (FF_UNPACED: unpaced)
#define FF_UNPACED 1000
static void game_ff_frame(void) {
    extern bool input_ff_held(void);  // runtime/hle/input.c: the binding held (not while the overlay menu is up)
    extern bool menu_input_captured(void);
    bool held = !g_start_screen && input_ff_held();
    static bool was_held, toggled;
    if (!g_settings.ff_toggle) toggled = false;
    else if (held && !was_held) toggled = !toggled;
    was_held = held;
    if (menu_input_captured() || g_start_screen) toggled = false;
    bool on = g_settings.ff_toggle ? toggled : held;
    int speed = !on ? 0 : g_settings.ff_speed <= 0 ? FF_UNPACED : g_settings.ff_speed;
    static uint64_t since, frames;
    if (speed) frames++;
    if (speed == g_game_turbo) return;
    static int nlog;
    if (nlog < 400) {
        nlog++;
        if (!g_game_turbo) {
            since = plat_now_ns(), frames = 0;
            char sp[16];
            snprintf(sp, sizeof sp, "%dx", speed);
            LOG("[ff] fast-forward on (%s, %s) in %s\n", speed == FF_UNPACED ? "as fast as it goes" : sp,
                g_settings.ff_toggle ? "pressed" : "held", game_level_name());
        } else if (!speed) {
            double secs = (plat_now_ns() - since) / 1e9;
            LOG("[ff] fast-forward off after %.1f s: %llu frames, %.0f a second\n", secs, (unsigned long long)frames,
                secs > 0 ? frames / secs : 0.0);
        } else LOG("[ff] fast-forward speed %d\n", speed);
        if (nlog == 400) LOG("[ff] (no more lines about fast-forward)\n");
    }
    g_game_turbo = speed;
}

void game_pace_present(int interval) {
    static int once;
    game_ff_frame();
    {   extern void movie_skip_frame(uint64_t buttons);  // runtime/hle/movie.c: Start or A ends a movie playing
        extern _Atomic uint64_t g_input_buttons;
        movie_skip_frame(g_input_buttons);
    }
    if (!once++) {
        extern KThread *kernel_current_thread(void);
        KThread *t = kernel_current_thread();
        LOG("[pace] frames presented by thread %x\n", t ? t->handle : 0);
    }
    atmo_cheats_frame();
    cheats_frame();
    motion_option_frame();
    ui_side_pieces_frame();
    g_battle = (*(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a0d8) & 0x40) != 0;
    {   // (test) LARECOMP_MEMSCAN: runtime/hle/memscan.c
        extern void memscan_frame(uint64_t);
        extern uint64_t renderer_present_count(void);
        memscan_frame(renderer_present_count());
    }
    // (the Switch's display: 60 Hz; the game presents every second vsync - its present interval - or every one at 60
    // FPS. Above 60 the game steps its world by the time each frame took, so the frames are paced at that rate.)
    static uint64_t next;
    int fps = game_frame_rate();
    // The game's frame step as it stepped this frame (the frame-step object [main + 0x184a020] + 0x44, in vsyncs; 0
    // before it's made): its time, for the log's speed (below; the game's time per real time)
    float game_step = 0;
    uint64_t step_obj = *(volatile uint64_t *)(uintptr_t)(MAIN_BASE + 0x184a020);
    if (step_obj >= HEAP_BASE && step_obj < HEAP_BASE + HEAP_MAX)
        game_step = *(volatile float *)(uintptr_t)(step_obj + 0x44);
    static int log_steps = -1;  // (test) LARECOMP_LOG_STEPS=1: the game's frame steps (clock 0's, in vsyncs), how even
    if (log_steps < 0) log_steps = getenv("LARECOMP_LOG_STEPS") != NULL;
    if (log_steps) {
        uint64_t o = step_obj;
        if (o >= HEAP_BASE && o < HEAP_BASE + HEAP_MAX) {
            static uint32_t n, off25, off50;
            static double sum, game_sum;
            static uint64_t ns0;
            if (!n) ns0 = plat_now_ns();
            game_sum += game_step;
            static float lo = 1e9f, hi;
            float s = *(volatile float *)(uintptr_t)(o + 0x30), want = 60.0f / (fps > 60 ? fps : 60 / (interval > 0 ? interval : 1));
            n++, sum += s;
            if (s < lo) lo = s;
            if (s > hi) hi = s;
            if (s < want * 0.75f || s > want * 1.25f) off25++;
            if (s < want * 0.5f || s > want * 1.5f) off50++;
            if (n == 1200) {
                double secs = (plat_now_ns() - ns0) / 1e9;
                LOG("[steps] frame steps: %u, mean %.3f (want %.3f), %.3f to %.3f, %u off by over 25%%, %u by over "
                    "50%%; %.1f frames a second, the game's time %.2f vsyncs a second (59.94: keeping up)\n", n,
                    sum / n, (double)want, (double)lo, (double)hi, off25, off50, n / secs, game_sum / secs);
                n = off25 = off50 = 0, sum = game_sum = 0, lo = 1e9f, hi = 0;
            }
        }
    }
    int ff = g_game_turbo;  // (fast-forward: game_ff_frame - the game's own 30 FPS, two vsyncs a frame, speed times as often)
    uint64_t period = fps > 60 && !ff ? (uint64_t)(1e9 / fps) : (uint64_t)(1e9 * (interval > 0 ? interval : 1) / 60);
    if (ff) period = ff >= FF_UNPACED ? 0 : (uint64_t)(2e9 / 60) / (uint64_t)ff;
    uint64_t now = plat_now_ns();
    if (!next || now > next + 4 * period) next = now;
    else plat_sleep_until_ns(next);
    // (idle, not work: the frame pacing's busy time - runtime/nvn/vulkan/exec.c vk_pace_frame - leaves it out)
    extern __thread uint64_t g_blocked_ns;
    g_blocked_ns += plat_now_ns() - now;
    next += period;
    g_ticks_total++;
    // (the game's time: fast-forward's frames are two vsyncs each; at 30 and 60 FPS the step the game took - more than
    // a frame's when it ran late, rt_frame_vsyncs - before its step is made, a frame's)
    bool stepped = fps <= 60 && game_step > 0 && game_step < 100;
    g_sim_ns += ff ? (uint64_t)(2e9 / 60) : stepped ? (uint64_t)(game_step * 1e9 / 60) : period;
    static long slow_ms = -1;  // (test) LARECOMP_SLOW_FRAME_MS=<ms>: each frame that much longer (a slow PC)
    if (slow_ms < 0) slow_ms = getenv("LARECOMP_SLOW_FRAME_MS") ? atol(getenv("LARECOMP_SLOW_FRAME_MS")) : 0;
    if (slow_ms > 0) plat_sleep_until_ns(plat_now_ns() + (uint64_t)slow_ms * 1000000);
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
// (not in handheld mode: the UI widening's rules are the docked 1080p picture's)
bool widescreen_allowed(void) { return g_settings.aspect == ASPECT_UNLOCKED && !am_handheld(); }

// NVIDIA DLSS and AMD FSR 3 / 4 (exec.c tu_kind, the Video tab): not in this game yet. They take the scene's depth at
// the presented image's size, as Metroid Prime Remastered's (where they came from) draws its 3D; this game draws its
// 3D at 1600 x 900 and scales it into a 1920 x 1080 picture under its menus and text, and no depth of the picture's
// size is ever drawn - chosen, they never ran (issue #8: FSR 3 for three minutes; the same in a test, "no depth
// drawn into"). Not offered until they're made to work on the 3D before the game scales it.
bool game_temporal_upscalers(void) { return false; }

void game_hooks_init(void) {  // (each boot, after dispatch_init)
    picture_hook_init();
    extern void motion_hooks_init(void);  // runtime/hle/motion.c
    motion_hooks_init();
    script_step_hooks_init();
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
// match). 16:9 to within float rounding: a camera blended between two (going through a door, the camera easing to a
// new spot) can come out a step off it (1.7777779f, 3fe38e3a - seen leaving Overlook Tower) - taken for another shape,
// that frame was drawn at 16:9 stretched across the window, the picture jumping wider and back. Other shapes - cameras
// of the game's own for something else - stay as they are. A change of the widening is logged, and (test)
// LARECOMP_LOG_CAM=1 logs how many projections are worked out, every 300 frames, and shapes near 16:9 left as they are.
static double g_cam_k = 1.0;  // (the widening rt_cam_aspect last applied: rt_proj_out_entered)
static bool is_16_9(uint32_t bits) {
    float a;
    memcpy(&a, &bits, 4);
    return fabsf(a - 16.0f / 9.0f) < 1e-4f;
}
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
    if (!is_16_9(aspect)) {
        float af;
        memcpy(&af, &aspect, 4);
        static uint32_t told[16];  // (test) LARECOMP_LOG_CAM=1: shapes near 16:9 that aren't it, once each
        static int ntold;
        if (log_cam && fabsf(af - 16.0f / 9.0f) < 0.05f && ntold < 16) {
            bool was = false;
            for (int i = 0; i < ntold; i++) was |= told[i] == aspect;
            if (!was) {
                told[ntold++] = aspect;
                LOG("[camera] aspect %.7f (%08x) near 16:9, left as is (camera %#llx, frame %llu)\n", (double)af, aspect,
                    (unsigned long long)cam, (unsigned long long)renderer_present_count());
            }
        }
        return aspect;
    }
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
static struct { float x, y0, y1; bool field; } g_hud_put[16];  // (the last places HUD pieces were put out to, the
                                                                // heights their draws span - y0 NAN: any - and
                                                                // whether they're the field's alone)
static float g_hud_y0 = NAN, g_hud_y1 = NAN;  // (the heights the piece being placed spans)
static bool g_hud_field;  // (it's shown in the field alone: the button guide, the area's name - not over menus)
static bool same_f(float a, float b) { return a == b || (isnan(a) && isnan(b)); }
float rt_hud_x(float x) {
    double k = game_ui_widened();
    static int env = -2;  // (test) LARECOMP_HUD=edges|21:9|middle: instead of the setting
    if (env == -2) {
        const char *e = getenv("LARECOMP_HUD");
        env = !e ? -1 : !strcmp(e, "middle") ? HUD_MIDDLE : !strcmp(e, "21:9") ? HUD_21_9 : HUD_EDGES;
    }
    int place = env >= 0 ? env : g_settings.hud;
    if (place == HUD_MIDDLE || !(k > 1.0)) return x;
    if (place == HUD_21_9 && k > (21.0 / 9.0) / (16.0 / 9.0)) k = (21.0 / 9.0) / (16.0 / 9.0);
    float d = (float)(960.0 * (k - 1.0));
    float out = x < 0 ? x - d : x > 0 ? x + d : x;
    static _Atomic unsigned next;  // (where the pieces were put: game_hud_near)
    bool seen = false;
    for (int i = 0; i < 16; i++)
        seen |= fabsf(g_hud_put[i].x - out) < 1 && same_f(g_hud_put[i].y0, g_hud_y0) &&
                same_f(g_hud_put[i].y1, g_hud_y1) && g_hud_put[i].field == g_hud_field;
    if (!seen) {
        unsigned j = next++ % 16;
        g_hud_put[j].x = out, g_hud_put[j].y0 = g_hud_y0, g_hud_put[j].y1 = g_hud_y1, g_hud_put[j].field = g_hud_field;
        static int log_ui = -1;
        if (log_ui < 0) log_ui = getenv("LARECOMP_LOG_UI") != NULL;
        if (log_ui) LOG("[ui] HUD piece at x %.0f (was %.0f)\n", out, x);
    }
    return out;
}

static struct { uint64_t piece; float moved, x; char name[24]; unsigned rewrites; } g_side[32];  // (right-hand
                                                                       // pieces: ui_side_pieces_frame)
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
    {   // (test) LARECOMP_WATCH_PIECE=<model name>: who touches the first such piece's position
        const char *w = getenv("LARECOMP_WATCH_PIECE");
        extern uint64_t g_watch_lo, g_watch_hi;
        if (w && !strcmp(w, n) && !g_watch_lo && piece) {
            extern void watch_arm(void);
            g_watch_lo = piece + 0x30, g_watch_hi = piece + 0x3c;
            LOG("[ui] watching %s's position %llx\n", n, (unsigned long long)g_watch_lo);
            watch_arm();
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
        if (i < 32) {
            g_side[i].piece = piece, g_side[i].moved = 0, g_side[i].x = NAN, g_side[i].rewrites = 0;
            snprintf(g_side[i].name, sizeof g_side[i].name, "%s", n);
            const char *w = getenv("LARECOMP_WATCH_SIDE");  // (test) a side piece's name: who touches its position
            extern uint64_t g_watch_lo, g_watch_hi;
            if (w && !strcmp(w, n) && !g_watch_lo) {
                extern void watch_arm(void);
                g_watch_lo = piece + 0x30, g_watch_hi = piece + 0x3c;
                LOG("[ui] watching %s's position %llx\n", n, (unsigned long long)g_watch_lo);
                watch_arm();
            }
        }
    } else if (i < g_n_side) {
        g_side[i] = g_side[--g_n_side];  // (its pool slot is another piece now)
    }
}

// Side piece i as far right as the HUD's setting puts the HUD (rt_hud_x): from the game's own position, or again from
// it after the game set it anew (its position isn't where this left it)
static void side_piece_place(int i, const char *by) {
    volatile float *px = (volatile float *)(uintptr_t)(g_side[i].piece + 0x30);
    float now = *px;
    if (now != g_side[i].x) {
        g_side[i].moved = 0;  // (the game's own position: from it)
        static int log_ui = -1;  // (test) LARECOMP_LOG_UI=1: how often the game sets a side piece's position
        if (log_ui < 0) log_ui = getenv("LARECOMP_LOG_UI") != NULL;
        if (log_ui && (g_side[i].rewrites++ % 600) < 2)
            LOG("[ui] %s (%llx) set by the game: x %.1f (%u times; %s)\n", g_side[i].name,
                (unsigned long long)g_side[i].piece, (double)now, g_side[i].rewrites, by);
    }
    float base = now - g_side[i].moved;
    float want = rt_hud_x(base + 0.5f) - 0.5f - base;  // (0 as made: counted as the right side's)
    *px = base + want;
    g_side[i].moved = want, g_side[i].x = base + want;
}

// Each frame (game_pace_present): the side pieces, for the ones the game placed once (and then left)
static void ui_side_pieces_frame(void) {
    for (int i = 0; i < g_n_side; i++) side_piece_place(i, "seen at present");
}

// The field's button guide (Help / Menu / Ask Olivia), placed by the coin piece each frame (tools/patches.py: model the
// "Txt_KeyDisplay" model, its place at +0x3c0 just set to x 0; its rows drawn from x -1000): to the window's left side
// as the HUD's pieces (rt_hud_x), noted at its rows' height (y -217 .. -427) for exec.c
void rt_hud_guide_placed(uint64_t model) {
    volatile float *own = (volatile float *)(uintptr_t)(model + 0x3c0);
    g_hud_y0 = -430, g_hud_y1 = -210, g_hud_field = true;
    own[0] += rt_hud_x(-960) + 960;
    g_hud_y0 = g_hud_y1 = NAN, g_hud_field = false;
}

// The field HUD's models at the 16:9 screen's sides that no code of its own places each frame (rt_ui_bind_placed:
// by their model's name) go to the window's sides as the HUD's pieces do (rt_hud_x): the area's name ("Txt_Location",
// bottom right, laid out from x 0). y: about where its text is, so exec.c doesn't take it for 2D parked out of view.
static const struct { const char *name; float side, y0, y1; } g_side_binds[] = {
    {"Txt_Location", 1, -430, -350},  // (one line of text at y -360 .. -420)
};

// (a side model's own place, +0x3c0, that its matrix for drawing is made from - rt_ui_bind_placed's matrix isn't the
// one drawn: from the next frame on. The shift it was given is kept, so a place the game doesn't set again each frame
// isn't moved twice; one the game set anew is moved from there. y: where its text is, for exec.c.)
static void bind_side_place(const char *name, uint64_t model, float side, float y0, float y1) {
    static struct { uint64_t model; float moved, x; } placed[32];
    static int nplaced, reuse;
    int j = 0;
    while (j < nplaced && placed[j].model != model) j++;
    if (j == nplaced) {
        j = nplaced < 32 ? nplaced++ : reuse++ % 32;  // (models made anew after many: the oldest place)
        placed[j] = (typeof(placed[0])){model, 0, NAN};
    }
    volatile float *own = (volatile float *)(uintptr_t)(model + 0x3c0);
    float now = own[0];
    if (now != placed[j].x) placed[j].moved = 0;
    float base = now - placed[j].moved, anchor = base != 0 ? base : side * 960;
    g_hud_y0 = y0, g_hud_y1 = y1, g_hud_field = true;
    float shift = rt_hud_x(anchor) - anchor;
    g_hud_y0 = g_hud_y1 = NAN, g_hud_field = false;
    own[0] = base + shift;
    placed[j].moved = shift, placed[j].x = base + shift;
    static int log_ui = -1, n;
    if (log_ui < 0) log_ui = getenv("LARECOMP_LOG_UI") != NULL;
    if (log_ui && n++ % 300 < 4)
        LOG("[ui] bind %s placed: x %.1f -> %.1f (widened %.3f, frame %u, call %d)\n", name, (double)base,
            (double)own[0], game_ui_widened(), *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a000), n);
}

// A field HUD model's matrix has just been made by its binding (tools/patches.py: 0x700044b5b0, each frame; bind the
// binding - its model's name at +0x18 -, model the model, xf its transform: the matrix at +0x40, translation at
// +0x70, in UI units): the side models (g_side_binds) to the window's sides. (test) LARECOMP_LOG_BINDS=1 logs each
// binding: its class, model, where the model lands; LARECOMP_WATCH_BIND=name@x: who touches that model's place;
// LARECOMP_BIND_LEFT=a,b: more bindings' names, as left-hand models.
void rt_ui_bind_placed(uint64_t bind, uint64_t model, uint64_t xf) {
    static const char *w, *more;
    static int env = -1;
    if (env < 0) w = getenv("LARECOMP_WATCH_BIND"), more = getenv("LARECOMP_BIND_LEFT"), env = 1;
    uint64_t name = *(const volatile uint64_t *)(uintptr_t)(bind + 0x18);
    if (name >= MAIN_BASE && name < MAIN_BASE + 0x2000000) {
        const char *n = (const char *)(uintptr_t)name;
        bool done = false;
        for (unsigned i = 0; i < sizeof g_side_binds / sizeof g_side_binds[0] && !done; i++) {
            if (strcmp(n, g_side_binds[i].name)) continue;
            bind_side_place(n, model, g_side_binds[i].side, g_side_binds[i].y0, g_side_binds[i].y1);
            done = true;
        }
        extern uint64_t g_watch_lo;
        if (w && !g_watch_lo) {
            const char *at = strchr(w, '@');
            float wx = at ? strtof(at + 1, NULL) : 0, x = ((volatile float *)(uintptr_t)(model + 0x3c0))[0];
            if (at && (size_t)(at - w) == strlen(n) && !strncmp(w, n, (size_t)(at - w)) && fabsf(x - wx) < 1) {
                extern uint64_t g_watch_hi;
                extern void watch_arm(void);
                g_watch_lo = model + 0x3c0, g_watch_hi = model + 0x3d0;
                LOG("[ui] watching %s's place %llx\n", n, (unsigned long long)g_watch_lo);
                watch_arm();
            }
        }
        for (const char *p = more; p && *p && !done;) {
            size_t l = strcspn(p, ",");
            if (l == strlen(n) && !strncmp(p, n, l)) bind_side_place(n, model, -1, -430, -210), done = true;
            p += l + (p[l] == ',');
        }
    }
    static int log = -1;
    if (log < 0) log = getenv("LARECOMP_LOG_BINDS") != NULL;
    if (!log) return;
    static struct { uint64_t bind; float x, y; int n; } seen[512];
    static int nseen;
    const volatile float *t = (const volatile float *)(uintptr_t)(xf + 0x70);
    const volatile float *own = (const volatile float *)(uintptr_t)(model + 0x3c0);
    float x = t[0], y = t[1];
    int i = 0;
    while (i < nseen && seen[i].bind != bind) i++;
    if (i == nseen) {
        if (nseen == 512) return;
        seen[nseen++] = (typeof(seen[0])){bind, NAN, NAN, 0};
    }
    if (fabsf(x - seen[i].x) < 1 && fabsf(y - seen[i].y) < 1) return;
    seen[i].x = x, seen[i].y = y;
    if (seen[i].n++ < 4) {
        const volatile uint64_t *b = (const volatile uint64_t *)(uintptr_t)bind;
        LOG("[ui] bind %llx (vt %llx; %llx %llx %llx) model %llx (vt %llx) own (%.1f, %.1f) at (%.1f, %.1f), frame %u\n",
            (unsigned long long)bind, (unsigned long long)b[0], (unsigned long long)b[1], (unsigned long long)b[2],
            (unsigned long long)b[3], (unsigned long long)model,
            (unsigned long long)*(const volatile uint64_t *)(uintptr_t)model, (double)own[0], (double)own[1],
            (double)x, (double)y, *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a000));
    }
}

// A widget has just placed piece (tools/patches.py UI_PIECE_PLACE_STORES: each frame, the Ring Moves panel's): a side
// piece goes to the side before it's drawn
void rt_ui_piece_placed(uint64_t piece) {
    for (int i = 0; i < g_n_side; i++)
        if (g_side[i].piece == piece) side_piece_place(i, "placed by its widget");
}

// A 2D draw from x0 to x1 (UI units) is at a HUD piece rt_hud_pos put out past the 16:9 screen's side - exec.c leaves
// it, not 2D parked out of view: a left-hand piece's text and icons are from a little left of its place to 450 right
// of it, a right-hand piece's the other way round
// (and within 150 up or down of it, when its y is known)
// Or within reach of a point the UI was just placed over by projecting it (rt_proj_out_entered: a speech balloon over
// someone near the window's side, past the 16:9 screen's) - not in battles: the comments from the stands aren't drawn
// as the 2D exec.c asks about, and the points of theirs and of the battle's other balloons held the "Start Battle" tag,
// parked past the screen's left side, in the window (cut off by its edge). And only a draw that would be on a 16:9
// screen too, the point where the game puts it there (its x unscaled) and the draw as far from it: Mario at the top
// of Overlook Tower 4F's stairs, by the window's right side, held the battery gauge the game parks at x 1240 - 1400
// (480 right of the point over him, 270 past a 16:9 screen's side there) in a 21:9 window, cut off by its edge.
static struct { float x, y, k; uint64_t frame; uint32_t lr; } g_proj_put[16];  // (lr: who projected it)
static _Atomic unsigned g_proj_next;
bool game_hud_near(float x0, float x1, float y0, float y1) {
    extern uint64_t renderer_present_count(void);
    uint64_t now = renderer_present_count();
    static int log = -1;  // (test) LARECOMP_LOG_HUD_NEAR=1: what kept 2D past the side in view (the first 80; =right:
    static bool right;    // past the right side only)
    if (log < 0) log = getenv("LARECOMP_LOG_HUD_NEAR") ? 80 : 0, right = log && !strcmp(getenv("LARECOMP_LOG_HUD_NEAR"), "right");
    bool say = log > 0 && (!right || x0 > 0);
    bool battle = *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a0d8) & 0x40;  // (the pause flags)
    for (int i = 0; i < 16 && !battle; i++) {
        float px = g_proj_put[i].x, p16 = px / g_proj_put[i].k;  // (the point as the game puts it on a 16:9 screen)
        if (p16 + (x0 - px) >= 960 || p16 + (x1 - px) <= -960) continue;  // (off a 16:9 screen there too)
        if (g_proj_put[i].frame + 3 >= now && x1 >= px - 500 && x0 <= px + 500 &&
            y1 >= g_proj_put[i].y - 450 && y0 <= g_proj_put[i].y + 450) {
            if (say) log--, LOG("[ui] near: x %.0f .. %.0f, y %.0f .. %.0f by a projected point at %.0f, %.0f (by %x; frame %llu, now %llu)\n",
                                    x0, x1, y0, y1, g_proj_put[i].x, g_proj_put[i].y, g_proj_put[i].lr,
                                    (unsigned long long)g_proj_put[i].frame, (unsigned long long)now);
            return true;
        }
    }
    bool game_ui_menu(void);
    bool menu = game_ui_menu();
    for (int i = 0; i < 16; i++) {
        float p = g_hud_put[i].x, py0 = g_hud_put[i].y0, py1 = g_hud_put[i].y1;
        if (!isnan(py0) && (y1 < py0 || y0 > py1)) continue;
        if (menu && g_hud_put[i].field) continue;  // (the field's guide and area name: not over a menu)
        if ((p < 0 && x1 >= p - 100 && x0 <= p + 450) || (p > 0 && x0 <= p + 100 && x1 >= p - 450)) {
            if (say) log--, LOG("[ui] near: x %.0f .. %.0f, y %.0f .. %.0f by HUD put %d at x %.0f, y %.0f .. %.0f%s\n",
                                    x0, x1, y0, y1, i, p, py0, py1, g_hud_put[i].field ? " (field)" : "");
            return true;
        }
    }
    return false;
}

// The HUD pieces' rooms (HP, coins, the confetti bag, put out to the window's left side by rt_hud_pos: from 60 left of
// a piece's place to 400 right, its draws' heights) holding a 2D draw from x0 to x1, y0 to y1: their places, x and y
// (rt_hud_pos notes y0 230 under its place).
static int hud_rooms(float x0, float x1, float y0, float y1, float px[16], float py[16]) {
    int n = 0;
    for (int i = 0; i < 16; i++) {
        float p = g_hud_put[i].x, py0 = g_hud_put[i].y0, py1 = g_hud_put[i].y1;
        if (g_hud_put[i].field || isnan(py0) || y0 < py0 - 20 || y1 > py1 + 20) continue;
        if (p < 0 && x0 >= p - 60 && x1 <= p + 400) px[n] = p, py[n] = py0 + 230, n++;  // (the left side's alone: a
    }                                                                                // menu shows no timer)
    return n;
}

// Where the HUD pieces' parts are drawn from their piece's place (a part's matrix translation, tx / ty, less the
// place): noted in play (exec.c, each 2D draw in a HUD piece's room), then a menu's draw is the HUD's when it sits so.
// A part keeps its spot on its piece whatever layout the piece is put by (the field's, a menu's).
static struct { float dx, dy; } g_hud_parts[128];
static int g_n_hud_parts;
void game_hud_learn(float x0, float x1, float y0, float y1, float tx, float ty) {
    bool game_ui_menu(void);
    if (game_ui_menu()) return;
    float px[16], py[16];
    int n = hud_rooms(x0, x1, y0, y1, px, py);
    for (int r = 0; r < n; r++) {
        float dx = tx - px[r], dy = ty - py[r];
        bool seen = false;
        for (int j = 0; j < g_n_hud_parts && !seen; j++)
            seen = fabsf(g_hud_parts[j].dx - dx) < 1 && fabsf(g_hud_parts[j].dy - dy) < 1;
        if (seen || g_n_hud_parts == 128) continue;
        g_hud_parts[g_n_hud_parts].dx = dx, g_hud_parts[g_n_hud_parts].dy = dy, g_n_hud_parts++;
        static int log_ui = -1;
        if (log_ui < 0) log_ui = getenv("LARECOMP_LOG_UI") != NULL;
        if (log_ui) LOG("[ui] HUD part at %.1f, %.1f from its piece's place (%d known)\n", dx, dy, g_n_hud_parts);
    }
}

// A menu's 2D draw from x0 to x1, y0 to y1, at tx / ty, is a HUD piece's part (HP, coins, the confetti bag: exec.c
// draws it where the HUD was put out, past the 16:9 middle the menu keeps to): in its room and where a part of it sits
// (game_hud_learn) - not merely in the room: the menu's neighboring pages, a screen's width (1920) to each side, lie
// over the HUD's places (at 21:9 the map page's column of percentages over the confetti bag).
bool game_hud_holds(float x0, float x1, float y0, float y1, float tx, float ty) {
    static int log = -1;  // (test) LARECOMP_LOG_HOLDS=1: the places noted, with the first draws asked about
    if (log < 0) log = getenv("LARECOMP_LOG_HOLDS") ? 200 : 0;
    if (log > 0) {
        log--;
        LOG("[ui] holds? x %.1f .. %.1f, y %.1f .. %.1f\n", x0, x1, y0, y1);
        if (log % 50 == 0)
            for (int i = 0; i < 16; i++)
                LOG("[ui]   put %d: x %.1f, y %.1f .. %.1f%s\n", i, g_hud_put[i].x, g_hud_put[i].y0, g_hud_put[i].y1,
                    g_hud_put[i].field ? " (field)" : "");
    }
    float px[16], py[16];
    int n = hud_rooms(x0, x1, y0, y1, px, py);
    for (int r = 0; r < n; r++)
        for (int j = 0; j < g_n_hud_parts; j++)
            if (fabsf(g_hud_parts[j].dx - (tx - px[r])) < 1.5f && fabsf(g_hud_parts[j].dy - (ty - py[r])) < 1.5f)
                return true;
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
    g_hud_y0 = p[1] - 230, g_hud_y1 = p[1] + 100;  // (its draws around its place: the bag 156 under it to 71 over)
    p[0] = rt_hud_x(p[0]);
    g_hud_y0 = g_hud_y1 = NAN;
}

// Which sides 2D past the 16:9 screen's sides is out of view at, as the game means it (exec.c; 1 left, 2 right): both in
// the field; in battles the left only - its right-hand pieces are moved out there (ui_side_pieces_frame), its left
// side holds just the HUD's (HP, coins: noted where they're put, game_hud_near) and pieces the game parks there (the
// action list's spare rows, past -1100); none in menus (exec.c keeps them to the 16:9 middle, but for the HUD's).
int game_ui_hide_parked(void) {
    uint32_t bits = *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a0d8);
    return bits & 8 ? 0 : bits & 0x40 ? 1 : 3;
}

// A menu is up (the pause menu: the game's pause flags, [main + 0x184a0d8], have bit 3 - 0x9 with the menu, 0x5 in
// talks and events, 0x41 in battles, 0 in play): exec.c keeps its 2D to the 16:9 middle, but for its bands and
// checkered backdrop (repeated to the sides) and its L / R buttons (out to the window's sides); the HUD stays at the
// window's sides, where it is in play.
bool game_ui_menu(void) { return (*(volatile uint32_t *)(uintptr_t)(MAIN_BASE + 0x184a0d8) & 8) != 0; }

// How far rt_hud_x moves a right-hand piece out (UI units; a left-hand one as far the other way): exec.c moves the
// menus' pieces at the 16:9 screen's sides (the pause menu's L / R buttons) as far.
float game_hud_shift(void) {
    double k = game_ui_widened();
    int place = g_settings.hud;
    const char *e = getenv("LARECOMP_HUD");  // (test, as rt_hud_x)
    if (e) place = !strcmp(e, "middle") ? HUD_MIDDLE : !strcmp(e, "21:9") ? HUD_21_9 : HUD_EDGES;
    if (place == HUD_MIDDLE || !(k > 1.0)) return 0;
    if (place == HUD_21_9 && k > (21.0 / 9.0) / (16.0 / 9.0)) k = (21.0 / 9.0) / (16.0 / 9.0);
    return (float)(960.0 * (k - 1.0));
}

// The widening the game's UI was last drawn with (1: none, or not yet)
double game_ui_widened(void) {
    uint32_t kb = g_ui_k_bits;
    float k;
    memcpy(&k, &kb, 4);
    return kb && k > 1.0f ? k : 1.0;
}

// The game's world-to-screen projection, as it stores its result (tools/patches.py; the point's x and y on the
// screen, -1..1, through the camera's view and projection): for the UI that places things over characters, x is
// widened as the camera's projection was (rt_cam_aspect). The UI places them at x times 960, the 16:9 screen's half
// width - in the UI drawn wide (rt_ortho_x: the window's half width is 960 times the widening) that pulled a balloon over
// someone out to the side in toward the middle by the widening (1.33 at 21:9, 2 at 32:9), and a battle comment laid
// along the stands (two points) came out steeper than they are; with this it's over them. Only the callers below
// (return addresses, less 0x7000000000; sorted; found with LARECOMP_LOG_PROJ and private/tools/owner.py): the field's
// speech balloons (ui::hud::Balloon's update, 0x700043ee40) and the battle's comments from the stands
// (wld::btl::ui::Message, 0x70006cbba0: a point and the direction it's laid along). The game's others keep the wider
// picture's values: game logic (what is on screen, the camera), sound panning (snd::ProxySnd), the fades' circle (drawn
// through their own 16:9 camera, stretched across the window: its -1..1 is the window's), and those not seen to place
// anything yet - message windows (msg::Message, 0x2b34c4: their tail stayed put either way), bells (ui::hud::Bell,
// 0x941e18). (test) LARECOMP_LOG_PROJ=1 logs each caller the first times it projects (with
// the frame), LARECOMP_PROJ_UI=<hex,hex,...> takes those return addresses instead of the list.
static const uint32_t proj_ui_callers[] = {0x43eedc, 0x6cce84, 0x6cd5e0};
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
    if (!params || !is_16_9(*(uint32_t *)(uintptr_t)(params + 0x20))) return;  // (not a widened camera)
    out[0] = (float)(out[0] * k);
    extern uint64_t renderer_present_count(void);  // (where: game_hud_near)
    unsigned j = g_proj_next++ % 16;
    g_proj_put[j].x = out[0] * 960, g_proj_put[j].y = out[1] * 540, g_proj_put[j].k = (float)k, g_proj_put[j].lr = lr;
    g_proj_put[j].frame = renderer_present_count();
}

// Reboot: the UI cameras are made again
RT_ON_RESET(ui_cameras_reset) {
    g_n_ui_projections = 0;
    g_making_ui_camera = 0;
    g_ui_k_bits = 0;
    g_n_side = 0;
}
