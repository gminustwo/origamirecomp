"""Hand-written replacements for single guest instructions, keyed by guest address (gen.py applies them while lifting).

Paper Mario: The Thousand-Year Door v1.0.1 (main at 0x7000000000, build id 0EFFE4AF1DEC3A79).

Each entry maps an address to a function (gen, address) -> C statement that runs in place of that instruction. Any
change here changes GAMELIB_ID (Makefile): every player's game code is rebuilt after updating.
"""

PATCHES = {}

# The game's allocator (nninitStartup -> 0x70003136b8: nn::mem::StandardAllocator::Initialize(nullptr, size), on the
# SDK's virtual address memory) reserves 62 GB of address space (`mov x2, #0xf80000000`) in the alias region (64 GB on
# a 39-bit console) and backs pages as it uses them. runtime/hle/game.c rt_vamm_reserve gives it 4 GB: more than the
# console's memory, and small enough for the renderer's window onto the game's memory pools.
PATCHES[0x70003136e8] = lambda gen, a: '{ extern uint64_t rt_vamm_reserve(uint64_t); c->x[2] = rt_vamm_reserve(0xf80000000ull); }'

# The game's allocator (0x7000313828), its block from nn::mem::StandardAllocator::Allocate in x0: `mov x20, x0`, then
# runtime/hle/game.c rt_game_alloc_done logs a request that failed (LARECOMP_LOG_ALLOC=<MB>: large ones too).
PATCHES[0x7000313868] = lambda gen, a: '{ c->x[20] = c->x[0]; extern void rt_game_alloc_done(Cpu *); rt_game_alloc_done(c); }'

# The 3D camera's projection (0x700023c304, called from 18 places): its aspect ratio, read from the camera at +0x20
# (`ldr s2, [x19, #0x20]`; set to 16:9 when a room's camera is made, 0x70002f27dc) goes through runtime/hle/game.c
# rt_cam_aspect - wider in an ultrawide window.
PATCHES[0x700023c484] = lambda gen, a: ('{ uint64_t ea = c->x[19] + 0x20ull; extern uint32_t rt_cam_aspect(uint64_t, uint32_t); '
                                        'c->v[2] = rt_cam_aspect(c->x[19], LD32(ea)); }')

# The game's world-to-screen projection (0x70002403bc: a camera, a point; the point on the screen as -1..1, through the
# camera's view and projection), its result stored (`str q2, [x1]`): runtime/hle/game.c rt_proj_out puts x in the
# middle 16:9's terms for the UI that places things over characters - prompts, speech bubbles - when the camera is
# widened (the UI is boxed into the middle 16:9, exec.c ui_boxed).
PATCHES[0x70002404dc] = lambda gen, a: (gen.lift(a).code + ' { extern void rt_proj_out(uint64_t, uint64_t, uint64_t); '
                                        'rt_proj_out(c->x[0], c->x[30], c->x[1]); }')
# Another of the game's world-to-screen projections (0x700024061c: the same, clipped at the camera's near plane), the
# one speech bubbles point their tails with: its camera kept at its start (`ldr q17, [x2]`; one of its two ends
# overwrites x0), its result through rt_proj_out at both ends (`str q2, [x1]`, `str q3, [x1]`).
from lifter import emit_asm_batch as _emit_asm_batch
PATCHES[0x700024061c] = lambda gen, a: ('{ extern void rt_proj_enter(uint64_t); rt_proj_enter(c->x[0]); } '
                                        + (_emit_asm_batch([gen.lift(a).asm]) if gen.lift(a).kind == 'asm' else gen.lift(a).code))
for _a in (0x700024085c, 0x70002408e4):
    PATCHES[_a] = lambda gen, a: (gen.lift(a).code + ' { extern void rt_proj_out_entered(uint64_t, uint64_t); '
                                  'rt_proj_out_entered(c->x[30], c->x[1]); }')


# ------------------------------------------------------------ built-in mods (the Video and Gameplay tabs)
# Fl4sh's mods for this game (Fl4sh9174 on GitHub, GameBanana mod 515215), made for emulators as code patches to v1.0.1,
# here as switches: each entry is the instruction a mod puts at that address, and the game runs it while the mod's
# setting is on (runtime/hle/game.c rt_mod), its own instruction otherwise - no rebuild to turn one on or off.
# gen.py emits `if (rt_mod(<id>)) { <the mod's instruction> } else { <the game's> }` (VARIANTS: address ->
# (id, instruction word)). The ids are runtime/hle/game.c's MOD_*.
MOD_FPS60, MOD_LOD, MOD_LIGHT, MOD_TEXT, MOD_NO_COLOR_FILTER, MOD_NO_SHARPEN, MOD_SUPERGUARD = 1, 2, 3, 4, 5, 6, 7
VARIANTS = {
    # 60 FPS: the game presents every vsync instead of every second (`mov w21, w2` -> `mov w21, #1`: the present
    # interval it sets), a clamp of its frame step left out (`csel w8, w8, w9, gt` -> `csel w8, w8, w8, gt`) and a
    # frame time of 16.67 ms halved (`movk w8, #0x4185, lsl #16` -> `#0x4105`)
    0x7000204740: (MOD_FPS60, 0x52800035),
    0x70002e77d0: (MOD_FPS60, 0x1a88c108),
    0x700059b864: (MOD_FPS60, 0x72a820a8),
    # Level of detail: objects always drawn at their most detailed (`ldr s0, [x20, #0x10]` -> `fmov s0, #-15.0`)
    0x700020451c: (MOD_LOD, 0x1e35d000),
    # Lighting fix (the code of Lighting Fix V3; its lamp and model files are a mod's own): a light record's first
    # value made unbounded (`ldr q0, [x8, #0x30]` -> `mov w8, #0x6c1c0000`, `str q0, [x24]` -> `str w8, [x24]`) and a
    # pair of 1.0 factors zero (`mov x9, #0x3f8000003f800000` -> `mov x9, xzr`)
    0x700037ccd8: (MOD_LIGHT, 0x52ad8388),
    0x700037cce8: (MOD_LIGHT, 0xb9000308),
    0x7000375dc8: (MOD_LIGHT, 0xaa1f03e9),
    # Faster text: the text's step per frame fixed (`fadd s0, s0, s1` -> `fmov s0, #3.0`; at 60 FPS it otherwise
    # crawls) and text skippable (`tbz w0, #0, ...` -> `mov w0, #1`)
    0x70002967c8: (MOD_TEXT, 0x1e211000),
    0x7000299ed4: (MOD_TEXT, 0x52800020),
    # The game's color filter off (`bl 0x700032ed44` -> `nop`)
    0x700032d74c: (MOD_NO_COLOR_FILTER, 0xd503201f),
    # The game's sharpening filter off (`mov w3, #4` -> `mov w3, #5`: the pass it picks)
    0x7000385084: (MOD_NO_SHARPEN, 0x528000a3),
    # Easy Superguard: a guard counts as a Superguard (`mov w20, #4` -> `mov w20, #5`)
    0x700072472c: (MOD_SUPERGUARD, 0x528000b4),
}
