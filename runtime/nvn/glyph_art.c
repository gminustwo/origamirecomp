// Button prompt icons, redrawn (see glyph_art.h): decode the game's icon (bcdec), measure its colors, take its
// symbol out, draw the new one with 4x4 supersampling, encode it back to BC7 (mode 6). Everything here works on the
// icon upright, in its own pixels; the game's 36 x 36 icons are the reference size the shapes are laid out for.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glyph_art.h"

#define BCDEC_IMPLEMENTATION
#define BCDEC_STATIC
#include "../../third_party/bcdec/bcdec.h"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../../third_party/imgui/imstb_truetype.h"

#define SS 4        // supersampling per axis
#define MAXW 512    // largest icon handled (Origami King's button pictures: 272 x 144, 240 x 240)

typedef struct { float c[4]; } Px;  // straight-alpha RGBA, 0..255

static float lum(const float *c) { return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]; }

// ------------------------------------------------------------------ BC7 mode 6 encoder
// One subset, RGBA endpoints of 7 bits + a shared low bit each, 4-bit indices. Endpoints from the block's principal
// axis, then refined by least squares on the chosen indices; color errors count by the pixel's alpha (a transparent
// pixel's color doesn't show).
static const int k_w4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

static void quantize(const float e[4], int q[4], int *p) {  // -> 7-bit values and the shared bit, best of both bits
    float best = 1e30f;
    for (int pb = 0; pb < 2; pb++) {
        int t[4];
        float err = 0;
        for (int i = 0; i < 4; i++) {
            int v = (int)floorf((e[i] - pb) / 2 + 0.5f);
            t[i] = v < 0 ? 0 : v > 127 ? 127 : v;
            float d = (float)(t[i] * 2 + pb) - e[i];
            err += d * d;
        }
        if (err < best) best = err, *p = pb, memcpy(q, t, sizeof t);
    }
}

static float assign(const float px[16][4], const float wt[16][4], const int e0[4], const int e1[4], uint8_t idx[16]) {
    float pal[16][4], total = 0;
    for (int k = 0; k < 16; k++)
        for (int i = 0; i < 4; i++) pal[k][i] = (float)(((64 - k_w4[k]) * e0[i] + k_w4[k] * e1[i] + 32) >> 6);
    for (int j = 0; j < 16; j++) {
        float best = 1e30f;
        for (int k = 0; k < 16; k++) {
            float err = 0;
            for (int i = 0; i < 4; i++) { float d = pal[k][i] - px[j][i]; err += wt[j][i] * d * d; }
            if (err < best) best = err, idx[j] = (uint8_t)k;
        }
        total += best;
    }
    return total;
}

static void put_bits(uint8_t *b, int *pos, uint32_t v, int n) {
    for (int i = 0; i < n; i++, (*pos)++)
        if (v >> i & 1) b[*pos >> 3] |= (uint8_t)(1 << (*pos & 7));
}

static void bc7_encode_block(const Px *src, int stride, uint8_t out[16]) {
    float px[16][4], wt[16][4], mean[4] = {0};
    for (int j = 0; j < 16; j++) {
        const Px *p = &src[(j / 4) * stride + j % 4];
        float a = p->c[3] / 255;
        for (int i = 0; i < 4; i++) px[j][i] = p->c[i], wt[j][i] = i == 3 ? 1.0f : 0.05f + 0.95f * a;
        for (int i = 0; i < 4; i++) mean[i] += px[j][i] / 16;
    }
    // principal axis (power iteration on the covariance)
    float cov[4][4] = {{0}};
    for (int j = 0; j < 16; j++)
        for (int a = 0; a < 4; a++)
            for (int b = 0; b < 4; b++) cov[a][b] += (px[j][a] - mean[a]) * (px[j][b] - mean[b]);
    float ax[4] = {1, 1, 1, 1};
    for (int it = 0; it < 12; it++) {
        float n[4] = {0}, len = 0;
        for (int a = 0; a < 4; a++) for (int b = 0; b < 4; b++) n[a] += cov[a][b] * ax[b];
        for (int a = 0; a < 4; a++) len += n[a] * n[a];
        if (len < 1e-12f) break;
        len = sqrtf(len);
        for (int a = 0; a < 4; a++) ax[a] = n[a] / len;
    }
    float tmin = 1e30f, tmax = -1e30f;
    for (int j = 0; j < 16; j++) {
        float t = 0;
        for (int i = 0; i < 4; i++) t += (px[j][i] - mean[i]) * ax[i];
        if (t < tmin) tmin = t;
        if (t > tmax) tmax = t;
    }
    float e[2][4];
    for (int i = 0; i < 4; i++) {
        e[0][i] = fminf(255, fmaxf(0, mean[i] + ax[i] * tmin));
        e[1][i] = fminf(255, fmaxf(0, mean[i] + ax[i] * tmax));
    }
    int bq[2][4] = {{0}}, bp[2] = {0};
    uint8_t bidx[16] = {0};
    float berr = 1e30f;
    for (int it = 0; it < 4; it++) {
        int q[2][4], p[2], r0[4], r1[4];
        uint8_t idx[16];
        quantize(e[0], q[0], &p[0]);
        quantize(e[1], q[1], &p[1]);
        for (int i = 0; i < 4; i++) r0[i] = q[0][i] * 2 + p[0], r1[i] = q[1][i] * 2 + p[1];
        float err = assign(px, wt, r0, r1, idx);
        if (err < berr) berr = err, memcpy(bq, q, sizeof q), memcpy(bp, p, sizeof p), memcpy(bidx, idx, sizeof idx);
        if (err == 0) break;
        // least squares for the two endpoints, channel by channel, on these indices
        for (int i = 0; i < 4; i++) {
            double aa = 0, ab = 0, bb = 0, ax_ = 0, bx = 0;
            for (int j = 0; j < 16; j++) {
                double w1 = k_w4[idx[j]] / 64.0, w0 = 1 - w1, ww = wt[j][i];
                aa += ww * w0 * w0, ab += ww * w0 * w1, bb += ww * w1 * w1;
                ax_ += ww * w0 * px[j][i], bx += ww * w1 * px[j][i];
            }
            double det = aa * bb - ab * ab;
            if (fabs(det) < 1e-9) continue;
            e[0][i] = (float)fmin(255, fmax(0, (ax_ * bb - bx * ab) / det));
            e[1][i] = (float)fmin(255, fmax(0, (bx * aa - ax_ * ab) / det));
        }
    }
    if (bidx[0] >= 8) {  // the first index' top bit is implied 0: swap the endpoints
        int tq[4], tp = bp[0];
        memcpy(tq, bq[0], sizeof tq), memcpy(bq[0], bq[1], sizeof tq), memcpy(bq[1], tq, sizeof tq);
        bp[0] = bp[1], bp[1] = tp;
        for (int j = 0; j < 16; j++) bidx[j] = (uint8_t)(15 - bidx[j]);
    }
    memset(out, 0, 16);
    int pos = 0;
    put_bits(out, &pos, 1u << 6, 7);  // mode 6
    for (int i = 0; i < 4; i++) put_bits(out, &pos, (uint32_t)bq[0][i], 7), put_bits(out, &pos, (uint32_t)bq[1][i], 7);
    put_bits(out, &pos, (uint32_t)bp[0], 1);
    put_bits(out, &pos, (uint32_t)bp[1], 1);
    for (int j = 0; j < 16; j++) put_bits(out, &pos, bidx[j], j ? 4 : 3);
}

// ------------------------------------------------------------------ drawing
typedef struct {
    int w, h;
    Px *px;     // w * h
    float *cov;  // the symbol being drawn, supersampled (w * SS x h * SS)
    float fill[4], ring[3], glyph[3];  // the icon's colors: its inside (with its alpha), its rim, its symbol
} Icon;

static stbtt_fontinfo g_font;
static const uint8_t *g_font_data;
static bool g_font_ok;

static void icon_free(Icon *ic) {
    if (ic) free(ic->px), free(ic->cov), free(ic);
}

static Icon *icon_new(int w, int h) {
    Icon *ic = calloc(1, sizeof *ic);
    if (!ic) return NULL;
    ic->w = w, ic->h = h;
    ic->px = calloc((size_t)w * h, sizeof(Px));
    ic->cov = calloc((size_t)w * SS * h * SS, sizeof(float));
    if (!ic->px || !ic->cov) { icon_free(ic); return NULL; }
    return ic;
}

static void cov_clear(Icon *ic) { memset(ic->cov, 0, sizeof(float) * ic->w * SS * ic->h * SS); }

// coverage of a shape given by an inside test at each subsample (icon pixel coordinates)
#define COV_SHAPE(ic, inside)                                                                  \
    for (int sy = 0; sy < (ic)->h * SS; sy++)                                                  \
        for (int sx = 0; sx < (ic)->w * SS; sx++) {                                            \
            float x = (sx + 0.5f) / SS, y = (sy + 0.5f) / SS;                                  \
            (void)x, (void)y;                                                                  \
            if (inside) (ic)->cov[sy * (ic)->w * SS + sx] = 1;                                 \
        }

static float seg_dist(float x, float y, float x0, float y0, float x1, float y1) {
    float dx = x1 - x0, dy = y1 - y0, l = dx * dx + dy * dy;
    float t = l > 0 ? ((x - x0) * dx + (y - y0) * dy) / l : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    float ex = x0 + t * dx - x, ey = y0 + t * dy - y;
    return sqrtf(ex * ex + ey * ey);
}

static float box_dist(float x, float y, float cx, float cy, float hx, float hy, float r) {  // rounded box, signed
    float qx = fabsf(x - cx) - hx + r, qy = fabsf(y - cy) - hy + r;
    float ox = fmaxf(qx, 0), oy = fmaxf(qy, 0);
    return sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - r;
}

static void draw_seg(Icon *ic, float x0, float y0, float x1, float y1, float hw) {
    COV_SHAPE(ic, seg_dist(x, y, x0, y0, x1, y1) <= hw);
}

static bool in_tri(float x, float y, const float *t) {
    float d0 = (t[2] - t[0]) * (y - t[1]) - (t[3] - t[1]) * (x - t[0]);
    float d1 = (t[4] - t[2]) * (y - t[3]) - (t[5] - t[3]) * (x - t[2]);
    float d2 = (t[0] - t[4]) * (y - t[5]) - (t[1] - t[5]) * (x - t[4]);
    return (d0 >= 0 && d1 >= 0 && d2 >= 0) || (d0 <= 0 && d1 <= 0 && d2 <= 0);
}

// a label, centered on cx, cy, its capitals cap pixels tall, no wider than maxw
static void draw_text(Icon *ic, const char *s, float cx, float cy, float cap, float maxw) {
    if (!g_font_ok || !*s) return;
    int x0, y0, x1, y1;
    if (!stbtt_GetCodepointBox(&g_font, 'H', &x0, &y0, &x1, &y1) || y1 <= 0) return;
    float scale = cap * SS / y1;
    float width = 0;
    for (const char *p = s; *p; p++) {
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&g_font, (unsigned char)*p, &adv, &lsb);
        width += adv * scale;
        if (p[1]) width += stbtt_GetCodepointKernAdvance(&g_font, (unsigned char)*p, (unsigned char)p[1]) * scale;
    }
    if (width > maxw * SS) scale *= maxw * SS / width, width = maxw * SS;
    float pen = cx * SS - width / 2, base = cy * SS + y1 * scale / 2;
    int cw = ic->w * SS, ch = ic->h * SS;
    for (const char *p = s; *p; p++) {
        int cp = (unsigned char)*p, adv, lsb, bx0, by0, bx1, by1;
        stbtt_GetCodepointHMetrics(&g_font, cp, &adv, &lsb);
        float fx = pen - floorf(pen);
        stbtt_GetCodepointBitmapBoxSubpixel(&g_font, cp, scale, scale, fx, 0, &bx0, &by0, &bx1, &by1);
        int bw = bx1 - bx0, bh = by1 - by0;
        if (bw > 0 && bh > 0 && bw <= cw && bh <= ch) {
            unsigned char *bm = malloc((size_t)bw * bh);
            stbtt_MakeCodepointBitmapSubpixel(&g_font, bm, bw, bh, bw, scale, scale, fx, 0, cp);
            int ox = (int)floorf(pen) + bx0, oy = (int)floorf(base) + by0;
            for (int y = 0; y < bh; y++)
                for (int x = 0; x < bw; x++) {
                    int tx = ox + x, ty = oy + y;
                    if (tx < 0 || ty < 0 || tx >= cw || ty >= ch) continue;
                    float v = bm[y * bw + x] / 255.0f;
                    if (v > ic->cov[ty * cw + tx]) ic->cov[ty * cw + tx] = v;
                }
            free(bm);
        }
        pen += adv * scale;
        if (p[1]) pen += stbtt_GetCodepointKernAdvance(&g_font, cp, (unsigned char)p[1]) * scale;
    }
}

// the supersampled coverage, downsampled, laid over the icon in color c (a: its opacity); glow: a soft halo first
static void composite(Icon *ic, const float *c, float a, float glow) {
    int cw = ic->w * SS;
    float *k = malloc(sizeof(float) * ic->w * ic->h);
    for (int y = 0; y < ic->h; y++)
        for (int x = 0; x < ic->w; x++) {
            float s = 0;
            for (int j = 0; j < SS; j++) for (int i = 0; i < SS; i++) s += ic->cov[(y * SS + j) * cw + x * SS + i];
            k[y * ic->w + x] = s / (SS * SS);
        }
    for (int pass = glow > 0 ? 0 : 1; pass < 2; pass++)
        for (int y = 0; y < ic->h; y++)
            for (int x = 0; x < ic->w; x++) {
                float v;
                if (pass == 0) {  // (the halo: a 3 x 3 blur of the symbol)
                    v = 0;
                    for (int j = -1; j <= 1; j++)
                        for (int i = -1; i <= 1; i++) {
                            int xx = x + i, yy = y + j;
                            if (xx >= 0 && yy >= 0 && xx < ic->w && yy < ic->h) v += k[yy * ic->w + xx] * (i || j ? 1 : 2);
                        }
                    v = v / 10 * glow;
                } else {
                    v = k[y * ic->w + x];
                }
                v *= a;
                if (v <= 0) continue;
                Px *p = &ic->px[y * ic->w + x];
                float pa = p->c[3] / 255, oa = pa + v * (1 - pa);
                for (int i = 0; i < 3; i++) p->c[i] = oa > 0 ? (p->c[i] * pa * (1 - v) + c[i] * v) / oa : c[i];
                p->c[3] = oa * 255;
            }
    free(k);
}

// replaces the icon where the coverage is, with color c and alpha a (a shape's own body, not laid over)
static void paint(Icon *ic, const float *c, float a) {
    int cw = ic->w * SS;
    for (int y = 0; y < ic->h; y++)
        for (int x = 0; x < ic->w; x++) {
            float s = 0;
            for (int j = 0; j < SS; j++) for (int i = 0; i < SS; i++) s += ic->cov[(y * SS + j) * cw + x * SS + i];
            s /= SS * SS;
            if (s <= 0) continue;
            Px *p = &ic->px[y * ic->w + x];
            float pa = p->c[3] / 255, oa = pa * (1 - s) + a * s;
            for (int i = 0; i < 3; i++) p->c[i] = oa > 0 ? (p->c[i] * pa * (1 - s) + c[i] * a * s) / oa : c[i];
            p->c[3] = oa * 255;
        }
}

// ------------------------------------------------------------------ the icon's own colors, and its symbol taken out
// to the nearest transparent pixel (or the image's edge), up to 8 pixels (all that's asked: is it 2.5 / 5 inside)
static float edge_dist(const Icon *ic, int x, int y) {
    float best = fminf(fminf(fminf(x + 0.5f, y + 0.5f), fminf(ic->w - x - 0.5f, ic->h - y - 0.5f)), 8);
    for (int j = y - 8 < 0 ? 0 : y - 8; j < ic->h && j <= y + 8; j++)
        for (int i = x - 8 < 0 ? 0 : x - 8; i < ic->w && i <= x + 8; i++)
            if (ic->px[j * ic->w + i].c[3] < 100) {
                float d = sqrtf((float)((i - x) * (i - x) + (j - y) * (j - y)));
                if (d < best) best = d;
            }
    return best;
}

static int cmp_float(const void *a, const void *b) { float d = *(const float *)a - *(const float *)b; return d < 0 ? -1 : d > 0; }

// inner: pixels well inside the shape (where the symbol is); letter: the bright ones there (the symbol, a pixel more)
static void measure(Icon *ic, bool *letter, float inner_d) {
    int n = ic->w * ic->h, ni = 0;
    float *d = malloc(sizeof(float) * n), *ls = malloc(sizeof(float) * n);
    for (int y = 0; y < ic->h; y++) for (int x = 0; x < ic->w; x++) d[y * ic->w + x] = edge_dist(ic, x, y);
    float lmax = 0;
    for (int i = 0; i < n; i++)
        if (d[i] >= inner_d) { float l = lum(ic->px[i].c); ls[ni++] = l; if (l > lmax) lmax = l; }
    qsort(ls, ni, sizeof(float), cmp_float);
    float lmed = ni ? ls[ni / 2] : 0, thr = lmed + 0.3f * (lmax - lmed);
    bool *raw = calloc(n, 1);
    for (int i = 0; i < n; i++) raw[i] = d[i] >= inner_d && lum(ic->px[i].c) > thr;
    // the colors: the symbol's (its brightest), the inside's (the middle of the rest), the rim's (bright, at the edge)
    float g[3] = {0}, f[4] = {0}, r[3] = {0};
    int ng = 0, nf = 0, nr = 0;
    for (int i = 0; i < n; i++) {
        const float *c = ic->px[i].c;
        if (d[i] >= inner_d && lum(c) >= lmed + 0.85f * (lmax - lmed)) { for (int k = 0; k < 3; k++) g[k] += c[k]; ng++; }
        if (d[i] >= inner_d && !raw[i] && fabsf(lum(c) - lmed) <= 0.1f * (lmax - lmed) + 2) { for (int k = 0; k < 4; k++) f[k] += c[k]; nf++; }
    }
    float rl = 0;  // rim: the brightest quarter of the opaque pixels within 2.5 of the edge
    for (int i = 0; i < n; i++) if (d[i] < 2.5f && ic->px[i].c[3] > 200 && lum(ic->px[i].c) > rl) rl = lum(ic->px[i].c);
    for (int i = 0; i < n; i++) {
        const float *c = ic->px[i].c;
        if (d[i] < 2.5f && c[3] > 200 && lum(c) >= 0.75f * rl) { for (int k = 0; k < 3; k++) r[k] += c[k]; nr++; }
    }
    for (int k = 0; k < 3; k++) ic->glyph[k] = ng ? g[k] / ng : 255, ic->ring[k] = nr ? r[k] / nr : 200;
    for (int k = 0; k < 4; k++) ic->fill[k] = nf ? f[k] / nf : (k == 3 ? 224 : 30);
    if (letter)
        for (int y = 0; y < ic->h; y++)
            for (int x = 0; x < ic->w; x++) {
                bool m = false;
                for (int j = -1; j <= 1 && !m; j++)
                    for (int i = -1; i <= 1 && !m; i++) {
                        int xx = x + i, yy = y + j;
                        m = xx >= 0 && yy >= 0 && xx < ic->w && yy < ic->h && raw[yy * ic->w + xx];
                    }
                letter[y * ic->w + x] = m && d[y * ic->w + x] >= 2.5f;
            }
    free(raw), free(d), free(ls);
}

// the symbol's pixels filled in from around them (the inside's gradient carried across: Laplace, by relaxation)
static void erase(Icon *ic, const bool *letter) {
    int n = ic->w * ic->h;
    for (int i = 0; i < n; i++) if (letter[i]) memcpy(ic->px[i].c, ic->fill, sizeof ic->fill);
    for (int it = 0; it < 300; it++)
        for (int y = 0; y < ic->h; y++)
            for (int x = 0; x < ic->w; x++) {
                if (!letter[y * ic->w + x]) continue;
                float s[4] = {0};
                int c = 0;
                static const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
                for (int k = 0; k < 4; k++) {
                    int xx = x + dx[k], yy = y + dy[k];
                    if (xx < 0 || yy < 0 || xx >= ic->w || yy >= ic->h) continue;
                    for (int i = 0; i < 4; i++) s[i] += ic->px[yy * ic->w + xx].c[i];
                    c++;
                }
                if (c) for (int i = 0; i < 4; i++) ic->px[y * ic->w + x].c[i] = s[i] / c;
            }
}

// ------------------------------------------------------------------ the symbols
// (k: the icon's size over the reference 36 pixels; cx, cy: where the symbol is centered)
static void draw_symbol(Icon *ic, const GaSpec *s, int shape, float k, float cx, float cy) {
    float hw = 1.3f * k;  // stroke half-width (the game's letters: about 2.6 pixels)
    switch (s->sym) {
    case GS_TEXT: {
        size_t n = strlen(s->text);
        float cap = (n <= 1 ? 15.0f : n == 2 ? 11.5f : 8.5f) * k;
        float maxw = (shape == GA_CIRCLE ? 22.0f : 26.0f) * k;
        draw_text(ic, s->text, cx, cy, cap, maxw);
        break;
    }
    case GS_CROSS:
        draw_seg(ic, cx - 5.6f * k, cy - 5.6f * k, cx + 5.6f * k, cy + 5.6f * k, hw);
        draw_seg(ic, cx - 5.6f * k, cy + 5.6f * k, cx + 5.6f * k, cy - 5.6f * k, hw);
        break;
    case GS_RING: {
        float r = 6.4f * k;
        COV_SHAPE(ic, fabsf(sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy)) - r) <= hw);
        break;
    }
    case GS_SQUARE:
        COV_SHAPE(ic, fabsf(box_dist(x, y, cx, cy, 6.0f * k, 6.0f * k, 0.8f * k)) <= hw);
        break;
    case GS_TRIANGLE: {
        float t[6] = {cx, cy - 6.6f * k, cx + 7.2f * k, cy + 5.4f * k, cx - 7.2f * k, cy + 5.4f * k};
        COV_SHAPE(ic, seg_dist(x, y, t[0], t[1], t[2], t[3]) <= hw || seg_dist(x, y, t[2], t[3], t[4], t[5]) <= hw ||
                      seg_dist(x, y, t[4], t[5], t[0], t[1]) <= hw);
        break;
    }
    case GS_MENU:  // Xbox Menu, PlayStation Options: three bars
        for (int i = -1; i <= 1; i++) draw_seg(ic, cx - 6.0f * k, cy + i * 4.4f * k, cx + 6.0f * k, cy + i * 4.4f * k, 1.15f * k);
        break;
    case GS_VIEW: {  // Xbox View: two overlapping windows, the front one hiding the back one's corner
        float bx = cx + 2.2f * k, by = cy - 2.2f * k, fx = cx - 2.2f * k, fy = cy + 2.2f * k, hx = 4.6f * k, hy = 3.6f * k;
        float t = 1.05f * k;
        COV_SHAPE(ic, (fabsf(box_dist(x, y, bx, by, hx, hy, 1.0f * k)) <= t && box_dist(x, y, fx, fy, hx, hy, 1.0f * k) > t + 0.9f * k) ||
                      fabsf(box_dist(x, y, fx, fy, hx, hy, 1.0f * k)) <= t);
        break;
    }
    case GS_SHARE: {  // PlayStation Create / Share: three short rays fanning up and out from a point below them
        float ox = cx, oy = cy + 6.5f * k;
        for (int i = -1; i <= 1; i++) {
            float a = i * 0.72f, dx = sinf(a), dy = -cosf(a);
            draw_seg(ic, ox + dx * 4.5f * k, oy + dy * 4.5f * k, ox + dx * 12.5f * k, oy + dy * 12.5f * k, 1.2f * k);
        }
        break;
    }
    case GS_DPAD: {  // the cross, its arm for this direction solid and the rest outlined
        float a = 2.6f * k, l = 7.6f * k;
        COV_SHAPE(ic, fabsf(fminf(box_dist(x, y, cx, cy, a, l, 0.8f * k), box_dist(x, y, cx, cy, l, a, 0.8f * k))) <= 0.7f * k);
        float ax = s->dir == GD_LEFT ? -1 : s->dir == GD_RIGHT ? 1 : 0, ay = s->dir == GD_UP ? -1 : s->dir == GD_DOWN ? 1 : 0;
        float mx = cx + ax * (l + a) / 2, my = cy + ay * (l + a) / 2;
        COV_SHAPE(ic, box_dist(x, y, mx, my, ax ? (l - a) / 2 : a, ay ? (l - a) / 2 : a, 0.6f * k) <= 0);
        break;
    }
    default:
        break;
    }
}

// a key: its body in the icon's colors (rim around, a deeper lower edge), its label in the symbol's
static void draw_key(Icon *ic, float cx, float cy, float hx, float hy, float r, float rim, const char *label,
                     float cap, int arrow, bool lit) {
    float k = ic->w / 36.0f;
    cov_clear(ic);
    COV_SHAPE(ic, box_dist(x, y, cx, cy, hx, hy, r) <= 0);
    paint(ic, ic->ring, 1);
    cov_clear(ic);
    float lip = rim * 1.8f;  // (the lower edge: thicker, a key's side seen from above)
    COV_SHAPE(ic, box_dist(x, y, cx, cy - (lip - rim) / 2, hx - rim, hy - (rim + lip) / 2, fmaxf(r - rim, 0.5f)) <= 0);
    if (lit) paint(ic, ic->glyph, 1);
    else paint(ic, ic->fill, ic->fill[3] / 255);
    cov_clear(ic);
    float ty = cy - (lip - rim) / 2;
    if (arrow >= 0) {
        float a = fminf(hx, hy) * 0.55f, t[6];
        switch (arrow) {
        case GD_UP: t[0] = cx, t[1] = ty - a, t[2] = cx + a, t[3] = ty + a * 0.6f, t[4] = cx - a, t[5] = ty + a * 0.6f; break;
        case GD_DOWN: t[0] = cx, t[1] = ty + a, t[2] = cx + a, t[3] = ty - a * 0.6f, t[4] = cx - a, t[5] = ty - a * 0.6f; break;
        case GD_LEFT: t[0] = cx - a, t[1] = ty, t[2] = cx + a * 0.6f, t[3] = ty - a, t[4] = cx + a * 0.6f, t[5] = ty + a; break;
        default: t[0] = cx + a, t[1] = ty, t[2] = cx - a * 0.6f, t[3] = ty - a, t[4] = cx - a * 0.6f, t[5] = ty + a; break;
        }
        COV_SHAPE(ic, in_tri(x, y, t));
    } else {
        draw_text(ic, label, cx, ty, cap, (hx - rim) * 2 - 2.0f * k);
    }
    composite(ic, lit ? ic->fill : ic->glyph, 1, 0);
}

static float key_cap(const char *label, float k) {  // a key label's capital height by its length
    size_t n = strlen(label);
    return (n <= 1 ? 14.0f : n == 2 ? 11.0f : n == 3 ? 8.5f : 7.0f) * k;
}

static void draw_mouse(Icon *ic, int which) {
    float k = ic->w / 36.0f, cx = ic->w / 2.0f, top = 3.0f * k, bot = ic->h - 3.0f * k, hx = 9.5f * k;
    float cy = (top + bot) / 2, hy = (bot - top) / 2, split = top + 12.0f * k, rim = 1.6f * k;
    cov_clear(ic);
    COV_SHAPE(ic, box_dist(x, y, cx, cy, hx, hy, hx) <= 0);
    paint(ic, ic->ring, 1);
    cov_clear(ic);
    COV_SHAPE(ic, box_dist(x, y, cx, cy, hx - rim, hy - rim, hx - rim) <= 0);
    paint(ic, ic->fill, ic->fill[3] / 255);
    cov_clear(ic);  // the buttons: the one meant lit
    if (which == GM_LEFT || which == GM_RIGHT) {
        float side = which == GM_LEFT ? -1 : 1;
        COV_SHAPE(ic, box_dist(x, y, cx, cy, hx - rim, hy - rim, hx - rim) <= 0 && y < split && (x - cx) * side > 0.9f * k);
        paint(ic, ic->glyph, 1);
        cov_clear(ic);
    }
    // the seams: down the middle to the buttons' edge, and across under them; the wheel
    COV_SHAPE(ic, box_dist(x, y, cx, cy, hx - rim, hy - rim, hx - rim) <= 0 &&
                  ((fabsf(x - cx) <= 0.6f * k && y < split) || fabsf(y - split) <= 0.6f * k));
    paint(ic, ic->ring, 1);
    cov_clear(ic);
    float wy = top + 6.5f * k;
    COV_SHAPE(ic, box_dist(x, y, cx, wy, 1.6f * k, 3.2f * k, 1.6f * k) <= 0);
    paint(ic, which == GM_MIDDLE || which == GM_WHEEL_UP || which == GM_WHEEL_DOWN ? ic->glyph : ic->ring, 1);
    if (which == GM_WHEEL_UP || which == GM_WHEEL_DOWN) {  // an arrow under the buttons
        cov_clear(ic);
        float ay = split + 7.5f * k, d = which == GM_WHEEL_UP ? -1 : 1, a = 4.0f * k;
        float t[6] = {cx, ay + d * a, cx + a, ay - d * a * 0.5f, cx - a, ay - d * a * 0.5f};
        COV_SHAPE(ic, in_tri(x, y, t));
        paint(ic, ic->glyph, 1);
    }
}

// ------------------------------------------------------------------
bool glyph_art_render(uint8_t *bc7, int w, int h, int shape, int dot_lit, const GaSpec *s, const uint8_t *ttf) {
    if (w <= 0 || h <= 0 || w > MAXW || h > MAXW || (w & 3) || (h & 3)) return false;
    if (ttf != g_font_data) {
        g_font_data = ttf;
        g_font_ok = ttf && stbtt_InitFont(&g_font, ttf, stbtt_GetFontOffsetForIndex(ttf, 0));
    }
    Icon *ic = icon_new(w, h);
    if (!ic) return false;
    int bw = w / 4, bh = h / 4;
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            uint8_t texel[64];
            bcdec_bc7(bc7 + (by * bw + bx) * 16, texel, 16);
            for (int j = 0; j < 4; j++)
                for (int i = 0; i < 4; i++) {
                    Px *p = &ic->px[(h - 1 - (by * 4 + j)) * w + bx * 4 + i];  // (upright)
                    for (int c = 0; c < 4; c++) p->c[c] = texel[(j * 4 + i) * 4 + c];
                }
        }
    float k = w / 36.0f, cx = w / 2.0f, cy = h / 2.0f;
    bool *letter = calloc((size_t)w * h, 1);
    bool keyboard = s->sym >= GS_KEY;
    measure(ic, keyboard ? NULL : letter, 5.0f * k);
    // (the d-pad with no dot lit: nothing bright inside its rim - the symbol took the dark between the dots, and the
    // cross drawn for a controller was lost in its fill. The rim's color, as a lit dot's)
    if (shape == GA_DOTS && lum(ic->glyph) < lum(ic->ring)) memcpy(ic->glyph, ic->ring, sizeof ic->glyph);
    if (keyboard) {  // the icon redrawn whole: a key (or a mouse, or four keys)
        memset(ic->px, 0, sizeof(Px) * w * h);
        if (s->sym == GS_MOUSE) {
            draw_mouse(ic, s->dir);
        } else if (s->sym == GS_KEYS4) {  // up above, then left, down, right
            float kh = 5.6f * k, gap = 0.7f * k, r = 1.6f * k, rim = 1.0f * k;
            float row2 = h / 2.0f + kh + gap / 2 + 0.5f * k, row1 = row2 - 2 * kh - gap;
            float cap = 6.0f * k, x[4] = {cx, cx - 2 * kh - gap, cx, cx + 2 * kh + gap}, y[4] = {row1, row2, row2, row2};
            for (int i = 0; i < 4; i++) {
                const char *l = s->keys[i];
                int arrow = !strcmp(l, "^") ? GD_UP : !strcmp(l, "v") ? GD_DOWN : !strcmp(l, "<") ? GD_LEFT : !strcmp(l, ">") ? GD_RIGHT : -1;
                draw_key(ic, x[i], y[i], kh, kh, r, rim, l, cap, arrow, false);
            }
        } else {
            draw_key(ic, cx, cy, 15.5f * k, 14.5f * k, 4.5f * k, 1.6f * k, s->text, key_cap(s->text, k),
                     s->sym == GS_ARROW_KEY ? s->dir : -1, false);
        }
    } else if (shape == GA_DOTS && s->sym == GS_DOT) {  // the four dots: the light moved to another one
        static const int org[4][2] = {{12, 1}, {12, 22}, {2, 12}, {22, 12}};  // (GD_*: each dot's 12 x 12 box)
        int from = dot_lit, to = s->dir, other = -1;
        for (int i = 0; i < 4 && other < 0; i++) if (i != from && i != to) other = i;
        if (from != to && from >= 0 && from < 4 && to >= 0 && to < 4 && (int)(12 * k) <= 24) {  // (Prime's 36 x 36 icons)
            Px lit[24 * 24], dark[24 * 24];
            int n = (int)(12 * k);
            for (int y = 0; y < n; y++)
                for (int x = 0; x < n; x++) {
                    lit[y * n + x] = ic->px[((int)(org[from][1] * k) + y) * w + (int)(org[from][0] * k) + x];
                    dark[y * n + x] = ic->px[((int)(org[other][1] * k) + y) * w + (int)(org[other][0] * k) + x];
                }
            for (int y = 0; y < n; y++)
                for (int x = 0; x < n; x++) {
                    ic->px[((int)(org[to][1] * k) + y) * w + (int)(org[to][0] * k) + x] = lit[y * n + x];
                    ic->px[((int)(org[from][1] * k) + y) * w + (int)(org[from][0] * k) + x] = dark[y * n + x];
                }
        }
    } else {  // the symbol replaced, in the shape's own colors
        if (shape == GA_DOTS || shape == GA_STICK) {  // (no letter to take out: a round button drawn over it)
            memset(ic->px, 0, sizeof(Px) * w * h);
            cov_clear(ic);
            COV_SHAPE(ic, (x - cx) * (x - cx) + (y - cy) * (y - cy) <= 16.6f * k * 16.6f * k);
            paint(ic, ic->ring, 1);
            cov_clear(ic);
            COV_SHAPE(ic, (x - cx) * (x - cx) + (y - cy) * (y - cy) <= 15.0f * k * 15.0f * k);
            paint(ic, ic->fill, ic->fill[3] / 255);
            shape = GA_CIRCLE;
        } else {
            erase(ic, letter);
        }
        if (shape == GA_TRIGGER) cy += 1.0f * k;  // (its rounded corner makes its middle sit lower)
        cov_clear(ic);
        draw_symbol(ic, s, shape, k, cx, cy);
        composite(ic, ic->glyph, 1, 0.45f);
    }
    free(letter);
    // encoded back, rows bottom first again; color under fully transparent pixels black, as the game's
    Px *flip = malloc(sizeof(Px) * w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            Px p = ic->px[(h - 1 - y) * w + x];
            for (int c = 0; c < 4; c++) p.c[c] = fminf(255, fmaxf(0, p.c[c]));
            if (p.c[3] < 0.5f) memset(&p, 0, sizeof p);
            flip[y * w + x] = p;
        }
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) bc7_encode_block(&flip[(by * 4) * w + bx * 4], w, bc7 + (by * bw + bx) * 16);
    free(flip);
    icon_free(ic);
    return true;
}

// ------------------------------------------------------------------ a font's button glyphs (one channel)
// BC4 blocks (8 bytes: two endpoints, sixteen 3-bit indices)
void glyph_bc4_decode(const uint8_t b[8], uint8_t px[16]) {
    int r0 = b[0], r1 = b[1], p[8] = {r0, r1};
    if (r0 > r1) for (int i = 1; i <= 6; i++) p[1 + i] = ((7 - i) * r0 + i * r1 + 3) / 7;
    else {
        for (int i = 1; i <= 4; i++) p[1 + i] = ((5 - i) * r0 + i * r1 + 2) / 5;
        p[6] = 0, p[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= (uint64_t)b[2 + i] << (8 * i);
    for (int i = 0; i < 16; i++) px[i] = (uint8_t)p[(bits >> (3 * i)) & 7];
}

static int bc4_try(const uint8_t px[16], int r0, int r1, uint8_t out[8]) {  // -> the squared error
    int p[8] = {r0, r1};
    if (r0 > r1) for (int i = 1; i <= 6; i++) p[1 + i] = ((7 - i) * r0 + i * r1 + 3) / 7;
    else {
        for (int i = 1; i <= 4; i++) p[1 + i] = ((5 - i) * r0 + i * r1 + 2) / 5;
        p[6] = 0, p[7] = 255;
    }
    uint64_t bits = 0;
    int err = 0;
    for (int i = 0; i < 16; i++) {
        int best = 0, be = 1 << 30;
        for (int k = 0; k < 8; k++) { int d = (px[i] - p[k]) * (px[i] - p[k]); if (d < be) be = d, best = k; }
        bits |= (uint64_t)best << (3 * i);
        err += be;
    }
    out[0] = (uint8_t)r0, out[1] = (uint8_t)r1;
    for (int i = 0; i < 6; i++) out[2 + i] = (uint8_t)(bits >> (8 * i));
    return err;
}

void glyph_bc4_encode(const uint8_t px[16], uint8_t out[8]) {
    int mn = 255, mx = 0, mn2 = 255, mx2 = 0;  // (2: without the 0s and 255s, which the six-value mode has as they are)
    for (int i = 0; i < 16; i++) {
        if (px[i] < mn) mn = px[i];
        if (px[i] > mx) mx = px[i];
        if (px[i] > 0 && px[i] < 255) { if (px[i] < mn2) mn2 = px[i]; if (px[i] > mx2) mx2 = px[i]; }
    }
    if (mn == mx) { memset(out, 0, 8); out[0] = out[1] = (uint8_t)mx; return; }
    uint8_t a[8], b[8];
    int ea = bc4_try(px, mx, mn, a);
    int eb = mn2 <= mx2 ? bc4_try(px, mn2, mx2, b) : bc4_try(px, 0, 0, b);
    memcpy(out, eb < ea ? b : a, 8);
}

static float cov_at(const Icon *ic, int x, int y) {  // a pixel's coverage, from its subsamples
    int cw = ic->w * SS;
    float s = 0;
    for (int j = 0; j < SS; j++) for (int i = 0; i < SS; i++) s += ic->cov[(y * SS + j) * cw + x * SS + i];
    return s / (SS * SS);
}

// out = max(out, coverage), or with cut: out *= 1 - coverage
static void cov_into(const Icon *ic, float *out, bool cut) {
    for (int y = 0; y < ic->h; y++)
        for (int x = 0; x < ic->w; x++) {
            float c = cov_at(ic, x, y);
            float *o = &out[y * ic->w + x];
            if (cut) *o *= 1 - c;
            else if (c > *o) *o = c;
        }
}

// a key: its body solid, the outline of its top cut out of it (a key's top seen from above: its lower edge deeper),
// its label or arrow cut out of the top
static void mask_key(Icon *ic, float *out, float cx, float cy, float hx, float hy, float r, float k, const char *label,
                     float cap, int arrow) {
    cov_clear(ic);
    COV_SHAPE(ic, box_dist(x, y, cx, cy, hx, hy, r) <= 0);
    cov_into(ic, out, false);
    float rim = fmaxf(1.4f * k, 1.2f), lip = rim * 2.2f, line = fmaxf(0.55f * k, 0.6f);
    float ty = cy - (lip - rim) / 2, thx = hx - rim, thy = hy - (rim + lip) / 2, tr = fmaxf(r - rim, 0.5f);
    cov_clear(ic);
    COV_SHAPE(ic, fabsf(box_dist(x, y, cx, ty, thx, thy, tr)) <= line / 2);
    cov_into(ic, out, true);
    cov_clear(ic);
    if (arrow >= 0) {
        float a = fminf(thx, thy) * 0.55f, t[6];
        switch (arrow) {
        case GD_UP: t[0] = cx, t[1] = ty - a, t[2] = cx + a, t[3] = ty + a * 0.6f, t[4] = cx - a, t[5] = ty + a * 0.6f; break;
        case GD_DOWN: t[0] = cx, t[1] = ty + a, t[2] = cx + a, t[3] = ty - a * 0.6f, t[4] = cx - a, t[5] = ty - a * 0.6f; break;
        case GD_LEFT: t[0] = cx - a, t[1] = ty, t[2] = cx + a * 0.6f, t[3] = ty - a, t[4] = cx + a * 0.6f, t[5] = ty + a; break;
        default: t[0] = cx + a, t[1] = ty, t[2] = cx - a * 0.6f, t[3] = ty - a, t[4] = cx - a * 0.6f, t[5] = ty + a; break;
        }
        COV_SHAPE(ic, in_tri(x, y, t));
    } else {
        draw_text(ic, label, cx, ty, cap, thx * 2 - 1.5f * k);
    }
    cov_into(ic, out, true);
}

bool glyph_art_mask(uint8_t *m, int w, int h, int shape, bool keep, const GaSpec *s, const uint8_t *ttf) {
    if (w <= 0 || h <= 0 || w > MAXW || h > MAXW) return false;
    if (ttf != g_font_data) {
        g_font_data = ttf;
        g_font_ok = ttf && stbtt_InitFont(&g_font, ttf, stbtt_GetFontOffsetForIndex(ttf, 0));
    }
    int x0 = w, y0 = h, x1 = -1, y1 = -1;  // the glyph's ink
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (m[y * w + x] >= 128) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
    if (x1 < 0 || x1 - x0 < 7 || y1 - y0 < 7) return false;  // (no glyph: a font's stand-in dot - the MARIO fonts' A)
    float bw = (float)(x1 - x0 + 1), bh = (float)(y1 - y0 + 1), cx = (x0 + x1 + 1) / 2.0f, cy = (y0 + y1 + 1) / 2.0f;
    float k = fminf(bw, bh) / 33.0f;  // (the reference: the 36 x 36 icons' round button, 33 across)
    Icon *ic = icon_new(w, h);
    float *out = calloc((size_t)w * h, sizeof(float));
    if (!ic || !out) { free(out), icon_free(ic); return false; }
    if (s->sym >= GS_KEY) {  // a key (four keys, a mouse) in the glyph's place
        float hx = bw / 2 - 0.5f, hy = fminf(bh, bw * 0.96f) / 2 - 0.5f;
        if (s->sym == GS_MOUSE) {
            float top = cy - hy, bot = cy + hy, mhx = fminf(hx, 0.62f * hy), my = (top + bot) / 2, mhy = (bot - top) / 2;
            float split = top + 0.75f * mhy, rim = fmaxf(2.0f * k, 1.5f);
            cov_clear(ic);  // the outline, the seams; then the button meant (or the wheel)
            COV_SHAPE(ic, box_dist(x, y, cx, my, mhx, mhy, mhx) <= 0 &&
                          (box_dist(x, y, cx, my, mhx - rim, mhy - rim, mhx - rim) > 0 ||
                           (fabsf(x - cx) <= 0.45f * rim && y < split) || fabsf(y - split) <= 0.45f * rim));
            cov_into(ic, out, false);
            cov_clear(ic);
            if (s->dir == GM_LEFT || s->dir == GM_RIGHT) {
                float side = s->dir == GM_LEFT ? -1 : 1;
                COV_SHAPE(ic, box_dist(x, y, cx, my, mhx, mhy, mhx) <= 0 && y < split && (x - cx) * side > 0);
            } else {
                COV_SHAPE(ic, box_dist(x, y, cx, top + 0.4f * mhy, 0.13f * mhx + 1, 0.2f * mhy, 0.13f * mhx + 1) <= 0);
            }
            cov_into(ic, out, false);
            if (s->dir == GM_WHEEL_UP || s->dir == GM_WHEEL_DOWN) {
                cov_clear(ic);
                float ay = split + 0.45f * (bot - split), d = s->dir == GM_WHEEL_UP ? -1 : 1, a = 0.3f * mhx;
                float t[6] = {cx, ay + d * a, cx + a, ay - d * a * 0.5f, cx - a, ay - d * a * 0.5f};
                COV_SHAPE(ic, in_tri(x, y, t));
                cov_into(ic, out, false);
            }
        } else if (s->sym == GS_KEYS4) {  // up above, then left, down, right
            float gap = fmaxf(0.7f * k, 1), kh = fminf((bw - 2 * gap) / 6, (bh - gap) / 4) - 0.25f;
            float row1 = cy - kh - gap / 2, row2 = cy + kh + gap / 2;
            float xs[4] = {cx, cx - 2 * kh - gap, cx, cx + 2 * kh + gap}, ys[4] = {row1, row2, row2, row2};
            for (int i = 0; i < 4; i++) {
                const char *l = s->keys[i];
                int arrow = !strcmp(l, "^") ? GD_UP : !strcmp(l, "v") ? GD_DOWN : !strcmp(l, "<") ? GD_LEFT : !strcmp(l, ">") ? GD_RIGHT : -1;
                mask_key(ic, out, xs[i], ys[i], kh, kh, kh * 0.3f, k * 0.45f, l, kh * 0.8f, arrow);
            }
        } else {
            mask_key(ic, out, cx, cy, hx, hy, 0.24f * fminf(hx, hy), k, s->text, key_cap(s->text, k),
                     s->sym == GS_ARROW_KEY ? s->dir : -1);
        }
    } else {
        if (keep) {  // the game's shape, its symbol's holes filled: what the background can't reach from the edge
            uint8_t *bg = calloc((size_t)w * h, 1);
            int *st = malloc(sizeof(int) * w * h), n = 0;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    if ((x == 0 || y == 0 || x == w - 1 || y == h - 1) && m[y * w + x] < 128) bg[y * w + x] = 1, st[n++] = y * w + x;
            while (n) {
                int p = st[--n], x = p % w, y = p / w;
                static const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
                for (int d = 0; d < 4; d++) {
                    int xx = x + dx[d], yy = y + dy[d];
                    if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                    int q = yy * w + xx;
                    if (!bg[q] && m[q] < 128) bg[q] = 1, st[n++] = q;
                }
            }
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    int p = y * w + x;
                    bool edge = bg[p] || (x > 0 && bg[p - 1]) || (x < w - 1 && bg[p + 1]) || (y > 0 && bg[p - w]) || (y < h - 1 && bg[p + w]);
                    out[p] = edge ? m[p] / 255.0f : 1;
                }
            free(bg), free(st);
        } else {  // (no one shape to keep - four dots, a stick: a round button there)
            float r = fminf(bw, bh) / 2;
            cov_clear(ic);
            COV_SHAPE(ic, (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r);
            cov_into(ic, out, false);
        }
        cov_clear(ic);
        if (s->sym == GS_DOT) {  // (the d-pad as round buttons: an arrow, as the game's)
            float a = 7.0f * k, t[6];
            switch (s->dir) {
            case GD_UP: t[0] = cx, t[1] = cy - a, t[2] = cx + a, t[3] = cy + a * 0.6f, t[4] = cx - a, t[5] = cy + a * 0.6f; break;
            case GD_DOWN: t[0] = cx, t[1] = cy + a, t[2] = cx + a, t[3] = cy - a * 0.6f, t[4] = cx - a, t[5] = cy - a * 0.6f; break;
            case GD_LEFT: t[0] = cx - a, t[1] = cy, t[2] = cx + a * 0.6f, t[3] = cy - a, t[4] = cx + a * 0.6f, t[5] = cy + a; break;
            default: t[0] = cx + a, t[1] = cy, t[2] = cx - a * 0.6f, t[3] = cy - a, t[4] = cx - a * 0.6f, t[5] = cy + a; break;
            }
            COV_SHAPE(ic, in_tri(x, y, t));
        } else {
            int sh = shape == GA_RECT || shape == GA_TRIGGER ? shape : GA_CIRCLE;
            draw_symbol(ic, s, sh, k, cx, cy + (sh == GA_TRIGGER ? 1.0f * k : 0));
        }
        cov_into(ic, out, true);
    }
    for (int i = 0; i < w * h; i++) m[i] = (uint8_t)fminf(255, fmaxf(0, out[i] * 255 + 0.5f));
    free(out), icon_free(ic);
    return true;
}

// ------------------------------------------------------------------ buttons in a picture (Origami King's)
// BC1 colors (565 endpoints, four colors; as in a BC3 block, where the color part is always four-color): endpoints
// from the block's principal axis, weighted by alpha (a transparent pixel's color doesn't show), refined once by
// least squares on the chosen indices
static int to565(const float c[3]) {
    int r = (int)fminf(31, fmaxf(0, c[0] * 31 / 255 + 0.5f)), g = (int)fminf(63, fmaxf(0, c[1] * 63 / 255 + 0.5f));
    int b = (int)fminf(31, fmaxf(0, c[2] * 31 / 255 + 0.5f));
    return r << 11 | g << 5 | b;
}
static void from565(int v, float c[3]) {
    int r = v >> 11 & 31, g = v >> 5 & 63, b = v & 31;
    c[0] = (float)(r << 3 | r >> 2), c[1] = (float)(g << 2 | g >> 4), c[2] = (float)(b << 3 | b >> 2);
}
static float bc1_assign(const float px[16][3], const float wt[16], int c0, int c1, uint8_t idx[16]) {
    float pal[4][3], total = 0;
    from565(c0, pal[0]), from565(c1, pal[1]);
    for (int i = 0; i < 3; i++) pal[2][i] = (2 * pal[0][i] + pal[1][i]) / 3, pal[3][i] = (pal[0][i] + 2 * pal[1][i]) / 3;
    for (int j = 0; j < 16; j++) {
        float best = 1e30f;
        for (int k = 0; k < 4; k++) {
            float e = 0;
            for (int i = 0; i < 3; i++) { float d = pal[k][i] - px[j][i]; e += d * d; }
            if (e < best) best = e, idx[j] = (uint8_t)k;
        }
        total += wt[j] * best;
    }
    return total;
}
static void bc1_encode(const uint8_t rgba[64], uint8_t out[8]) {
    float px[16][3], wt[16], mean[3] = {0}, wsum = 0;
    for (int j = 0; j < 16; j++) {
        wt[j] = 0.02f + rgba[j * 4 + 3] / 255.0f;
        for (int i = 0; i < 3; i++) px[j][i] = rgba[j * 4 + i], mean[i] += wt[j] * px[j][i];
        wsum += wt[j];
    }
    for (int i = 0; i < 3; i++) mean[i] /= wsum;
    float cov[3][3] = {{0}}, ax[3] = {1, 1, 1};
    for (int j = 0; j < 16; j++)
        for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++) cov[a][b] += wt[j] * (px[j][a] - mean[a]) * (px[j][b] - mean[b]);
    for (int it = 0; it < 10; it++) {
        float n[3] = {0}, len = 0;
        for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) n[a] += cov[a][b] * ax[b];
        for (int a = 0; a < 3; a++) len += n[a] * n[a];
        if (len < 1e-12f) break;
        len = sqrtf(len);
        for (int a = 0; a < 3; a++) ax[a] = n[a] / len;
    }
    float tmin = 1e30f, tmax = -1e30f;
    for (int j = 0; j < 16; j++) {
        if (rgba[j * 4 + 3] == 0) continue;
        float t = 0;
        for (int i = 0; i < 3; i++) t += (px[j][i] - mean[i]) * ax[i];
        tmin = fminf(tmin, t), tmax = fmaxf(tmax, t);
    }
    if (tmin > tmax) tmin = tmax = 0;
    float e0[3], e1[3];
    for (int i = 0; i < 3; i++) e0[i] = mean[i] + ax[i] * tmax, e1[i] = mean[i] + ax[i] * tmin;
    int c0 = to565(e0), c1 = to565(e1);
    uint8_t idx[16], bidx[16];
    float berr = bc1_assign(px, wt, c0, c1, bidx);
    int b0 = c0, b1 = c1;
    // least squares on these indices (weights 1, 0, 2/3, 1/3 of endpoint 0)
    static const float w0[4] = {1, 0, 2.0f / 3, 1.0f / 3};
    double aa = 0, ab = 0, bb = 0, ax_[3] = {0}, bx[3] = {0};
    for (int j = 0; j < 16; j++) {
        double a = w0[bidx[j]], b = 1 - a, w = wt[j];
        aa += w * a * a, ab += w * a * b, bb += w * b * b;
        for (int i = 0; i < 3; i++) ax_[i] += w * a * px[j][i], bx[i] += w * b * px[j][i];
    }
    double det = aa * bb - ab * ab;
    if (fabs(det) > 1e-9) {
        float f0[3], f1[3];
        for (int i = 0; i < 3; i++) f0[i] = (float)((ax_[i] * bb - bx[i] * ab) / det), f1[i] = (float)((bx[i] * aa - ax_[i] * ab) / det);
        int d0 = to565(f0), d1 = to565(f1);
        float err = bc1_assign(px, wt, d0, d1, idx);
        if (err < berr) berr = err, b0 = d0, b1 = d1, memcpy(bidx, idx, 16);
    }
    if (b0 < b1) {  // (c0 > c1: the four-color order, for decoders that read it so)
        int t = b0; b0 = b1, b1 = t;
        for (int j = 0; j < 16; j++) bidx[j] = (uint8_t)(bidx[j] == 0 ? 1 : bidx[j] == 1 ? 0 : bidx[j] == 2 ? 3 : 2);
    }
    if (b0 == b1) memset(bidx, 0, 16);
    out[0] = (uint8_t)b0, out[1] = (uint8_t)(b0 >> 8), out[2] = (uint8_t)b1, out[3] = (uint8_t)(b1 >> 8);
    uint32_t bits = 0;
    for (int j = 0; j < 16; j++) bits |= (uint32_t)bidx[j] << (2 * j);
    for (int i = 0; i < 4; i++) out[4 + i] = (uint8_t)(bits >> (8 * i));
}

static void block_decode(const uint8_t *b, int fmt, uint8_t rgba[64]) {  // -> 4 x 4 RGBA (BC5: R, R, R, G)
    if (fmt == GF_BC3) { bcdec_bc3(b, rgba, 16); return; }
    uint8_t r[16], g[16];
    glyph_bc4_decode(b, r);
    glyph_bc4_decode(b + 8, g);
    for (int j = 0; j < 16; j++) rgba[j * 4] = rgba[j * 4 + 1] = rgba[j * 4 + 2] = r[j], rgba[j * 4 + 3] = g[j];
}
static void block_encode(const uint8_t rgba[64], int fmt, uint8_t *b) {
    uint8_t a[16], r[16];
    for (int j = 0; j < 16; j++) a[j] = rgba[j * 4 + 3], r[j] = rgba[j * 4];
    if (fmt == GF_BC3) {
        glyph_bc4_encode(a, b);  // (BC3's alpha block is a BC4 block)
        bc1_encode(rgba, b + 8);
    } else {
        glyph_bc4_encode(r, b);
        glyph_bc4_encode(a, b + 8);
    }
}

uint8_t *glyph_blocks_decode(const uint8_t *lin, int w, int h, int fmt) {
    uint8_t *rgba = malloc((size_t)w * h * 4);
    if (!rgba) return NULL;
    int wb = w / 4;
    for (int by = 0; by < h / 4; by++)
        for (int bx = 0; bx < wb; bx++) {
            uint8_t t[64];
            block_decode(lin + ((size_t)by * wb + bx) * 16, fmt, t);
            for (int j = 0; j < 16; j++) memcpy(rgba + (((size_t)by * 4 + j / 4) * w + bx * 4 + j % 4) * 4, t + j * 4, 4);
        }
    return rgba;
}

void glyph_blocks_encode(const uint8_t *rgba, const uint8_t *was, uint8_t *lin, int w, int h, int fmt) {
    int wb = w / 4;
    for (int by = 0; by < h / 4; by++)
        for (int bx = 0; bx < wb; bx++) {
            uint8_t t[64];
            bool changed = !was;
            for (int j = 0; j < 16; j++) {
                size_t o = (((size_t)by * 4 + j / 4) * w + bx * 4 + j % 4) * 4;
                memcpy(t + j * 4, rgba + o, 4);
                if (was && memcmp(rgba + o, was + o, 4)) changed = true;
            }
            if (changed) block_encode(t, fmt, lin + ((size_t)by * wb + bx) * 16);
        }
}

// the picture's buttons: dark, colorless, opaque pixels (a colored arrow next to one isn't one)
static bool ink_px(const uint8_t *p) {
    int mx = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
    int mn = p[0] < p[1] ? (p[0] < p[2] ? p[0] : p[2]) : (p[1] < p[2] ? p[1] : p[2]);
    return p[3] >= 128 && lum((const float[3]){p[0], p[1], p[2]}) < 96 && mx - mn < 64;
}

typedef struct { int x0, y0, x1, y1, area, merged; } Comp;

static bool outside_like(const uint8_t *p, const float *edge) {  // a pixel like the region's edge (see above)
    if (edge[3] < 128) return p[3] < 128;
    if (p[3] < 128) return false;
    float d = 0;
    for (int k = 0; k < 3; k++) d += (p[k] - edge[k]) * (p[k] - edge[k]);
    return d < 60 * 60;
}

int glyph_art_picture(uint8_t *rgba, int w, int h, const GaPart *parts, int n, const uint8_t *ttf) {
    if (w <= 0 || h <= 0 || w > MAXW || h > MAXW) return 0;
    int *lab = malloc(sizeof(int) * w * h), *st = malloc(sizeof(int) * w * h);
    Comp comps[64];
    int nc = 0;
    for (int i = 0; i < w * h; i++) lab[i] = ink_px(rgba + i * 4) ? 0 : -1;  // (0: ink not yet labeled)
    for (int i = 0; i < w * h; i++) {  // connected parts (4-neighbors)
        if (lab[i] != 0) continue;
        if (nc == 64) { lab[i] = -1; continue; }
        Comp c = {i % w, i / w, i % w, i / w, 0, -1};
        int sp = 0;
        st[sp++] = i, lab[i] = nc + 1;
        while (sp) {
            int p = st[--sp], x = p % w, y = p / w;
            c.area++;
            if (x < c.x0) c.x0 = x;
            if (x > c.x1) c.x1 = x;
            if (y < c.y0) c.y0 = y;
            if (y > c.y1) c.y1 = y;
            static const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
            for (int d = 0; d < 4; d++) {
                int xx = x + dx[d], yy = y + dy[d];
                if (xx < 0 || yy < 0 || xx >= w || yy >= h || lab[yy * w + xx] != 0) continue;
                lab[yy * w + xx] = nc + 1, st[sp++] = yy * w + xx;
            }
        }
        comps[nc++] = c;
    }
    // specks out; a part whose box lies mostly in a bigger one's (a stick's middle inside its rim, its top over its
    // base) is that one's
    int big = 0;
    for (int i = 0; i < nc; i++) if (comps[i].area > big) big = comps[i].area;
    for (int i = 0; i < nc; i++)
        if (comps[i].area < 40 || comps[i].area * 8 < big) comps[i].merged = -2;
    for (int i = 0; i < nc; i++) {
        if (comps[i].merged == -2) continue;
#define BOX(c) (((c).x1 - (c).x0 + 1) * ((c).y1 - (c).y0 + 1))
        int ai = BOX(comps[i]), best = -1;
        for (int j = 0; j < nc; j++) {  // (by their boxes' size: a stick's rim has fewer pixels than its middle)
            if (j == i || comps[j].merged == -2 || BOX(comps[j]) < ai || (BOX(comps[j]) == ai && j > i)) continue;
            int ix = (comps[i].x1 < comps[j].x1 ? comps[i].x1 : comps[j].x1) - (comps[i].x0 > comps[j].x0 ? comps[i].x0 : comps[j].x0) + 1;
            int iy = (comps[i].y1 < comps[j].y1 ? comps[i].y1 : comps[j].y1) - (comps[i].y0 > comps[j].y0 ? comps[i].y0 : comps[j].y0) + 1;
            if (ix > 0 && iy > 0 && ix * iy * 2 >= ai && (best < 0 || BOX(comps[j]) > BOX(comps[best]))) best = j;
        }
#undef BOX
        comps[i].merged = best;
    }
    for (int i = 0; i < nc; i++)  // (to the outermost: a chain of merges ends at one that stays)
        for (int hop = 0; hop < 8 && comps[i].merged >= 0 && comps[comps[i].merged].merged >= 0; hop++)
            comps[i].merged = comps[comps[i].merged].merged;
    for (int i = 0; i < nc; i++) {  // (each button's box: all of it)
        int r = comps[i].merged;
        if (r < 0) continue;
        if (comps[i].x0 < comps[r].x0) comps[r].x0 = comps[i].x0;
        if (comps[i].y0 < comps[r].y0) comps[r].y0 = comps[i].y0;
        if (comps[i].x1 > comps[r].x1) comps[r].x1 = comps[i].x1;
        if (comps[i].y1 > comps[r].y1) comps[r].y1 = comps[i].y1;
    }
    int order[64], no = 0;
    for (int i = 0; i < nc; i++)
        if (comps[i].merged == -1) order[no++] = i;
    for (int a = 1; a < no; a++)  // left to right
        for (int b = a; b > 0 && comps[order[b]].x0 + comps[order[b]].x1 < comps[order[b - 1]].x0 + comps[order[b - 1]].x1; b--) {
            int t = order[b]; order[b] = order[b - 1], order[b - 1] = t;
        }
    int drawn = 0;
    if (getenv("LARECOMP_DEBUG_PICTURE"))  // (debug: the parts found)
        for (int i = 0; i < nc; i++)
            fprintf(stderr, "[glyphs] picture part %d: %d,%d - %d,%d, %d pixels, %s %d\n", i, comps[i].x0, comps[i].y0,
                    comps[i].x1, comps[i].y1, comps[i].area, comps[i].merged == -2 ? "speck" : comps[i].merged < 0 ? "button" : "part of",
                    comps[i].merged);
    if (no != n) {
        free(lab), free(st);
        return -no - 1;  // (not the buttons expected: left as it is)
    }
    for (int q = 0; q < n; q++) {
        if (parts[q].skip) continue;
        int ci = order[q];
        Comp c = comps[ci];
        int x0 = c.x0 - 4 < 0 ? 0 : c.x0 - 4, y0 = c.y0 - 4 < 0 ? 0 : c.y0 - 4;
        int x1 = c.x1 + 4 >= w ? w - 1 : c.x1 + 4, y1 = c.y1 + 4 >= h ? h - 1 : c.y1 + 4;
        int rw = x1 - x0 + 1, rh = y1 - y0 + 1;
        uint8_t *m = calloc((size_t)rw * rh, 1), *in = calloc((size_t)rw * rh, 1);
        // its coverage: its own pixels and those merged into it, with the edges' partial ones next to them
        for (int y = 0; y < rh; y++)
            for (int x = 0; x < rw; x++) {
                int p = (y0 + y) * w + x0 + x, l = lab[p] - 1;
                bool mine = l >= 0 && (l == ci || comps[l].merged == ci);
                if (!mine) {
                    const uint8_t *px = rgba + p * 4;
                    bool next = false;
                    for (int j = -2; j <= 2 && !next; j++)  // (its soft edge: two pixels out)
                        for (int i = -2; i <= 2 && !next; i++) {
                            int xx = x0 + x + i, yy = y0 + y + j;
                            if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                            int ll = lab[yy * w + xx] - 1;
                            next = ll >= 0 && (ll == ci || comps[ll].merged == ci);
                        }
                    int mx = px[0] > px[1] ? (px[0] > px[2] ? px[0] : px[2]) : (px[1] > px[2] ? px[1] : px[2]);
                    if (next && mx < 160) m[y * rw + x] = (uint8_t)(px[3] * (255 - mx) / 255);
                } else {
                    m[y * rw + x] = rgba[p * 4 + 3];
                }
            }
        // a colored opaque pixel (a red arrow over the button) is neither the button nor around it: it stays as it is,
        // and the outside doesn't reach in across it (the pressed A's letter touches its arrow)
        uint8_t *other = calloc((size_t)rw * rh, 1);
        for (int y = 0; y < rh; y++)
            for (int x = 0; x < rw; x++) {
                const uint8_t *px = rgba + ((size_t)(y0 + y) * w + x0 + x) * 4;
                int mx = px[0] > px[1] ? (px[0] > px[2] ? px[0] : px[2]) : (px[1] > px[2] ? px[1] : px[2]);
                int mn = px[0] < px[1] ? (px[0] < px[2] ? px[0] : px[2]) : (px[1] < px[2] ? px[1] : px[2]);
                other[y * rw + x] = px[3] >= 128 && mx - mn >= 64;
            }
        // its shape with its holes (the letter): what the outside can't reach. The outside is what the region's edge
        // is like - see-through (the 1000-Fold Arms window's pictures) or the fishing bubble's white -, so a letter
        // painted on the button (the pressed A's, opaque cream) that touches its edge is still the button's
        float edge[4] = {0};
        int ne = 0;
        for (int y = 0; y < rh; y++)
            for (int x = 0; x < rw; x++)
                if ((x == 0 || y == 0 || x == rw - 1 || y == rh - 1) && m[y * rw + x] < 128) {
                    const uint8_t *px = rgba + ((size_t)(y0 + y) * w + x0 + x) * 4;
                    for (int k = 0; k < 4; k++) edge[k] += px[k];
                    ne++;
                }
        for (int k = 0; k < 4; k++) edge[k] = ne ? edge[k] / ne : 0;
#define OUTSIDE(i) (m[i] < 128 && !other[i] && outside_like(rgba + ((size_t)(y0 + (i) / rw) * w + x0 + (i) % rw) * 4, edge))
        // (the outside is filled in from pixels 3 or more away from the button and the arrows, then let grow back up to
        // them: a channel a few pixels wide doesn't carry it in - the pressed A's letter reaches the see-through
        // outline around its arrow's tip)
        uint8_t *bg = calloc((size_t)rw * rh, 1), *near = calloc((size_t)rw * rh, 1);
        for (int y = 0; y < rh; y++)
            for (int x = 0; x < rw; x++) {
                int i = y * rw + x;
                if (m[i] < 128 && !other[i]) continue;
                for (int j = -2; j <= 2; j++)
                    for (int k = -2; k <= 2; k++)
                        if (x + k >= 0 && y + j >= 0 && x + k < rw && y + j < rh) near[(y + j) * rw + x + k] = 1;
            }
        {
            int sp = 0;
            for (int y = 0; y < rh; y++)
                for (int x = 0; x < rw; x++) {
                    int i = y * rw + x;
                    if ((x == 0 || y == 0 || x == rw - 1 || y == rh - 1) && !near[i] && OUTSIDE(i)) bg[i] = 1, st[sp++] = i;
                }
            static const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
            while (sp) {
                int p = st[--sp], x = p % rw, y = p / rw;
                for (int d = 0; d < 4; d++) {
                    int xx = x + dx[d], yy = y + dy[d];
                    if (xx < 0 || yy < 0 || xx >= rw || yy >= rh) continue;
                    int qq = yy * rw + xx;
                    if (!bg[qq] && !near[qq] && OUTSIDE(qq)) bg[qq] = 1, st[sp++] = qq;
                }
            }
            for (int it = 0; it < 3; it++) {  // (back up to the button: three steps)
                memcpy(near, bg, (size_t)rw * rh);
                for (int y = 0; y < rh; y++)
                    for (int x = 0; x < rw; x++) {
                        int i = y * rw + x;
                        if (near[i] || !OUTSIDE(i)) continue;
                        for (int d = 0; d < 4 && !bg[i]; d++) {
                            int xx = x + dx[d], yy = y + dy[d];
                            if (xx >= 0 && yy >= 0 && xx < rw && yy < rh && near[yy * rw + xx]) bg[i] = 1;
                        }
                    }
            }
            for (int i = 0; i < rw * rh; i++) in[i] = !bg[i] && !other[i];
        }
        free(near);
#undef OUTSIDE
        // its colors: the button's (its solid pixels), the letter's (the holes: see-through, or the bubble's white), the
        // outside's (around it)
        float bc[4] = {0}, lc[4] = {0}, oc[4] = {0};
        int nb = 0, nl = 0, no2 = 0;
        for (int y = 0; y < rh; y++)
            for (int x = 0; x < rw; x++) {
                int i = y * rw + x;
                const uint8_t *px = rgba + ((size_t)(y0 + y) * w + x0 + x) * 4;
                if (other[i]) continue;
                if (!in[i]) {
                    if (m[i] == 0) { for (int k = 0; k < 4; k++) oc[k] += px[k]; no2++; }
                } else if (m[i] >= 250) {
                    for (int k = 0; k < 4; k++) bc[k] += px[k];
                    nb++;
                } else if (m[i] < 8) {
                    for (int k = 0; k < 4; k++) lc[k] += px[k];
                    nl++;
                }
            }
        if (!nb) { free(m), free(in), free(other), free(bg); continue; }
        for (int k = 0; k < 4; k++) bc[k] /= nb, oc[k] = no2 ? oc[k] / no2 : 0, lc[k] = nl ? lc[k] / nl : oc[k];
        // what shows where the new button isn't: the letter's color in a symbol cut out of the game's shape; around a
        // key, a mouse or four keys drawn in its place, the outside's
        const float *under = parts[q].keep && parts[q].s.sym < GS_KEY ? lc : oc;
        uint8_t *m0 = malloc((size_t)rw * rh);  // (the coverage as the game has it: its soft edge)
        memcpy(m0, m, (size_t)rw * rh);
        if (!parts[q].keep)  // (a button replaced outright - a stick by keys -: its outline's light edge too, 3 out)
            for (int y = 0; y < rh; y++)
                for (int x = 0; x < rw; x++) {
                    if (other[y * rw + x] || m0[y * rw + x]) continue;
                    bool by = false;
                    for (int j = -3; j <= 3 && !by; j++)
                        for (int k = -3; k <= 3 && !by; k++)
                            by = x + k >= 0 && y + j >= 0 && x + k < rw && y + j < rh && in[(y + j) * rw + x + k];
                    if (by) m0[y * rw + x] = 1;
                }
        for (int i = 0; i < rw * rh; i++) if (in[i] && m[i] < 128) m[i] = 255;  // (its holes filled: one shape)
        if (!glyph_art_mask(m, rw, rh, parts[q].shape, parts[q].keep, &parts[q].s, ttf)) {
            free(m), free(m0), free(in), free(other), free(bg);
            continue;
        }
        for (int y = 0; y < rh; y++)
            for (int x = 0; x < rw; x++) {
                int i = y * rw + x;
                if (other[i]) continue;
                uint8_t *px = rgba + ((size_t)(y0 + y) * w + x0 + x) * 4;
                float t = m[i] / 255.0f, base[4];
                if (in[i]) memcpy(base, under, sizeof base);
                else if (m0[i]) memcpy(base, oc, sizeof base);  // (the game's soft edge: what was around it)
                else for (int k = 0; k < 4; k++) base[k] = px[k];
                if (!in[i] && !m0[i] && t <= 0) continue;
                float ba = base[3] / 255 * (1 - t), oa = ba + bc[3] / 255 * t;
                for (int k = 0; k < 3; k++) {
                    float v = oa > 0 ? (base[k] * ba + bc[k] * bc[3] / 255 * t) / oa : base[k];
                    px[k] = (uint8_t)fminf(255, fmaxf(0, v + 0.5f));
                }
                px[3] = (uint8_t)fminf(255, fmaxf(0, oa * 255 + 0.5f));
            }
        free(other), free(bg), free(m0);
        free(m), free(in);
        drawn++;
    }
    free(lab), free(st);
    return drawn;
}

void glyph_art_mip(const uint8_t *rgba0, int w0, int h0, int lv, uint8_t *lin, int w, int h, int fmt) {
    int f = 1 << lv, pw = (w + 3) & ~3, ph = (h + 3) & ~3;  // (a level a block or a part of one: whole blocks)
    uint8_t *o = malloc((size_t)pw * ph * 4);
    if (!o) return;
    for (int y = 0; y < ph; y++)
        for (int x = 0; x < pw; x++) {
            double s[4] = {0}, n = 0;  // (a box of level 0's pixels, colors weighted by their alpha)
            for (int j = 0; j < f; j++)
                for (int i = 0; i < f; i++) {
                    int xx = x * f + i, yy = y * f + j;
                    if (xx >= w0 || yy >= h0) continue;
                    const uint8_t *p = rgba0 + ((size_t)yy * w0 + xx) * 4;
                    for (int c = 0; c < 3; c++) s[c] += p[c] * (p[3] + 1.0);
                    s[3] += p[3], n += p[3] + 1.0;
                }
            uint8_t *q = o + ((size_t)y * pw + x) * 4;
            int cnt = 0;
            for (int j = 0; j < f; j++) for (int i = 0; i < f; i++) cnt += x * f + i < w0 && y * f + j < h0;
            for (int c = 0; c < 3; c++) q[c] = (uint8_t)(n > 0 ? s[c] / n + 0.5 : 0);
            q[3] = (uint8_t)(cnt ? s[3] / cnt + 0.5 : 0);
        }
    glyph_blocks_encode(o, NULL, lin, pw, ph, fmt);
    free(o);
}

// ------------------------------------------------------------------ a _blur font's silhouette channel
// A _blur font's second channel (Origami King's nintendo_ext_003_blur: the first is the glyph as in the button font,
// the second its silhouette grown by a few pixels and softened, the letter's holes all but filled): made again for a
// glyph redrawn in the first (r0: as the game had it, r: as redrawn, g: in and out). The same shape (a symbol cut out
// of it): the game's silhouette, the faint traces of its letter filled in; another shape (a key, a stick's keys, a
// bare + as the circled one): that shape grown as much as the game's was.
void glyph_art_silhouette(const uint8_t *r0, const uint8_t *r, uint8_t *g, int w, int h, bool same) {
    uint8_t *sil = calloc((size_t)w * h, 1);
    int *st = malloc(sizeof(int) * w * h), sp = 0;
    for (int y = 0; y < h; y++)  // (r's shape, its holes filled: what the outside can't reach)
        for (int x = 0; x < w; x++)
            if ((x == 0 || y == 0 || x == w - 1 || y == h - 1) && r[y * w + x] < 128) sil[y * w + x] = 1, st[sp++] = y * w + x;
    while (sp) {
        int p = st[--sp], x = p % w, y = p / w;
        static const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
        for (int d = 0; d < 4; d++) {
            int xx = x + dx[d], yy = y + dy[d];
            if (xx >= 0 && yy >= 0 && xx < w && yy < h && !sil[yy * w + xx] && r[yy * w + xx] < 128) sil[yy * w + xx] = 1, st[sp++] = yy * w + xx;
        }
    }
    for (int i = 0; i < w * h; i++) sil[i] = !sil[i];
    if (same) {  // inside, two pixels in from its edge: solid
        for (int y = 2; y < h - 2; y++)
            for (int x = 2; x < w - 2; x++) {
                bool all = true;
                for (int j = -2; j <= 2 && all; j++)
                    for (int i = -2; i <= 2 && all; i++) all = sil[(y + j) * w + x + i];
                if (all) g[y * w + x] = 255;
            }
    } else {  // how far the game's silhouette reached past its glyph (across), then that shape grown so far
        int rx0 = w, rx1 = -1, gx0 = w, gx1 = -1;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                if (r0[y * w + x] >= 128) rx0 = x < rx0 ? x : rx0, rx1 = x > rx1 ? x : rx1;
                if (g[y * w + x] >= 128) gx0 = x < gx0 ? x : gx0, gx1 = x > gx1 ? x : gx1;
            }
        float grow = rx1 >= 0 && gx1 >= 0 ? ((gx1 - gx0) - (rx1 - rx0)) / 2.0f : 3;
        if (grow < 1) grow = 1;
        if (grow > 8) grow = 8;
        int reach = (int)grow + 2;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                float best = 1e9f;
                for (int j = -reach; j <= reach; j++)
                    for (int i = -reach; i <= reach; i++) {
                        int xx = x + i, yy = y + j;
                        if (xx < 0 || yy < 0 || xx >= w || yy >= h || !sil[yy * w + xx]) continue;
                        float d = sqrtf((float)(i * i + j * j));
                        if (d < best) best = d;
                    }
                float v = (grow + 1.0f - best) / 2.0f;  // (a soft edge two pixels wide)
                g[y * w + x] = (uint8_t)(v <= 0 ? 0 : v >= 1 ? 255 : v * 255);
            }
    }
    free(sil), free(st);
}
