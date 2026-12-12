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

# The game's 2D projections (0x7000266240: an orthographic camera's matrix from its bounds - left at +8, right at +0xc,
# bottom +0x10, top +0x14 of the projection's parameters, x0): the UI's ("camera2d", "btlCamera2d": -960..960 by
# -540..540, the 1920x1080 screen) and the fades' ("fade_camera") go through runtime/hle/game.c rt_ortho_x - as wide
# as the window when it's wider than 16:9 (Video tab "Aspect ratio": Unlocked), so the 2D is drawn in the window's
# shape, not stretched, and not boxed into its 16:9 middle (exec.c ui_boxed). Each load of left or right: the first
# two with their base register's write-back (`ldr s0, [x20, #8]!`, `ldr s1, [x21, #0xc]!`), then the reloads after
# 0x7000266750 (`ldr s0, [x20]` / `ldr s1, [x21]`, and `ldr s2, [x20]` / `ldr s3, [x21]` for the planes at its end).
# Each entry: (float register, base register, write-back, offset of the bound from the parameters).
ORTHO_X_LOADS = {
    0x7000266274: (0, 20, 8, 8),
    0x700026627c: (1, 21, 0xc, 0xc),
    0x7000266310: (0, 20, 0, 8),
    0x7000266314: (1, 21, 0, 0xc),
    0x7000266400: (2, 20, 0, 8),
    0x7000266404: (3, 21, 0, 0xc),
}


def _ortho_x(gen, a):
    s, b, wb, off = ORTHO_X_LOADS[a]
    # (the instruction must be the one described: `ldr sS, [xB, #wb]!` or `ldr sS, [xB]`)
    want = (0xbc400c00 | (wb & 0x1ff) << 12 | b << 5 | s) if wb else (0xbd400000 | b << 5 | s)
    assert gen.word(a) == want, f'{a:#x}: not ldr s{s}, [x{b}{", #%#x]!" % wb if wb else "]"}'
    base = f'c->x[{b}]' if wb else f'(c->x[{b}] - {off:#x}ull)'
    return (f'{{ extern uint32_t rt_ortho_x(uint64_t, uint32_t); uint64_t p = {base}; '
            + (f'c->x[{b}] += {wb:#x}ull; ' if wb else '')
            + f'c->v[{s}] = rt_ortho_x(p, LD32(p + {off:#x}ull)); }}')


for _a in ORTHO_X_LOADS:
    PATCHES[_a] = _ortho_x

# Which 2D projections are the UI's: the camera being made (0x70002702b0: x2 its settings, a name first) is noted as
# it starts (`mov x20, x2`) and forgotten once its setup (0x7000269e40, which makes its projection) has run (`add
# x22, x19, #0x230`); rt_ortho_x widens the projections made meanwhile for "camera2d" / "btlCamera2d" - and later
# ones of the same projection. Not "fade_camera": the fades and the battle's paper-folding transition (pieces of a
# picture of the screen as it was) are drawn through it, and stretched across the window they match what was there.
def _own(gen, a):  # (the instruction's own code, as gen.py would emit it)
    li = gen.lift(a)
    return _emit_asm_batch([li.asm]) if li.kind == 'asm' else li.code


PATCHES[0x70002702cc] = lambda gen, a: ('{ extern void rt_camera_making(uint64_t); rt_camera_making(c->x[2]); } '
                                        + _own(gen, a))
PATCHES[0x70002702dc] = lambda gen, a: '{ extern void rt_camera_making(uint64_t); rt_camera_making(0); } ' + _own(gen, a)

# The field HUD's pieces to the window's sides (Video tab "HUD": at the edges / 21:9 / in the middle): each update the
# HUD (its object x19, 0x7000445000) puts its HP, coins, confetti bag and timer (pieces at x19+0x48 / +0x50 / +0x68 /
# +0x70) where its layout's bones are (Hud_Layout.bfres Lct_HP / Lct_Coin / Lct_Kamipera / Lct_Timer, two layouts:
# x19+0x128.. and +0x148..) - `str qN, [x8, #0x30]`, the piece's position, from the bone's at +0xd0. After each, the
# position (x, y) goes through runtime/hle/game.c rt_hud_pos: x out toward the side it's on by what the UI was
# widened.
HUD_POS_STORES = (0x700044505c, 0x7000445078, 0x7000445094, 0x70004450b0,
                  0x700044515c, 0x700044517c, 0x700044519c, 0x70004451bc)


def _hud_pos(gen, a):
    w = gen.word(a)
    assert (w & 0xFFFFFFE0) == 0x3D800000 | 3 << 10 | 8 << 5, f'{a:#x}: not str q, [x8, #0x30]'
    return (_own(gen, a) + ' { extern void rt_hud_pos(uint64_t); rt_hud_pos(c->x[8] + 0x30); }')


for _a in HUD_POS_STORES:
    PATCHES[_a] = _hud_pos

# Each 2D piece the game makes (0x700046c6d0: the piece x20, from its pool, its model loaded by 0x7000472a10 from the
# name in x22), once its model is in (`mov x8, x20` after that call): runtime/hle/game.c rt_ui_piece_made, which moves
# the battle's right-hand pieces to the window's side as the HUD's are (rt_hud_x).
PATCHES[0x700046c820] = lambda gen, a: ('{ extern void rt_ui_piece_made(uint64_t, uint64_t); '
                                        'rt_ui_piece_made(c->x[20], c->x[22]); } ' + _own(gen, a))

# Widgets that place their pieces every frame (0x70009504d0, the battle's "RingInfo" - the Ring Moves panel - among
# them: its position at +0x30 written from the widget's own, x 960 for that panel, the 16:9 screen's right edge): after
# each `str q1, [x12, #0x30]`, runtime/hle/game.c rt_ui_piece_placed moves the piece x12 to the window's side if it's
# one of the side pieces (rt_ui_piece_made) - drawn there that frame, not put back before it's drawn.
UI_PIECE_PLACE_STORES = (0x7000950580, 0x7000950598)


def _ui_piece_placed(gen, a):
    assert gen.word(a) == 0x3d800d81, f'{a:#x}: not str q1, [x12, #0x30]'
    return _own(gen, a) + ' { extern void rt_ui_piece_placed(uint64_t); rt_ui_piece_placed(c->x[12]); }'


for _a in UI_PIECE_PLACE_STORES:
    PATCHES[_a] = _ui_piece_placed

# The field HUD's models placed by their bindings (0x700044b5b0, x19 the binding: its parent's matrix at +0x90..
# times the model's own placement, x9 the model, written to x10 = [model + 0x170] at +0x40..+0x7f, the translation at
# +0x70 by `stp q6, q0, [x10, #0x60]`): runtime/hle/game.c rt_ui_bind_placed after it moves the ones at the 16:9
# screen's sides (by their model's name, at the binding's +0x18: the area's name) to the window's sides.
def _ui_bind_placed(gen, a):
    assert gen.word(a) == 0xad030146, f'{a:#x}: not stp q6, q0, [x10, #0x60]'
    return (_own(gen, a) + ' { extern void rt_ui_bind_placed(uint64_t, uint64_t, uint64_t); '
            'rt_ui_bind_placed(c->x[19], c->x[9], c->x[10]); }')


PATCHES[0x700044b8a4] = _ui_bind_placed


# The field's button guide (Help / Menu / Ask Olivia: the "Txt_KeyDisplay" model, which the coin piece's update,
# 0x7000440070, places each frame - `str q1, [x8, #0x3c0]`, x 0 and its y, its rows laid out from the 16:9 screen's
# left edge): runtime/hle/game.c rt_hud_guide_placed after it moves it to the window's left side as the HUD's pieces.
def _hud_guide_placed(gen, a):
    assert gen.word(a) == 0x3d80f101, f'{a:#x}: not str q1, [x8, #0x3c0]'
    return _own(gen, a) + ' { extern void rt_hud_guide_placed(uint64_t); rt_hud_guide_placed(c->x[8]); }'


PATCHES[0x70004402b4] = _hud_guide_placed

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


# The battle ring's moves (wld::btl::mr::MagicRing, its +0x1c; +0x20 the most it holds, +0x18 the turn's): a move
# taken in wld::btl::seq::PuzzleMoveRing's update (0x7000722640) - `ldp w8, w9, [x22, #0x1c]`, one less (at most the
# +0x20), `str w8, [x22, #0x1c]`; its other stores there give one back (a move undone) or set the turn's. Found
# 2026-12-03 by the count on screen (2, 1, 0) and the code touching it. The store goes through runtime/hle/game.c
# rt_ring_move_taken, which keeps the count while the Cheats tab's Infinite ring moves is on.
RING_MOVE_TAKEN = 0x7000727f84


def _ring_move_taken(gen, a):
    assert gen.word(a) == 0xb9001ec8, f'{a:#x}: not str w8, [x22, #0x1c]'
    assert gen.word(a - 0x10) == 0x2943a6c8, f'{a - 0x10:#x}: not ldp w8, w9, [x22, #0x1c]'
    return ('{ extern uint32_t rt_ring_move_taken(uint32_t, uint32_t); '
            'c->x[8] = rt_ring_move_taken((uint32_t)c->x[8], (uint32_t)LD32(c->x[22] + 0x1cull)); } ' + _own(gen, a))


PATCHES[RING_MOVE_TAKEN] = _ring_move_taken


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

# The same for a frame step handed to an animation as its argument and counted in whole frames (`fcvtzu wD, s0` as it
# starts, the animation x0): 0x7000492bd0 steps the battle's action list sliding in (its rows: an elapsed count at
# +0xa8 of a length at +0xa4) - at 120 FPS it moved only on frames that hitched, the list crawling in from off the
# screen's left for seconds. Through runtime/hle/game.c rt_whole_steps_of, the steps added up for that animation.
# Each entry: the destination w.
WHOLE_STEP_ARGS = {0x7000492be4: 9}


def _whole_step_arg(gen, a):
    d = WHOLE_STEP_ARGS[a]
    assert gen.word(a) == 0x1e390000 | d, f'{a:#x}: not fcvtzu w{d}, s0'
    return (f'{{ extern uint32_t rt_whole_steps_of(uint64_t, float); '
            f'c->x[{d}] = rt_whole_steps_of(c->x[0], VSF32(0)); }}')


for _a in WHOLE_STEP_ARGS:
    PATCHES[_a] = _whole_step_arg

# Mario's jump (0x7000581060, x0 his controller, x8 = [x0 + 0x40] its record, y at +0x34): a loop runs once per vsync
# of the frame step - `s2 = step; do { tick; displacement += the filter's output; s2 -= 1 } while (s2 > 0)` - then keeps
# the frame's displacement within half the step times a top speed. A step of 1.02 ran it twice and the cap (0.51 x top
# speed) cut that frame's two ticks to one, and a step of 0.5 (120 FPS) ran it once with half the cap: jumps 2.28 high at
# 120 and 1.98 at 144, against 3.75 at 30 and 60. Both reads of the step (`ldr s2, [x10, #0x10]` before the loop, `ldr
# s2, [x9, #0x10]` for the cap) go through runtime/hle/game.c rt_loop_steps: above 60 FPS as many ticks as vsyncs have
# passed, the cap their count.
JUMP_STEP_READS = {0x700058107c: (0xbd401142, 10), 0x70005810f8: (0xbd401122, 9)}


def _jump_step(gen, a):
    word, base = JUMP_STEP_READS[a]
    assert gen.word(a) == word, f'{a:#x}: not ldr s2, [x{base}, #0x10]'
    return (_own(gen, a) + f' {{ extern float rt_loop_steps(uint64_t, float); '
            f'FP_SETS(2, rt_loop_steps(c->x[{base}] + 0x10ull, VSF32(2))); }}')


for _a in JUMP_STEP_READS:
    PATCHES[_a] = _jump_step

# Scripts' frames above 30 FPS (runtime/hle/game.c rt_script_next_frame): the AngelScript natives as the game
# registers them (main's tables of declaration + function: e.g. "void next_frame()" at 0x7000afd897 for 0x70005c5db0).
# next_frame() (0x70005c5db0) takes its script thread's clock's step - `ldr s8, [x8]`, the thread in x22 - and goes on
# next frame if it's more than 0, or is asked again next frame (`mov w1, #2` / `mov w1, wzr` to the context's +0x1b8):
# the step goes through rt_script_next_frame, which gives 0 until one 30 FPS frame's time has passed for scripts that
# count frames.
SCRIPT_NEXT_FRAME = 0x70005c5e5c


def _script_next_frame(gen, a):
    assert gen.word(a) == 0xbd400108, f'{a:#x}: not ldr s8, [x8]'
    return ('{ extern uint32_t rt_script_next_frame(uint64_t, uint32_t); '
            'c->v[8] = rt_script_next_frame(c->x[22], LD32(c->x[8])); }')


PATCHES[SCRIPT_NEXT_FRAME] = _script_next_frame

# The scripts' pad natives (IsTrigA..., IsRepeat..., IsRelease... - two sets, 0x70003a4ec0..0x70003a93e0 and
# 0x70007b6ed0..0x70007bd3d0): each loads the pad ([main + 0x184a010]) and one byte or word of its repeat / trigger /
# release words (+0xc / +0x10 / +0x14, or +0x32c / +0x330 / +0x334) - `adrp x8, ...; ldr x8, [x8, #0x10]; ldr(b) w8,
# [x8, #off]`, the script thread in x20 (`ldr x20, [x19, #0x220]` on the way). That load goes through rt_script_pad.
# (Not IsTrigParty, 0x70007beb90: it doesn't look up its script thread.)
SCRIPT_PAD_RANGES = ((0x70003a4ec0, 0x70003a93e0), (0x70007b6ed0, 0x70007bd3d0))
SCRIPT_PAD_LOADS = {}


def _script_pad(gen, a):
    off, size = SCRIPT_PAD_LOADS[a]
    return ('{ extern uint32_t rt_script_pad(uint64_t, uint64_t, int, uint32_t); '
            f'uint64_t ea = c->x[8] + {off:#x}ull; '
            f'c->x[8] = rt_script_pad(c->x[20], ea, {size}, {"LD32(ea)" if size == 4 else "LD8(ea)"}); }}')


# The scripts' frame-time natives (get_base_frame_count 0x70005c69a0 .. get_msec_count, up to 0x70005c75c0): each
# finds its script thread's clock (`ldr x8, [xN, #0x9b0]`, the thread in xN), which goes on as it is and tells
# rt_script_time_read that thread read the frame's time.
SCRIPT_TIME_RANGE = (0x70005c69a0, 0x70005c75c0)
SCRIPT_TIME_READS = {}


def _script_time_read(gen, a):
    n = SCRIPT_TIME_READS[a]
    return _own(gen, a) + f' {{ extern void rt_script_time_read(uint64_t); rt_script_time_read(c->x[{n}]); }}'


def setup(gen):
    """Called by gen.py with each module before it's lifted: finds the scripts' pad loads (by their three
    instructions) and clock loads (by their one) in main's code and adds their patches."""
    if not (gen.in_text(SCRIPT_TIME_RANGE[0]) and gen.in_text(SCRIPT_PAD_RANGES[-1][1] - 4)):
        return  # (not main)
    for lo, hi in SCRIPT_PAD_RANGES:
        for a in range(lo + 8, hi, 4):
            w, w1, w2 = gen.word(a), gen.word(a - 4), gen.word(a - 8)
            if (w2 & 0x9f00001f) != 0x90000008 or w1 != 0xf9400908:  # adrp x8 / ldr x8, [x8, #0x10]
                continue
            if (w & 0xffc003ff) == 0xb9400108:  # ldr w8, [x8, #off]
                off, size = (w >> 10 & 0xfff) * 4, 4
            elif (w & 0xffc003ff) == 0x39400108:  # ldrb w8, [x8, #off]
                off, size = w >> 10 & 0xfff, 1
            else:
                continue
            if 0xc <= off and off + size <= 0x18 or 0x32c <= off and off + size <= 0x338:
                assert any(gen.word(b) == 0xf9411274 for b in range(a - 0xd0, a, 4)), f'{a:#x}: no thread in x20'
                SCRIPT_PAD_LOADS[a] = (off, size)
                PATCHES[a] = _script_pad
    for a in range(SCRIPT_TIME_RANGE[0], SCRIPT_TIME_RANGE[1], 4):
        w = gen.word(a)
        if (w & 0xfffffc1f) == 0xf9400000 | (0x9b0 // 8) << 10 | 8:  # ldr x8, [xN, #0x9b0]
            SCRIPT_TIME_READS[a] = w >> 5 & 31
            PATCHES[a] = _script_time_read
    # (all of them: 3 x 20 pad natives of the first set and 3 x 27 of the second, one load each; the time natives find
    # their clocks in 14 places)
    assert len(SCRIPT_PAD_LOADS) == 141 and len(SCRIPT_TIME_READS) == 14, (len(SCRIPT_PAD_LOADS), len(SCRIPT_TIME_READS))

# ------------------------------------------------------------ functions built without the optimizer's IR passes
# Game functions whose chunk the setup (runtime/gamebuild.c) and the Makefile compile with `-Xclang
# -disable-llvm-passes` (still -O1's code generation): LLVM's loop passes spend minutes on them. gen.py gives each a
# file of its own, marked on its first line (LIGHT_MARK), so nothing else loses its optimizations.
# Each took minutes in a full build where every other chunk took seconds (the whole rest of the game code: about 2
# min) - with the Makefile's clang -O1 on Windows, and about twice as long with the setup's zig cc on Linux:
#   0x7000546560  7750 lines  ~8 min (Linux ~17): 60% LoopLoadElimination, 18% LICM, the rest loop clean-up
#                             (-ftime-report); 7 s (Linux 10 s) this way
#   0x7000460870  8094 lines  ~5 min
#   0x700027f120  8854 lines  ~4.5 min (Linux 10+)
#   0x70061d46f0  7710 lines  ~3.5 min (sdk)
# All rarely run (LARECOMP_FNPROF, 2026-12-05): in 20 s of play on Overlook Tower 4F 14, 0, 66 and 0 of 172 million
# function entries; in 23 s of a battle 0, 0, 6 and 0 of 198 million.
LIGHT_BUILD = {0x7000546560, 0x7000460870, 0x700027f120, 0x70061d46f0}
LIGHT_MARK = '// gamebuild: light (tools/patches.py LIGHT_BUILD)\n'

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
