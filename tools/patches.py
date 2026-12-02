"""Hand-written replacements for single guest instructions, keyed by guest address (gen.py applies them while lifting).

Paper Mario: The Origami King v1.0.1 (main at 0x7000000000, build id E74395F066FD8CCB).

Each entry maps an address to a function (gen, address) -> C statement that runs in place of that instruction. Any
change here changes GAMELIB_ID (Makefile): every player's game code is rebuilt after updating.
"""

PATCHES = {}

# The game's allocator (nninitStartup -> 0x70005c05a8: nn::mem::StandardAllocator::Initialize(nullptr, size, false),
# on the SDK's virtual address memory) reserves 62 GB of address space (`mov x2, #0xf80000000`) in the alias region
# (64 GB on a 39-bit console) and backs pages as it uses them; the SDK asserts when that much isn't there.
# runtime/hle/game.c rt_vamm_reserve gives it 4 GB: more than the console's memory, and small enough for the
# renderer's window onto the game's memory pools. (As TTYD's, whose nninitStartup is the same.)
PATCHES[0x70005c0584] = lambda gen, a: '{ extern uint64_t rt_vamm_reserve(uint64_t); c->x[2] = rt_vamm_reserve(0xf80000000ull); }'

# The 3D camera's projection (0x7000266430, called from 16 places; the same function as TTYD's 0x700023c304): its
# aspect ratio, read from the camera's parameters at +0x20 (`ldr s1, [x19, #0x20]`; 16:9 wherever a camera is set up,
# e.g. 0x70005a20ec: near 1, far 1000, field of view 45 at +0x18) goes through runtime/hle/game.c rt_cam_aspect -
# wider in an ultrawide window.
PATCHES[0x70002665b8] = lambda gen, a: ('{ uint64_t ea = c->x[19] + 0x20ull; extern uint32_t rt_cam_aspect(uint64_t, uint32_t); '
                                        'c->v[1] = rt_cam_aspect(c->x[19], LD32(ea)); }')

# The game's world-to-screen projection (0x700026a320: a camera in x0, a point in v0, the point on the screen into x1;
# a leaf, x30 its caller's return address throughout; 196 callers): its camera kept as it starts (`mov s16, v0.s[1]`)
# and its result, as it's stored (`str q4, [x1]`, its one exit that stores), through runtime/hle/game.c
# rt_proj_out_entered - in the middle 16:9's terms for the UI that places things over characters when the camera is
# widened (the UI is boxed into the middle 16:9, exec.c ui_boxed). As TTYD's 0x70002403bc.
from lifter import emit_asm_batch as _emit_asm_batch
PATCHES[0x700026a320] = lambda gen, a: ('{ extern void rt_proj_enter(uint64_t); rt_proj_enter(c->x[0]); } '
                                        + (_emit_asm_batch([gen.lift(a).asm]) if gen.lift(a).kind == 'asm' else gen.lift(a).code))
PATCHES[0x700026a44c] = lambda gen, a: (gen.lift(a).code + ' { extern void rt_proj_out_entered(uint64_t, uint64_t); '
                                        'rt_proj_out_entered(c->x[30], c->x[1]); }')
# Its twin (0x700026a460, 5 callers; the same code but for the order of the camera's rows): the same, its store at
# 0x700026a58c.
PATCHES[0x700026a460] = PATCHES[0x700026a320]
PATCHES[0x700026a58c] = PATCHES[0x700026a44c]

# Whole frame steps above 60 FPS: countdowns that take their clock's frame step (a float, in 60 Hz vsyncs: 2 at 30
# FPS) as a whole number - `ldr sN, [xB, #off]` from the frame-step object ([main + 0x184a020]; +0x68 the step of its
# clock at +0x58, +0xa0 of the one at +0x90) and `fcvtzs wD, sN` right after - get it from runtime/hle/game.c
# rt_whole_steps, which adds a fractional step up from frame to frame (the step's address names the clock). The
# battle's ring timer (0x70008da720 counting up, 0x70008da79c down: the timer object's +0x220), the HUD's countdowns
# (0x70008d5660 / 0x70008d70f0: +0xb1c; 0x7000444e88: +0x198, from 120; 0x7000444f80: +0x194, from 180) and two
# counters (0x7000340844, 0x700056c4d8). Each entry: (destination w, float s, base x, offset).
WHOLE_STEP_SITES = {
    0x7000340844: (8, 0, 8, 0x68),
    0x7000444e88: (13, 0, 13, 0x68),
    0x7000444f80: (9, 0, 9, 0x68),
    0x700056c4d8: (8, 0, 8, 0xa0),
    0x70008d5660: (9, 0, 9, 0x68),
    0x70008d70f0: (9, 0, 9, 0x68),
    0x70008da720: (8, 2, 8, 0x68),
    0x70008da79c: (8, 2, 8, 0x68),
}


# The ring timer counting down goes through rt_ring_countdown instead: the same, but none while the Cheats tab's
# Infinite ring time is on (the timer stands still).
RING_COUNTDOWN = 0x70008da79c


def _whole_step(gen, a):
    d, s, b, off = WHOLE_STEP_SITES[a]
    # (the instructions must be the ones described: `fcvtzs wD, sS` here, `ldr sS, [xB, #off]` before it)
    assert gen.word(a) == 0x1e380000 | s << 5 | d, f'{a:#x}: not fcvtzs w{d}, s{s}'
    assert gen.word(a - 4) == 0xbd400000 | (off // 4) << 10 | b << 5 | s, f'{a - 4:#x}: not ldr s{s}, [x{b}, #{off:#x}]'
    fn = 'rt_ring_countdown' if a == RING_COUNTDOWN else 'rt_whole_steps'
    return (f'{{ extern int32_t {fn}(uint64_t, float); '
            f'c->x[{d}] = (uint32_t){fn}(c->x[{b}] + {off:#x}ull, VSF32({s})); }}')


for _a in WHOLE_STEP_SITES:
    PATCHES[_a] = _whole_step

# ------------------------------------------------------------ built-in mods (the Video and Gameplay tabs)
# A built-in mod is a switch: each entry is the instruction a mod puts at that address, and the game runs it while the
# mod's setting is on (runtime/hle/game.c rt_mod), its own instruction otherwise - no rebuild to turn one on or off.
# gen.py emits `if (rt_mod(<id>)) { <the mod's instruction> } else { <the game's> }` (VARIANTS: address ->
# (id, instruction word)). The ids are runtime/hle/game.c's MOD_*.
MOD_FPS60, MOD_FPS_FREE = 1, 2
VARIANTS = {
    # 60 FPS (Video tab "Frame rate"): the game presents every vsync instead of every second - its present function
    # (0x70001babb0, called each frame with the interval its renderer set at startup, 2) takes 1 (`mov w21, w2` ->
    # `mov w21, #1`) - and its frame step, the 60 Hz vsyncs since the last frame (ticks / 16683.35 us + 0.1, truncated),
    # isn't held to at least 2 any more (`csel w8, w8, w9, gt` -> `csel w8, w8, w8, gt`): 1 a frame at 60. The same two
    # changes as TTYD's 60 FPS mod in its engine's same code.
    0x70001babdc: (MOD_FPS60, 0x52800035),
    0x700043eadc: (MOD_FPS60, 0x1a88c108),
    # 90, 120, 144 FPS: the frame step as measured - the vsyncs since the last frame as a fraction (0.5 at 120), not
    # rounded to whole ones (`fadd s0, s0, s1`, its +0.1, and `scvtf s0, w8`, back from the truncated count: nop). The
    # step is a float to the game ([x19 + 0x44]); the checks after it (more than its limit at [x19 + 0x100]: that
    # limit; past it by 10: 2) stay.
    0x700043eac4: (MOD_FPS_FREE, 0xd503201f),
    0x700043eae0: (MOD_FPS_FREE, 0xd503201f),
}
