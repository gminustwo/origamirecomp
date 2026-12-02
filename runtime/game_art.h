// Pictures from the player's own game files for the start screen (runtime/ui/launcher.mm): a texture of one of the
// game's UI files (romfs ui/*.bfres.zst - TTYD's layouts, each with its textures in a BNTX), decoded to RGBA8.
// Nothing of the game ships with TTYDRecomp: these are read from the romfs the player set up.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *rgba;  // w * h * 4, straight alpha, top row first (malloc'd: game_art_free)
    int w, h;
} GameArt;

// The texture named `name` in the zstd-compressed file `path` (a .bfres or .bntx holding a BNTX): its first level,
// decoded (BC1 / BC3 / BC4 / BC5 / RGBA8, with the texture's channel mapping). False if the file or texture isn't
// there or its format isn't one of those (logged as [art]).
bool game_art_load(const char *path, const char *name, GameArt *out);
void game_art_free(GameArt *a);

#ifdef __cplusplus
}
#endif
