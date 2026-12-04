// Button prompt icons redrawn for the controller in use (runtime/hle/glyphs.c decides what, this draws it): the
// game's own icon decoded, its symbol taken out and another drawn in its colors, then encoded back to BC7.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// The game icon's shape: a round button, a shoulder button (a rounded box), a trigger (a box rounded at one top
// corner), the four face buttons as dots with one lit, a stick
enum { GA_CIRCLE, GA_RECT, GA_TRIGGER, GA_DOTS, GA_STICK };
// What goes in it. Controller: a label, PlayStation's four shapes, the Menu / View / Create buttons' marks, a d-pad
// direction, the dot of a face position. Keyboard and mouse (the icon redrawn as a key): a key's label, an arrow
// key, a mouse button, four movement keys.
enum { GS_TEXT, GS_CROSS, GS_RING, GS_SQUARE, GS_TRIANGLE, GS_MENU, GS_VIEW, GS_SHARE, GS_DPAD, GS_DOT,
       GS_KEY, GS_ARROW_KEY, GS_MOUSE, GS_KEYS4 };
enum { GD_UP, GD_DOWN, GD_LEFT, GD_RIGHT };
enum { GM_LEFT, GM_RIGHT, GM_MIDDLE, GM_BODY, GM_WHEEL_UP, GM_WHEEL_DOWN };

typedef struct {
    int sym;           // GS_*
    char text[8];      // GS_TEXT / GS_KEY: the label (ASCII)
    int dir;           // GS_DPAD / GS_DOT / GS_ARROW_KEY: GD_*; GS_MOUSE: GM_*
    char keys[4][4];   // GS_KEYS4: the up, left, down and right keys' labels ("^" "v" "<" ">": arrows)
} GaSpec;

// bc7: the texture's level 0 as linear BC7 blocks, w x h texels (multiples of 4), its rows bottom first as the game
// stores its UI images; redrawn in place. shape: GA_*; dot_lit: GA_DOTS, the dot the game's icon lights (GD_*).
// ttf: a TrueType font for the labels (NULL: labels are left out). False: nothing changed.
bool glyph_art_render(uint8_t *bc7, int w, int h, int shape, int dot_lit, const GaSpec *s, const uint8_t *ttf);

// A font's button glyph (the button font TTYD ships, nintendo_ext_003: one channel, the shape solid and its symbol cut
// out of it; the text's color is the game's), redrawn in place: m is its cell as 8-bit coverage, w x h, rows top
// first. keep: the game's shape kept (its holes filled) and the new symbol cut out of it; else a round button where
// the glyph's ink is (a stick, a bare plus or minus). Keyboard symbols draw a key instead. False: nothing changed.
bool glyph_art_mask(uint8_t *m, int w, int h, int shape, bool keep, const GaSpec *s, const uint8_t *ttf);
// one BC4 block <-> its 16 texels
void glyph_bc4_decode(const uint8_t b[8], uint8_t px[16]);
void glyph_bc4_encode(const uint8_t px[16], uint8_t out[8]);

// Pictures with buttons in them (Origami King's 1000-Fold Arms prompts, the fishing bubble), as BC3 (RGBA) or BC5 (two
// channels: R the shade, G the alpha - read as R, R, R, G): their linear blocks <-> RGBA (straight alpha, w x h,
// multiples of 4). Encode writes only the blocks whose pixels differ from `was` (NULL: all of them).
enum { GF_BC3, GF_BC5 };
uint8_t *glyph_blocks_decode(const uint8_t *lin, int w, int h, int fmt);  // (malloc'd)
void glyph_blocks_encode(const uint8_t *rgba, const uint8_t *was, uint8_t *lin, int w, int h, int fmt);
// What goes in each button of a picture: its shape (GA_*), whether the game's shape stays (keep: its symbol cut out of
// it), the symbol; skip: left as it is
typedef struct { int shape; bool keep, skip; GaSpec s; } GaPart;
// The picture's buttons - its dark, colorless, opaque parts (a red arrow beside one stays as it is), left to right -
// redrawn in place, each in its own colors. -> how many were drawn; if there aren't n buttons, nothing changes and the
// result is -(the number found) - 1.
int glyph_art_picture(uint8_t *rgba, int w, int h, const GaPart *parts, int n, const uint8_t *ttf);
// A mip level (lv >= 1, w x h) made again from level 0 as redrawn (rgba0, w0 x h0), into its linear blocks
void glyph_art_mip(const uint8_t *rgba0, int w0, int h0, int lv, uint8_t *lin, int w, int h, int fmt);

// A _blur font's second channel (Origami King's nintendo_ext_003_blur: the glyph's silhouette, grown and softened), made
// again for a glyph redrawn in its first (r0: as the game had it, r: as redrawn, g: in and out; w x h, rows top first).
// same: the game's shape kept (a symbol cut out of it); else another shape, grown as much as the game's was.
void glyph_art_silhouette(const uint8_t *r0, const uint8_t *r, uint8_t *g, int w, int h, bool same);
