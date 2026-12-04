// Pictures from the player's own game files (game_art.h). A TTYD UI file (ui/*.bfres.zst) is one zstd frame; the
// .bfres inside holds a BNTX (Nintendo's texture container: an "NX  " header with an array of BRTI texture infos and
// the texture data). Each texture is block-linear (tegra.c) and mostly BC-compressed (bcdec).
#include "game_art.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvn/tegra.h"
#include "../third_party/zstd/zstd.h"

#define BCDEC_IMPLEMENTATION
#define BCDEC_STATIC
#include "../third_party/bcdec/bcdec.h"

#define LOG(...) fprintf(stderr, __VA_ARGS__)

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

static uint8_t *read_file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = len > 0 && len < (256l << 20) ? malloc((size_t)len) : NULL;
    if (d && fread(d, 1, (size_t)len, f) != (size_t)len) free(d), d = NULL;
    fclose(f);
    *n = d ? (size_t)len : 0;
    return d;
}

static uint8_t *unzstd(const uint8_t *src, size_t n, size_t *out_n) {
    unsigned long long size = ZSTD_getFrameContentSize(src, n);
    *out_n = 0;
    if (size == ZSTD_CONTENTSIZE_UNKNOWN || size == ZSTD_CONTENTSIZE_ERROR || size == 0 || size > (256ull << 20))
        return NULL;
    uint8_t *d = malloc((size_t)size);
    size_t got = d ? ZSTD_decompress(d, (size_t)size, src, n) : 0;
    if (!d || ZSTD_isError(got) || got != size) { free(d); return NULL; }
    *out_n = (size_t)size;
    return d;
}

// The BRTI of the texture `name` in the BNTX at d[p..] (NULL if not there). BNTX: "NX  " at +0x20 with the texture
// count (+0x24) and the offset of the BRTI offsets (+0x28); a BRTI's name is a length-prefixed string at the BNTX
// offset +0x60, its level offsets an array at the offset +0x70.
static const uint8_t *find_texture(const uint8_t *d, size_t n, size_t p, const char *name) {
    if (p + 0x40 > n || memcmp(d + p + 0x20, "NX  ", 4)) return NULL;
    uint32_t count = rd32(d + p + 0x24);
    uint64_t arr = rd64(d + p + 0x28);
    size_t len = strlen(name);
    for (uint32_t i = 0; i < count && i < 4096; i++) {
        if (p + arr + 8 * i + 8 > n) break;
        uint64_t ti = p + rd64(d + p + arr + 8 * i);
        if (ti + 0x78 > n || memcmp(d + ti, "BRTI", 4)) continue;
        uint64_t no = p + rd64(d + ti + 0x60);
        if (no + 2 > n) continue;
        if (rd16(d + no) == len && no + 2 + len <= n && !memcmp(d + no + 2, name, len)) return d + ti;
    }
    return NULL;
}

// The offset of the embedded file `file` of a .bfres (its external files: the array of {offset, size} at the header's
// +0xB8, their names in the dictionary at +0xC0 - entry k + 1 names element k; Origami King's layouts keep one BNTX
// per language there, TitleLogo.en-US.bntx and the like). 0: not there.
static size_t embedded_file(const uint8_t *d, size_t n, const char *file) {
    if (n < 0xC8 || memcmp(d, "FRES", 4)) return 0;
    uint64_t arr = rd64(d + 0xB8), dic = rd64(d + 0xC0);
    if (!arr || !dic || dic + 8 > n) return 0;
    uint32_t count = rd32(d + dic + 4);
    size_t len = strlen(file);
    for (uint32_t k = 1; k <= count && k < 256; k++) {
        uint64_t e = dic + 8 + 16 * (uint64_t)k;
        if (e + 16 > n) break;
        uint64_t no = rd64(d + e + 8);
        if (no + 2 > n || rd16(d + no) != len || no + 2 + len > n || memcmp(d + no + 2, file, len)) continue;
        uint64_t el = arr + 16 * (uint64_t)(k - 1);
        if (el + 16 > n) return 0;
        uint64_t off = rd64(d + el);
        return off < n ? (size_t)off : 0;
    }
    return 0;
}

bool game_art_load(const char *path, const char *name, GameArt *out) {
    memset(out, 0, sizeof *out);
    size_t zn = 0, n = 0;
    uint8_t *z = read_file(path, &zn), *d = z ? unzstd(z, zn, &n) : NULL;
    free(z);
    if (!d) { LOG("[art] can't read %s\n", path); return false; }
    const uint8_t *ti = NULL;
    size_t bntx = 0, from = 0;
    char file[128];
    const char *slash = strchr(name, '/');
    if (slash && (size_t)(slash - name) < sizeof file) {  // "<embedded file>/<texture>": the texture in that file
        memcpy(file, name, (size_t)(slash - name));
        file[slash - name] = 0;
        name = slash + 1;
        if (!(from = embedded_file(d, n, file))) LOG("[art] no embedded %s in %s: the first %s\n", file, path, name);
    }
    for (size_t p = from; !ti && p + 4 <= n; p++) {
        const uint8_t *m = memchr(d + p, 'B', n - p);
        if (!m) break;
        p = (size_t)(m - d);
        if (p + 4 <= n && !memcmp(m, "BNTX", 4) && (ti = find_texture(d, n, p, name))) bntx = p;
    }
    if (!ti) { LOG("[art] no texture %s in %s\n", name, path); free(d); return false; }
    uint32_t fmt = rd32(ti + 0x1C) >> 8, w = rd32(ti + 0x24), h = rd32(ti + 0x28), bh = rd32(ti + 0x34) & 7;
    uint32_t size = rd32(ti + 0x50), comp = rd32(ti + 0x58);
    uint64_t data = bntx + rd64(d + bntx + rd64(ti + 0x70));
    // 0x0B RGBA8, 0x1A BC1, 0x1C BC3, 0x1D BC4, 0x1E BC5 (the format's upper byte; the lower one is unorm / srgb)
    uint32_t bpb = fmt == 0x0B ? 4 : fmt == 0x1A || fmt == 0x1D ? 8 : fmt == 0x1C || fmt == 0x1E ? 16 : 0;
    bool bc = fmt != 0x0B;
    uint32_t wb = bc ? (w + 3) / 4 : w, hb = bc ? (h + 3) / 4 : h;
    if (!bpb || !w || !h || w > 8192 || h > 8192 || data + size > n) {
        LOG("[art] %s: format %x (%ux%u) isn't read\n", name, fmt, w, h);
        free(d);
        return false;
    }
    // (the data padded to whole blocks of GOBs: deswizzle from a copy that size, so a short last block reads zeros)
    uint32_t gob_rows = 8u << bh;
    size_t need = (size_t)((wb * bpb + 63) / 64) * 512 * (1u << bh) * ((hb + gob_rows - 1) / gob_rows);
    uint8_t *sw = calloc(1, need > size ? need : size), *lin = malloc((size_t)wb * hb * bpb);
    uint8_t *px = malloc((size_t)wb * 4 * hb * 4 * 4);
    if (!sw || !lin || !px) { free(sw), free(lin), free(px), free(d); return false; }
    memcpy(sw, d + data, size);
    tegra_deswizzle(sw, lin, wb, hb, 1, bpb, bh, 0);
    out->lin_hash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < (size_t)wb * hb * bpb; i++) out->lin_hash = (out->lin_hash ^ lin[i]) * 0x100000001b3ull;
    out->format = rd32(ti + 0x1C), out->levels = rd16(ti + 0x16);
    uint32_t pw = bc ? wb * 4 : w;  // (decoded rows: whole blocks wide)
    for (uint32_t by = 0; by < hb; by++)
        for (uint32_t bx = 0; bx < wb; bx++) {
            const uint8_t *b = lin + ((size_t)by * wb + bx) * bpb;
            uint8_t *o = px + ((size_t)by * (bc ? 4 : 1) * pw + bx * (bc ? 4 : 1)) * 4;
            if (fmt == 0x0B) { memcpy(o, b, 4); continue; }
            if (fmt == 0x1A) bcdec_bc1(b, o, (int)pw * 4);
            else if (fmt == 0x1C) bcdec_bc3(b, o, (int)pw * 4);
            else {  // BC4 / BC5: one or two channels, spread into RGBA (R, G; B 0, A 1)
                uint8_t ch[2][16];
                bcdec_bc4(b, ch[0], 4);
                if (fmt == 0x1E) bcdec_bc4(b + 8, ch[1], 4);
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++) {
                        uint8_t *q = o + ((size_t)y * pw + x) * 4;
                        q[0] = ch[0][y * 4 + x], q[1] = fmt == 0x1E ? ch[1][y * 4 + x] : 0, q[2] = 0, q[3] = 255;
                    }
            }
        }
    // the texture's channel mapping (one byte each for R G B A: 0 zero, 1 one, 2-5 the R G B A decoded)
    out->rgba = malloc((size_t)w * h * 4);
    if (!out->rgba) { free(sw), free(lin), free(px), free(d); return false; }
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *s = px + ((size_t)y * pw + x) * 4;
            uint8_t *o = out->rgba + ((size_t)y * w + x) * 4;
            for (int c = 0; c < 4; c++) {
                uint32_t sel = comp >> (8 * c) & 0xFF;
                o[c] = sel == 0 ? 0 : sel == 1 ? 255 : sel <= 5 ? s[sel - 2] : 255;
            }
        }
    out->w = (int)w, out->h = (int)h;
    free(sw), free(lin), free(px), free(d);
    return true;
}

void game_art_free(GameArt *a) {
    free(a->rgba);
    a->rgba = NULL;
    a->w = a->h = 0;
}
