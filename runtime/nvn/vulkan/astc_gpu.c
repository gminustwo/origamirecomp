// ASTC decoded by a compute shader, for GPUs without ASTC (desktop NVIDIA / AMD / Intel, the Steam Deck). The CPU
// decoder (runtime/nvn/astc.c) ran on the render thread at a texture's first use: entering a room decoded ~50 textures
// of 1024x1024 at ~10 ms each - half a second of frozen frame at a door. Here the blocks go up as they are (a quarter
// of the RGBA bytes) and one invocation per block decodes them into RGBA8 in the same transient span, which is then
// copied into the image. The shader is astc.c's astc_decode_block line by line, with its tables (astc_tables), so the
// result is the same bytes (LARECOMP_ASTC_SELFTEST=<blocks> compares the two on random blocks of every footprint at
// startup). LARECOMP_ASTC_CPU=1: the CPU decoder instead.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"
#include "shaders.h"
#define BCDEC_IMPLEMENTATION
#define BCDEC_STATIC
#include "../../../third_party/bcdec/bcdec.h"  // (LARECOMP_BC7_CHECK: the encoder's blocks decoded on the CPU)
#include "../astc.h"
#include "../maxwell/shader.h"

static const char *const astc_glsl =
    "#version 450\n"
    "layout(local_size_x = 64) in;\n"
    "layout(std430, set = 0, binding = 0) readonly buffer Blocks { uvec4 blk[]; };\n"
    "layout(std430, set = 0, binding = 1) writeonly buffer Texels { uint px[]; };\n"
    "layout(std430, set = 0, binding = 2) readonly buffer Tables { uint tab[]; };\n"
    // in: first block (16-byte units), out: first texel (4-byte units), both from the bound span's start
    "layout(push_constant) uniform Pc { uint in_off, out_off, w, h, bw, bh, srgb, bx, nblk; } pc;\n"
    "#define QB(q) int(tab[(q)])\n"
    "#define QT(q) (tab[21 + (q)] != 0u)\n"
    "#define QQ(q) (tab[42 + (q)] != 0u)\n"
    "#define WUNQ(i) tab[63 + (i)]\n"
    "#define WOFF(q) int(tab[205 + (q)])\n"
    "#define CUNQ(i) tab[217 + (i)]\n"
    "#define COFF(q) int(tab[1153 + (q)])\n"
    "uint ise[64];\n"
    "uint grid0[80], grid1[80];\n"
    "uint cv[18];\n"
    "int ps_s[8]; uint ps_r[4]; int ps_count;\n"
    "int X0, Y0, BW, BH;\n"
    // n (<= 32) bits at pos; bits past 127 read as zero
    "uint rbits(uvec4 b, int pos, int n) {\n"
    "    if (n == 0 || pos >= 128) return 0u;\n"
    "    int wi = pos >> 5, sh = pos & 31;\n"
    "    uint v = b[wi] >> sh;\n"
    "    if (sh != 0 && wi < 3) v |= b[wi + 1] << (32 - sh);\n"
    "    return n >= 32 ? v : v & ((1u << n) - 1u);\n"
    "}\n"
    "int ise_bitcount(int count, int q) {\n"
    "    int n = count * QB(q);\n"
    "    if (QT(q)) n += (8 * count + 4) / 5;\n"
    "    if (QQ(q)) n += (7 * count + 2) / 3;\n"
    "    return n;\n"
    "}\n"
    "void trits_of(uint T, out uint t[5]) {\n"
    "    uint C;\n"
    "    if (((T >> 2) & 7u) == 7u) { C = (((T >> 5) & 7u) << 2) | (T & 3u); t[4] = 2u; t[3] = 2u; }\n"
    "    else {\n"
    "        C = T & 0x1Fu;\n"
    "        if (((T >> 5) & 3u) == 3u) { t[4] = 2u; t[3] = (T >> 7) & 1u; }\n"
    "        else { t[4] = (T >> 7) & 1u; t[3] = (T >> 5) & 3u; }\n"
    "    }\n"
    "    if ((C & 3u) == 3u) {\n"
    "        t[2] = 2u; t[1] = (C >> 4) & 1u;\n"
    "        t[0] = (((C >> 3) & 1u) << 1) | (((C >> 2) & 1u) & ~(C >> 3) & 1u);\n"
    "    } else if (((C >> 2) & 3u) == 3u) {\n"
    "        t[2] = 2u; t[1] = 2u; t[0] = C & 3u;\n"
    "    } else {\n"
    "        t[2] = (C >> 4) & 1u; t[1] = (C >> 2) & 3u;\n"
    "        t[0] = (((C >> 1) & 1u) << 1) | ((C & 1u) & ~(C >> 1) & 1u);\n"
    "    }\n"
    "}\n"
    "void quints_of(uint Q, out uint q[3]) {\n"
    "    if (((Q >> 1) & 3u) == 3u && ((Q >> 5) & 3u) == 0u) {\n"
    "        uint q0 = Q & 1u;\n"
    "        q[2] = (q0 << 2) | ((((Q >> 4) & 1u) & ~q0 & 1u) << 1) | (((Q >> 3) & 1u) & ~q0 & 1u);\n"
    "        q[1] = 4u; q[0] = 4u;\n"
    "        return;\n"
    "    }\n"
    "    uint C;\n"
    "    if (((Q >> 1) & 3u) == 3u) { q[2] = 4u; C = (((Q >> 3) & 3u) << 3) | ((~(Q >> 5) & 3u) << 1) | (Q & 1u); }\n"
    "    else { q[2] = (Q >> 5) & 3u; C = Q & 0x1Fu; }\n"
    "    if ((C & 7u) == 5u) { q[1] = 4u; q[0] = (C >> 3) & 3u; }\n"
    "    else { q[1] = (C >> 3) & 3u; q[0] = C & 7u; }\n"
    "}\n"
    // count raw ISE values (trit/quint << bits | bits) from bit pos, into ise[]
    "void ise_decode(uvec4 b, int pos, int count, int q) {\n"
    "    int nb = QB(q);\n"
    "    if (QT(q)) {\n"
    "        for (int i = 0; i < count; i += 5) {\n"
    "            uint m[5] = uint[5](0u, 0u, 0u, 0u, 0u);\n"
    "            uint T = 0u;\n"
    "            int k = 0;\n"
    "            for (; k < 5 && i + k < count; k++) {\n"
    "                m[k] = rbits(b, pos, nb); pos += nb;\n"
    "                int tb = k == 2 || k == 4 ? 1 : 2, ts = k == 0 ? 0 : k == 1 ? 2 : k == 2 ? 4 : k == 3 ? 5 : 7;\n"
    "                T |= rbits(b, pos, tb) << ts; pos += tb;\n"
    "            }\n"
    "            uint t[5];\n"
    "            trits_of(T, t);\n"
    "            for (int j = 0; j < k; j++) ise[i + j] = (t[j] << nb) | m[j];\n"
    "        }\n"
    "    } else if (QQ(q)) {\n"
    "        for (int i = 0; i < count; i += 3) {\n"
    "            uint m[3] = uint[3](0u, 0u, 0u);\n"
    "            uint Q = 0u;\n"
    "            int k = 0;\n"
    "            for (; k < 3 && i + k < count; k++) {\n"
    "                m[k] = rbits(b, pos, nb); pos += nb;\n"
    "                int qb = k == 0 ? 3 : 2, qs = k == 0 ? 0 : k == 1 ? 3 : 5;\n"
    "                Q |= rbits(b, pos, qb) << qs; pos += qb;\n"
    "            }\n"
    "            uint v[3];\n"
    "            quints_of(Q, v);\n"
    "            for (int j = 0; j < k; j++) ise[i + j] = (v[j] << nb) | m[j];\n"
    "        }\n"
    "    } else {\n"
    "        for (int i = 0; i < count; i++, pos += nb) ise[i] = rbits(b, pos, nb);\n"
    "    }\n"
    "}\n"
    "bool block_mode(uint m, int bw, int bh, out int wx, out int wy, out int dual, out int quant, out int wbits) {\n"
    "    uint r = (m >> 4) & 1u, h = (m >> 9) & 1u, d = (m >> 10) & 1u, a = (m >> 5) & 3u;\n"
    "    wx = 0; wy = 0; dual = 0; quant = 0; wbits = 0;\n"
    "    if ((m & 3u) != 0u) {\n"
    "        r |= (m & 3u) << 1;\n"
    "        uint b = (m >> 7) & 3u, sel = (m >> 2) & 3u;\n"
    "        if (sel == 0u) { wx = int(b) + 4; wy = int(a) + 2; }\n"
    "        else if (sel == 1u) { wx = int(b) + 8; wy = int(a) + 2; }\n"
    "        else if (sel == 2u) { wx = int(a) + 2; wy = int(b) + 8; }\n"
    "        else {\n"
    "            b &= 1u;\n"
    "            if ((m & 0x100u) != 0u) { wx = int(b) + 2; wy = int(a) + 2; }\n"
    "            else { wx = int(a) + 2; wy = int(b) + 6; }\n"
    "        }\n"
    "    } else {\n"
    "        r |= ((m >> 2) & 3u) << 1;\n"
    "        if (((m >> 2) & 3u) == 0u) return false;\n"
    "        uint b = (m >> 9) & 3u, sel = (m >> 7) & 3u;\n"
    "        if (sel == 0u) { wx = 12; wy = int(a) + 2; }\n"
    "        else if (sel == 1u) { wx = int(a) + 2; wy = 12; }\n"
    "        else if (sel == 2u) { wx = int(a) + 6; wy = int(b) + 6; d = 0u; h = 0u; }\n"
    "        else if (a == 0u) { wx = 6; wy = 10; }\n"
    "        else if (a == 1u) { wx = 10; wy = 6; }\n"
    "        else return false;\n"
    "    }\n"
    "    int count = wx * wy * int(d + 1u);\n"
    "    dual = int(d);\n"
    "    quant = int(r) - 2 + 6 * int(h);\n"
    "    wbits = ise_bitcount(count, quant);\n"
    "    return count <= 64 && wbits >= 24 && wbits <= 96 && wx <= bw && wy <= bh;\n"
    "}\n"
    "uint hash52(uint p) {\n"
    "    p ^= p >> 15; p -= p << 17; p += p << 7; p += p << 4;\n"
    "    p ^= p >> 5;  p += p << 16; p ^= p >> 7; p ^= p >> 3;\n"
    "    p ^= p << 6;  p ^= p >> 17;\n"
    "    return p;\n"
    "}\n"
    "void part_init(int seed, int count) {\n"
    "    seed += (count - 1) * 1024;\n"
    "    uint rnum = hash52(uint(seed));\n"
    "    int s[8];\n"
    "    for (int i = 0; i < 8; i++) { int v = int((rnum >> (4 * i)) & 0xFu); s[i] = v * v; }\n"
    "    int sh1, sh2;\n"
    "    if ((seed & 1) != 0) { sh1 = (seed & 2) != 0 ? 4 : 5; sh2 = count == 3 ? 6 : 5; }\n"
    "    else { sh1 = count == 3 ? 6 : 5; sh2 = (seed & 2) != 0 ? 4 : 5; }\n"
    "    for (int i = 0; i < 8; i++) ps_s[i] = s[i] >> ((i & 1) != 0 ? sh2 : sh1);\n"
    "    ps_r[0] = rnum >> 14; ps_r[1] = rnum >> 10; ps_r[2] = rnum >> 6; ps_r[3] = rnum >> 2;\n"
    "    ps_count = count;\n"
    "}\n"
    "int part_of(int x, int y) {\n"
    "    int a = int((uint(ps_s[0] * x + ps_s[1] * y) + ps_r[0]) & 0x3Fu);\n"
    "    int b = int((uint(ps_s[2] * x + ps_s[3] * y) + ps_r[1]) & 0x3Fu);\n"
    "    int c = ps_count >= 3 ? int((uint(ps_s[4] * x + ps_s[5] * y) + ps_r[2]) & 0x3Fu) : 0;\n"
    "    int d = ps_count >= 4 ? int((uint(ps_s[6] * x + ps_s[7] * y) + ps_r[3]) & 0x3Fu) : 0;\n"
    "    if (a >= b && a >= c && a >= d) return 0;\n"
    "    if (b >= c && b >= d) return 1;\n"
    "    if (c >= d) return 2;\n"
    "    return 3;\n"
    "}\n"
    "int V(int k, int i) { return int(cv[min(k + i, 17)]); }\n"
    // endpoints of cv[k..] (8-bit); false for an HDR mode
    "bool unpack(int cem, int k, out ivec4 e0, out ivec4 e1) {\n"
    "    e0 = ivec4(0); e1 = ivec4(0);\n"
    "    if (cem == 0) { int l0 = V(k, 0), l1 = V(k, 1); e0 = ivec4(l0, l0, l0, 255); e1 = ivec4(l1, l1, l1, 255); return true; }\n"
    "    if (cem == 1) {\n"
    "        int l0 = (V(k, 0) >> 2) | (V(k, 1) & 0xC0);\n"
    "        int l1 = min(l0 + (V(k, 1) & 0x3F), 255);\n"
    "        e0 = ivec4(l0, l0, l0, 255); e1 = ivec4(l1, l1, l1, 255);\n"
    "        return true;\n"
    "    }\n"
    "    if (cem == 4) { int l0 = V(k, 0), l1 = V(k, 1); e0 = ivec4(l0, l0, l0, V(k, 2)); e1 = ivec4(l1, l1, l1, V(k, 3)); return true; }\n"
    "    if (cem == 5) {\n"
    "        int l0 = V(k, 0), l1 = V(k, 1), a0 = V(k, 2), a1 = V(k, 3);\n"
    "        l0 |= (l1 & 0x80) << 1; a0 |= (a1 & 0x80) << 1;\n"
    "        l1 &= 0x7F; a1 &= 0x7F;\n"
    "        if ((l1 & 0x40) != 0) l1 -= 0x80;\n"
    "        if ((a1 & 0x40) != 0) a1 -= 0x80;\n"
    "        l0 >>= 1; a0 >>= 1; l1 >>= 1; a1 >>= 1;\n"
    "        l1 = clamp(l1 + l0, 0, 255); a1 = clamp(a1 + a0, 0, 255);\n"
    "        e0 = ivec4(l0, l0, l0, a0); e1 = ivec4(l1, l1, l1, a1);\n"
    "        return true;\n"
    "    }\n"
    "    if (cem == 6 || cem == 10) {\n"
    "        int s = V(k, 3);\n"
    "        ivec3 v = ivec3(V(k, 0), V(k, 1), V(k, 2));\n"
    "        e1 = ivec4(v, 255); e0 = ivec4((v * s) >> 8, 255);\n"
    "        if (cem == 10) { e0.a = V(k, 4); e1.a = V(k, 5); }\n"
    "        return true;\n"
    "    }\n"
    "    if (cem == 8 || cem == 12) {\n"
    "        ivec4 a = ivec4(V(k, 0), V(k, 2), V(k, 4), cem == 12 ? V(k, 6) : 0);\n"
    "        ivec4 b = ivec4(V(k, 1), V(k, 3), V(k, 5), cem == 12 ? V(k, 7) : 0);\n"
    "        if (a.r + a.g + a.b > b.r + b.g + b.b) {\n"
    "            e0 = b; e1 = a;\n"
    "            e0.r = (e0.r + e0.b) >> 1; e0.g = (e0.g + e0.b) >> 1;\n"
    "            e1.r = (e1.r + e1.b) >> 1; e1.g = (e1.g + e1.b) >> 1;\n"
    "        } else { e0 = a; e1 = b; }\n"
    "        if (cem == 8) { e0.a = 255; e1.a = 255; }\n"
    "        return true;\n"
    "    }\n"
    "    if (cem == 9 || cem == 13) {\n"
    "        int n = cem == 13 ? 4 : 3;\n"
    "        ivec4 a = ivec4(0), b = ivec4(0);\n"
    "        for (int c = 0; c < n; c++) {\n"
    "            int base = V(k, 2 * c), delta = V(k, 2 * c + 1);\n"
    "            a[c] = (base >> 1) | (delta & 0x80);\n"
    "            b[c] = (delta >> 1) & 0x3F;\n"
    "            if ((b[c] & 0x20) != 0) b[c] -= 0x40;\n"
    "        }\n"
    "        int sum = b.r + b.g + b.b;\n"
    "        b += a;\n"
    "        if (sum < 0) {\n"
    "            e0 = b; e1 = a;\n"
    "            e0.r = (e0.r + e0.b) >> 1; e0.g = (e0.g + e0.b) >> 1;\n"
    "            e1.r = (e1.r + e1.b) >> 1; e1.g = (e1.g + e1.b) >> 1;\n"
    "        } else { e0 = a; e1 = b; }\n"
    "        e0 = clamp(e0, 0, 255); e1 = clamp(e1, 0, 255);\n"
    "        if (cem == 9) { e0.a = 255; e1.a = 255; }\n"
    "        return true;\n"
    "    }\n"
    "    return false;\n"
    "}\n"
    "void put(int x, int y, uint c) {\n"
    "    int px_x = X0 + x, px_y = Y0 + y;\n"
    "    if (px_x < int(pc.w) && px_y < int(pc.h)) px[pc.out_off + uint(px_y) * pc.w + uint(px_x)] = c;\n"
    "}\n"
    "void fill(uint c) { for (int y = 0; y < BH; y++) for (int x = 0; x < BW; x++) put(x, y, c); }\n"
    "void main() {\n"
    "    uint gid = (gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x) * 64u + gl_LocalInvocationID.x;\n"
    "    if (gid >= pc.nblk) return;\n"
    "    BW = int(pc.bw); BH = int(pc.bh);\n"
    "    X0 = int(gid % pc.bx) * BW; Y0 = int(gid / pc.bx) * BH;\n"
    "    const uint MAGENTA = 0xFFFF00FFu;\n"
    "    bool srgb = pc.srgb != 0u;\n"
    "    uvec4 B = blk[pc.in_off + gid];\n"
    "    uint mode = B.x & 0x7FFu;\n"
    "    if ((mode & 0x1FFu) == 0x1FCu) {\n"  // void extent
    "        if ((mode & 0x200u) != 0u || ((B.x >> 10) & 3u) != 3u) { fill(MAGENTA); return; }\n"
    "        uint s0 = rbits(B, 12, 13), s1 = rbits(B, 25, 13), t0 = rbits(B, 38, 13), t1 = rbits(B, 51, 13);\n"
    "        bool all1 = s0 == 0x1FFFu && s1 == 0x1FFFu && t0 == 0x1FFFu && t1 == 0x1FFFu;\n"
    "        if ((s0 >= s1 || t0 >= t1) && !all1) { fill(MAGENTA); return; }\n"
    "        fill(((B.z >> 8) & 0xFFu) | ((B.z >> 24) << 8) | (((B.w >> 8) & 0xFFu) << 16) | ((B.w >> 24) << 24));\n"
    "        return;\n"
    "    }\n"
    "    int wx, wy, dual, quant, wbits;\n"
    "    if (!block_mode(mode, BW, BH, wx, wy, dual, quant, wbits)) { fill(MAGENTA); return; }\n"
    "    int pcount = int((B.x >> 11) & 3u) + 1;\n"
    "    int wcount = wx * wy;\n"
    // weights, read backwards from the top of the block
    "    uvec4 R = uvec4(bitfieldReverse(B.w), bitfieldReverse(B.z), bitfieldReverse(B.y), bitfieldReverse(B.x));\n"
    "    ise_decode(R, 0, wcount << dual, quant);\n"
    "    if (dual != 0 && pcount == 4) { fill(MAGENTA); return; }\n"
    "    for (int i = 0; i < 80; i++) { grid0[i] = 0u; grid1[i] = 0u; }\n"
    "    int wo = WOFF(quant);\n"
    "    if (dual != 0) {\n"
    "        for (int i = 0; i < wcount; i++) { grid0[i] = WUNQ(wo + int(ise[2 * i])); grid1[i] = WUNQ(wo + int(ise[2 * i + 1])); }\n"
    "    } else {\n"
    "        for (int i = 0; i < wcount; i++) grid0[i] = WUNQ(wo + int(ise[i]));\n"
    "    }\n"
    // colour endpoint modes
    "    int cem[4] = int[4](0, 0, 0, 0);\n"
    "    int below = 128 - wbits, high = 0;\n"
    "    if (pcount == 1) {\n"
    "        cem[0] = int((B.x >> 13) & 0xFu);\n"
    "    } else {\n"
    "        high = 3 * pcount - 4;\n"
    "        below -= high;\n"
    "        uint enc = ((B.x >> 23) & 0x3Fu) | (rbits(B, below, high) << 6);\n"
    "        uint base = enc & 3u;\n"
    "        if (base == 0u) {\n"
    "            for (int i = 0; i < pcount; i++) cem[i] = int((enc >> 2) & 0xFu);\n"
    "            below += high;\n"
    "            high = 0;\n"
    "        } else {\n"
    "            base--;\n"
    "            for (int i = 0; i < pcount; i++) cem[i] = int((((enc >> (2 + i)) & 1u) + base) << 2);\n"
    "            for (int i = 0; i < pcount; i++) cem[i] |= int((enc >> (2 + pcount + 2 * i)) & 3u);\n"
    "        }\n"
    "    }\n"
    "    int ccount = 0;\n"
    "    for (int i = 0; i < pcount; i++) ccount += ((cem[i] >> 2) + 1) * 2;\n"
    "    if (ccount > 18) { fill(MAGENTA); return; }\n"
    "    int cbits = (pcount == 1 ? 111 : 99) - wbits - high - (dual != 0 ? 2 : 0);\n"
    "    if (cbits < 0) cbits = 0;\n"
    "    int cq = -1;\n"
    "    for (int q = 20; q >= 0; q--) if (ise_bitcount(ccount, q) <= cbits) { cq = q; break; }\n"
    "    if (cq < 4) { fill(MAGENTA); return; }\n"
    "    ise_decode(B, pcount == 1 ? 17 : 29, ccount, cq);\n"
    "    for (int i = 0; i < ccount; i++) cv[i] = cq != 20 ? CUNQ(COFF(cq - 4) + int(ise[i])) : ise[i];\n"
    "    int ccs = dual != 0 ? int(rbits(B, below - 2, 2)) : -1;\n"
    // endpoints, expanded to 16 bits
    "    ivec4 ep0[4], ep1[4];\n"
    "    for (int p = 0, k = 0; p < pcount; p++) {\n"
    "        ivec4 e0, e1;\n"
    "        if (!unpack(cem[p], k, e0, e1)) { e0 = ivec4(255, 0, 255, 255); e1 = e0; }\n"
    "        k += ((cem[p] >> 2) + 1) * 2;\n"
    "        if (srgb) { e0 = (e0 << 8) | 0x80; e1 = (e1 << 8) | 0x80; }\n"
    "        else { e0 *= 257; e1 *= 257; }\n"
    "        ep0[p] = e0; ep1[p] = e1;\n"
    "    }\n"
    // weight grid -> texel weights (bilinear infill), per axis
    "    int xi[12], xf[12], yi[12], yf[12];\n"
    "    for (int x = 0; x < BW; x++) {\n"
    "        int v = int(((1024u + uint(BW) / 2u) / uint(BW - 1)) * uint(x) * uint(wx - 1) + 32u) >> 6;\n"
    "        xi[x] = v >> 4; xf[x] = v & 0xF;\n"
    "    }\n"
    "    for (int y = 0; y < BH; y++) {\n"
    "        int v = int(((1024u + uint(BH) / 2u) / uint(BH - 1)) * uint(y) * uint(wy - 1) + 32u) >> 6;\n"
    "        yi[y] = (v >> 4) * wx; yf[y] = v & 0xF;\n"
    "    }\n"
    "    if (pcount > 1) part_init(int((B.x >> 13) & 0x3FFu), pcount);\n"
    "    bool small = BW * BH < 32;\n"
    "    for (int y = 0; y < BH; y++) {\n"
    "        for (int x = 0; x < BW; x++) {\n"
    "            int fs = xf[x], ft = yf[y];\n"
    "            int w11 = (fs * ft + 8) >> 4, w10 = fs - w11, w01 = ft - w11, w00 = 16 - fs - ft + w11;\n"
    "            int i0 = yi[y] + xi[x];\n"
    "            int wv0 = (int(grid0[i0]) * w00 + int(grid0[i0 + 1]) * w10 + int(grid0[i0 + wx]) * w01 +\n"
    "                       int(grid0[i0 + wx + 1]) * w11 + 8) >> 4;\n"
    "            int wv1 = 0;\n"
    "            if (dual != 0)\n"
    "                wv1 = (int(grid1[i0]) * w00 + int(grid1[i0 + 1]) * w10 + int(grid1[i0 + wx]) * w01 +\n"
    "                       int(grid1[i0 + wx + 1]) * w11 + 8) >> 4;\n"
    "            int p = pcount > 1 ? part_of(small ? x << 1 : x, small ? y << 1 : y) : 0;\n"
    "            ivec4 e0 = ep0[p], e1 = ep1[p];\n"
    "            uint c = 0u;\n"
    "            for (int ch = 0; ch < 4; ch++) {\n"
    "                int wc = ch == ccs ? wv1 : wv0;\n"
    "                c |= (uint((e0[ch] * (64 - wc) + e1[ch] * wc + 32) >> 14) & 0xFFu) << (8 * ch);\n"
    "            }\n"
    "            put(x, y, c);\n"
    "        }\n"
    "    }\n"
    "}\n";

static int state;  // 0 not tried yet, 1 ready, -1 unavailable (the CPU decoder then)
static VkPipeline pipe;
static VkPipelineLayout layout;
static VkDescriptorSetLayout set_layout;
static VkBuffer tab_buf;
static VmaAllocation tab_mem;
static VkDescriptorSet cur_set;  // the set vk_astc_gpu_bind made for the span being decoded

typedef struct { uint32_t in_off, out_off, w, h, bw, bh, srgb, bx, nblk; } Push;

bool vk_astc_gpu_ready(void) {
    if (state) return state > 0;
    state = -1;
    if (getenv("LARECOMP_ASTC_CPU")) { LOG("[astc] decoded on the CPU (LARECOMP_ASTC_CPU)\n"); return false; }
    size_t n = 0;
    uint32_t *spv = vk_glsl_to_spirv(astc_glsl, STAGE_COMPUTE, "astc_decode", &n);
    if (!spv) { LOG("[astc] compute decoder failed to compile: decoded on the CPU\n"); return false; }
    VkShaderModule m = vk_module(spv, n);
    free(spv);
    VkDescriptorSetLayoutBinding binds[3];
    for (uint32_t i = 0; i < 3; i++)
        binds[i] = (VkDescriptorSetLayoutBinding){.binding = i, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                  .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo sl = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3,
                                          .pBindings = binds};
    VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &sl, NULL, &set_layout));
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &li, NULL, &layout));
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"},
                                      .layout = layout};
    VkResult r = vkCreateComputePipelines(g_vk.dev, g_vk.pcache, 1, &ci, NULL, &pipe);
    vkDestroyShaderModule(g_vk.dev, m, NULL);
    if (r != VK_SUCCESS) { LOG("[astc] compute pipeline failed (%d): decoded on the CPU\n", r); return false; }
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = ASTC_TABLE_WORDS * 4,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                  .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &tab_buf, &tab_mem, &info));
    uint32_t tab[ASTC_TABLE_WORDS];
    astc_tables(tab);
    memcpy(info.pMappedData, tab, sizeof tab);
    vmaFlushAllocation(g_vk.vma, tab_mem, 0, VK_WHOLE_SIZE);
    state = 1;
    LOG("[astc] decoded on the GPU (compute)\n");
    return true;
}

uint64_t vk_astc_gpu_align(void) {
    uint64_t a = g_vk.props.limits.minStorageBufferOffsetAlignment;
    return a > 256 ? a : 256;
}

// The span [off, off + size) of buf: blocks and texels, addressed from its start (Push in_off / out_off)
void vk_astc_gpu_bind(VkCommandBuffer cb, VkBuffer buf, uint64_t off, uint64_t size) {
    cur_set = vk_alloc_set(set_layout);
    VkDescriptorBufferInfo span = {buf, off, size}, tabs = {tab_buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[3];
    for (uint32_t i = 0; i < 3; i++)
        w[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = cur_set, .dstBinding = i,
                                      .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                      .pBufferInfo = i == 2 ? &tabs : &span};
    vkUpdateDescriptorSets(g_vk.dev, 3, w, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &cur_set, 0, NULL);
}

// One level: bx blocks a row from byte in_off of the span (16-aligned) -> w x h RGBA8 texels from out_off (4-aligned)
void vk_astc_gpu_dispatch(VkCommandBuffer cb, uint64_t in_off, uint64_t out_off, uint32_t w, uint32_t h, uint32_t bw,
                          uint32_t bh, bool srgb) {
    uint32_t bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
    Push p = {(uint32_t)(in_off / 16), (uint32_t)(out_off / 4), w, h, bw, bh, srgb, bx, bx * by};
    vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    uint32_t groups = (p.nblk + 63) / 64, gx = groups < 32768 ? groups : 32768;  // (a dispatch's x is at most 65535)
    vkCmdDispatch(cb, gx, (groups + gx - 1) / gx, 1);
}

// The blocks copied from the span the CPU wrote (the ring in system memory) to the one the decoder works in (GPU
// scratch), before the dispatches read them
void vk_astc_gpu_stage(VkCommandBuffer cb, VkSpan from, VkSpan to, uint64_t size) {
    VkBufferCopy cp = {from.off, to.off, size};
    vkCmdCopyBuffer(cb, from.buf, to.buf, 1, &cp);
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                           .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

// After the dispatches: their texels are what the copies into the image read
void vk_astc_gpu_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                           .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

// ---- ASTC kept as BC7: the decoded texels encoded again, a quarter of their size
// The game's textures are ASTC; a GPU without it held them as RGBA8 - 4 to 16 times the ASTC bytes: 2.8 GB of Toad
// Town's 2.9 GB of textures, on a Steam Deck whose GPU shares 8 GB of system memory with everything else (issue #3).
// Where the setting says so (textures.c astc_as_bc7) a second pass encodes the decoder's texels as BC7 blocks in the
// same span, copied into a BC7 image: one invocation per 4x4 block, BC7 mode 6 (one region, RGBA endpoints of 7 bits
// + a p-bit, 16 weights) - endpoints on the block's principal axis, then two least-squares refits of them for the
// indices picked, each index the nearest of the colors the decoder makes (from the texel's place along the line, its
// neighbors tried exactly: offline, the same as trying all of them). An opaque block mode 6 fits badly (the game's
// red / green masks, whose channels change apart) tries mode 1 too: two regions in one of BC7's 64 shapes (P2 / A2:
// bcdec's tables), the shape whose regions best lie on lines (ranked from the block's sums) fitted the same way, 8
// weights. Offline on the decoded textures of the way to Toad Town (the same steps in C, decoded by bcdec): every
// texture 43 dB or better (mode 6 alone: the masks at 30-39 dB). On the Deck Toad Town's load waits ~0.45 s per step
// for it instead of ~0.2 (ranking all 64 shapes by fitting both regions: ~1.2 s); LARECOMP_BC7_MODE1=0: mode 6
// alone (~0.3 s). LARECOMP_ASTC_CHECK=<n> LARECOMP_BC7_CHECK=1: the first n ASTC levels encoded again after a present,
// decoded by bcdec, their error logged ("[astc] BC7 check").
static const char *const bc7_glsl =
    "#version 450\n"
    "layout(local_size_x = 64) in;\n"
    "layout(std430, set = 0, binding = 0) buffer Span { uint d[]; };\n"
    // in: the level's first texel, out: its first block's first word (both 4-byte units from the span's start)
    "layout(push_constant) uniform Pc { uint in_off, out_off, w, h, bx, nblk, opts; } pc;\n"
    "const int W4[16] = int[16](0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64);\n"
    "vec4 X[16];\n"
    "void quantize(vec4 e, out ivec4 q, out int pb) {\n"
    "    float best = 1e30;\n"
    "    q = ivec4(0); pb = 0;\n"
    "    for (int p = 0; p < 2; p++) {\n"
    "        ivec4 t = clamp(ivec4(floor((e - float(p)) * 0.5 + 0.5)), ivec4(0), ivec4(127));\n"
    "        vec4 dd = vec4(t * 2 + p) - e;\n"
    "        float err = dot(dd, dd);\n"
    "        if (err < best) { best = err; q = t; pb = p; }\n"
    "    }\n"
    "}\n"
    "float pick(ivec4 E0, ivec4 E1, inout int idx[16]) {\n"
    "    vec4 dv = vec4(E1 - E0);\n"
    "    float dd = dot(dv, dv), tot = 0.0;\n"
    "    for (int i = 0; i < 16; i++) {\n"
    "        int k0 = dd > 0.0 ? clamp(int(dot(X[i] - vec4(E0), dv) / dd * 15.0 + 0.5), 0, 15) : 0;\n"
    "        float best = 1e30; int bk = k0;\n"
    "        for (int k = max(k0 - 1, 0); k <= min(k0 + 1, 15); k++) {\n"
    "            vec4 e = vec4(((64 - W4[k]) * E0 + W4[k] * E1 + 32) >> 6) - X[i];\n"
    "            float err = dot(e, e);\n"
    "            if (err < best) { best = err; bk = k; }\n"
    "        }\n"
    "        idx[i] = bk; tot += best;\n"
    "    }\n"
    "    return tot;\n"
    "}\n"
    "const uint P2[64] = uint[64](0xCCCCu,0x8888u,0xEEEEu,0xECC8u,0xC880u,0xFEECu,0xFEC8u,0xEC80u,0xC800u,0xFFECu,0xFE80u,0xE800u,0xFFE8u,0xFF00u,0xFFF0u,0xF000u,0xF710u,0x008Eu,0x7100u,0x08CEu,0x008Cu,0x7310u,0x3100u,0x8CCEu,0x088Cu,0x3110u,0x6666u,0x366Cu,0x17E8u,0x0FF0u,0x718Eu,0x399Cu,0xAAAAu,0xF0F0u,0x5A5Au,0x33CCu,0x3C3Cu,0x55AAu,0x9696u,0xA55Au,0x73CEu,0x13C8u,0x324Cu,0x3BDCu,0x6996u,0xC33Cu,0x9966u,0x0660u,0x0272u,0x04E4u,0x4E40u,0x2720u,0xC936u,0x936Cu,0x39C6u,0x639Cu,0x9336u,0x9CC6u,0x817Eu,0xE718u,0xCCF0u,0x0FCCu,0x7744u,0xEE22u);\n"
    "const int A2[64] = int[64](15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8, 2, 2, 15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6, 6, 2, 6, 8, 15, 15, 2, 2, 15, 15, 15, 15, 15, 2, 2, 15);\n"
    "const int W3[8] = int[8](0, 9, 18, 27, 37, 46, 55, 64);\n"
    "struct Ends1 { ivec3 q0, q1, E0, E1; int p; };\n"
    "int q6_for(float e, int p, out int c8) {\n"
    "    int g = int(floor((e * (127.0 / 255.0) - float(p)) * 0.5 + 0.5)), best = 0;\n"
    "    float be = 1e30; c8 = 0;\n"
    "    for (int q = g - 1; q <= g + 1; q++) {\n"
    "        if (q < 0 || q > 63) continue;\n"
    "        int c7 = (q << 1) | p, v = (c7 << 1) | (c7 >> 6);\n"
    "        float dd = abs(float(v) - e);\n"
    "        if (dd < be) { be = dd; best = q; c8 = v; }\n"
    "    }\n"
    "    return best;\n"
    "}\n"
    "Ends1 quant1(vec3 e0, vec3 e1) {\n"
    "    Ends1 o; float best = 1e30;\n"
    "    for (int p = 0; p < 2; p++) {\n"
    "        Ends1 t; t.p = p; float err = 0.0;\n"
    "        for (int c = 0; c < 3; c++) {\n"
    "            int v0, v1;\n"
    "            t.q0[c] = q6_for(e0[c], p, v0); t.q1[c] = q6_for(e1[c], p, v1);\n"
    "            t.E0[c] = v0; t.E1[c] = v1;\n"
    "            float d0 = float(v0) - e0[c], d1 = float(v1) - e1[c];\n"
    "            err += d0 * d0 + d1 * d1;\n"
    "        }\n"
    "        if (err < best) { best = err; o = t; }\n"
    "    }\n"
    "    return o;\n"
    "}\n"
    "mat3 cov3(uint sel, out vec3 mean, out int n) {\n"
    "    mean = vec3(0.0); n = 0;\n"
    "    for (int i = 0; i < 16; i++) if (((sel >> uint(i)) & 1u) != 0u) { mean += X[i].rgb; n++; }\n"
    "    mean /= float(max(n, 1));\n"
    "    mat3 cv = mat3(0.0);\n"
    "    for (int i = 0; i < 16; i++) if (((sel >> uint(i)) & 1u) != 0u) { vec3 v = X[i].rgb - mean; cv += outerProduct(v, v); }\n"
    "    return cv;\n"
    "}\n"
    "float fit1(uint sel, out Ends1 o, inout int idx[16]) {\n"
    "    vec3 mean; int n;\n"
    "    mat3 cv = cov3(sel, mean, n);\n"
    "    int wide = 0;\n"
    "    for (int c = 1; c < 3; c++) if (cv[c][c] > cv[wide][wide]) wide = c;\n"
    "    vec3 ax = cv[wide];\n"
    "    for (int it = 0; it < 8; it++) { vec3 m = cv * ax; float len = dot(m, m); if (len < 1e-12) break; ax = m * inversesqrt(len); }\n"
    "    float al = dot(ax, ax);\n"
    "    ax = al < 1e-12 ? vec3(0.57735) : ax * inversesqrt(al);\n"
    "    float tmin = 1e30, tmax = -1e30;\n"
    "    for (int i = 0; i < 16; i++) if (((sel >> uint(i)) & 1u) != 0u) { float t = dot(X[i].rgb - mean, ax); tmin = min(tmin, t); tmax = max(tmax, t); }\n"
    "    vec3 e0 = clamp(mean + ax * tmin, 0.0, 255.0), e1 = clamp(mean + ax * tmax, 0.0, 255.0);\n"
    "    float besterr = 1e30; o.q0 = o.q1 = o.E0 = o.E1 = ivec3(0); o.p = 0;\n"
    "    int id[16];\n"
    "    for (int round = 0; round < 3; round++) {\n"
    "        Ends1 qe = quant1(e0, e1);\n"
    "        vec3 dv = vec3(qe.E1 - qe.E0);\n"
    "        float dd = dot(dv, dv), err = 0.0;\n"
    "        for (int i = 0; i < 16; i++) {\n"
    "            id[i] = 0;\n"
    "            if (((sel >> uint(i)) & 1u) == 0u) continue;\n"
    "            int k0 = dd > 0.0 ? clamp(int(dot(X[i].rgb - vec3(qe.E0), dv) / dd * 7.0 + 0.5), 0, 7) : 0;\n"
    "            float be = 1e30;\n"
    "            for (int k = max(k0 - 1, 0); k <= min(k0 + 1, 7); k++) {\n"
    "                vec3 e = vec3(((64 - W3[k]) * qe.E0 + W3[k] * qe.E1 + 32) >> 6) - X[i].rgb;\n"
    "                float ee = dot(e, e);\n"
    "                if (ee < be) { be = ee; id[i] = k; }\n"
    "            }\n"
    "            err += be;\n"
    "        }\n"
    "        if (err < besterr) { besterr = err; o = qe; for (int i = 0; i < 16; i++) if (((sel >> uint(i)) & 1u) != 0u) idx[i] = id[i]; }\n"
    "        if (round == 2) break;\n"
    "        float a = 0.0, b = 0.0, cc = 0.0; vec3 X0 = vec3(0.0), X1 = vec3(0.0);\n"
    "        for (int i = 0; i < 16; i++) if (((sel >> uint(i)) & 1u) != 0u) {\n"
    "            float wt = float(W3[id[i]]) / 64.0, v = 1.0 - wt;\n"
    "            a += v * v; b += v * wt; cc += wt * wt; X0 += v * X[i].rgb; X1 += wt * X[i].rgb;\n"
    "        }\n"
    "        float det = a * cc - b * b;\n"
    "        if (abs(det) < 1e-6) break;\n"
    "        e0 = clamp((cc * X0 - b * X1) / det, 0.0, 255.0); e1 = clamp((a * X1 - b * X0) / det, 0.0, 255.0);\n"
    "    }\n"
    "    return besterr;\n"
    "}\n"
    "float misfit(int n, vec3 s, vec3 q0, vec3 q1) {\n"
    "    if (n < 2) return 0.0;\n"
    "    float inv = 1.0 / float(n);\n"
    "    vec3 d = q0 - s * s * inv, o = q1 - s * s.yzx * inv;\n"
    "    mat3 cv = mat3(d.x, o.x, o.z, o.x, d.y, o.y, o.z, o.y, d.z);\n"
    "    vec3 ax = vec3(1.0); float lam = 0.0;\n"
    "    for (int it = 0; it < 4; it++) { vec3 m = cv * ax; float len = length(m); if (len < 1e-6) return 0.0; lam = len; ax = m / len; }\n"
    "    return d.x + d.y + d.z - lam;\n"
    "}\n"
    "void put(inout uvec4 o, inout int pos, uint v, int n) {\n"
    "    int wi = pos >> 5, sh = pos & 31;\n"
    "    o[wi] |= v << uint(sh);\n"
    "    if (sh + n > 32) o[wi + 1] |= v >> uint(32 - sh);\n"
    "    pos += n;\n"
    "}\n"
    "void main() {\n"
    "    uint gid = (gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x) * 64u + gl_LocalInvocationID.x;\n"
    "    if (gid >= pc.nblk) return;\n"
    "    uint bxi = gid % pc.bx, byi = gid / pc.bx;\n"
    "    vec4 mean = vec4(0.0);\n"
    "    for (int i = 0; i < 16; i++) {\n"
    "        uint xx = min(bxi * 4u + uint(i & 3), pc.w - 1u), yy = min(byi * 4u + uint(i >> 2), pc.h - 1u);\n"
    "        uint c = d[pc.in_off + yy * pc.w + xx];\n"
    "        X[i] = vec4(float(c & 255u), float((c >> 8) & 255u), float((c >> 16) & 255u), float(c >> 24));\n"
    "        mean += X[i];\n"
    "    }\n"
    "    mean *= 1.0 / 16.0;\n"
    "    mat4 cov = mat4(0.0);\n"
    "    for (int i = 0; i < 16; i++) { vec4 v = X[i] - mean; cov += outerProduct(v, v); }\n"
    "    int wide = 0;\n"
    "    for (int c = 1; c < 4; c++) if (cov[c][c] > cov[wide][wide]) wide = c;\n"
    "    vec4 ax = cov[wide];\n"
    "    for (int it = 0; it < 8; it++) {\n"
    "        vec4 n = cov * ax;\n"
    "        float len = dot(n, n);\n"
    "        if (len < 1e-12) break;\n"
    "        ax = n * inversesqrt(len);\n"
    "    }\n"
    "    float al = dot(ax, ax);\n"
    "    ax = al < 1e-12 ? vec4(0.5) : ax * inversesqrt(al);\n"
    "    float tmin = 1e30, tmax = -1e30;\n"
    "    for (int i = 0; i < 16; i++) { float t = dot(X[i] - mean, ax); tmin = min(tmin, t); tmax = max(tmax, t); }\n"
    "    vec4 e0 = clamp(mean + ax * tmin, 0.0, 255.0), e1 = clamp(mean + ax * tmax, 0.0, 255.0);\n"
    "    ivec4 q0, q1, bq0 = ivec4(0), bq1 = ivec4(0);\n"
    "    int p0, p1, bp0 = 0, bp1 = 0;\n"
    "    int idx[16], bidx[16];\n"
    "    for (int i = 0; i < 16; i++) bidx[i] = 0;\n"
    "    float besterr = 1e30;\n"
    "    for (int round = 0; round < 3; round++) {\n"
    "        quantize(e0, q0, p0);\n"
    "        quantize(e1, q1, p1);\n"
    "        float err = pick(q0 * 2 + p0, q1 * 2 + p1, idx);\n"
    "        if (err < besterr) { besterr = err; bq0 = q0; bq1 = q1; bp0 = p0; bp1 = p1; bidx = idx; }\n"
    "        if (round == 2) break;\n"
    "        float a = 0.0, b = 0.0, cc = 0.0;\n"
    "        vec4 X0 = vec4(0.0), X1 = vec4(0.0);\n"
    "        for (int i = 0; i < 16; i++) {\n"
    "            float wt = float(W4[idx[i]]) / 64.0, v = 1.0 - wt;\n"
    "            a += v * v; b += v * wt; cc += wt * wt;\n"
    "            X0 += v * X[i]; X1 += wt * X[i];\n"
    "        }\n"
    "        float det = a * cc - b * b;\n"
    "        if (abs(det) < 1e-6) break;\n"
    "        e0 = clamp((cc * X0 - b * X1) / det, 0.0, 255.0);\n"
    "        e1 = clamp((a * X1 - b * X0) / det, 0.0, 255.0);\n"
    "    }\n"
    "    if ((bidx[0] & 8) != 0) {\n"  // texel 0's index has an implied 0 top bit: endpoints swapped, indices inverted
    "        ivec4 t = bq0; bq0 = bq1; bq1 = t;\n"
    "        int tp = bp0; bp0 = bp1; bp1 = tp;\n"
    "        for (int i = 0; i < 16; i++) bidx[i] = 15 - bidx[i];\n"
    "    }\n"
    "    uvec4 o = uvec4(0u);\n"
    "    int pos = 0;\n"
    "    put(o, pos, 64u, 7);\n"  // mode 6
    "    for (int c = 0; c < 4; c++) { put(o, pos, uint(bq0[c]), 7); put(o, pos, uint(bq1[c]), 7); }\n"
    "    put(o, pos, uint(bp0), 1);\n"
    "    put(o, pos, uint(bp1), 1);\n"
    "    put(o, pos, uint(bidx[0]), 3);\n"
    "    for (int i = 1; i < 16; i++) put(o, pos, uint(bidx[i]), 4);\n"
    "    bool opaque = true;\n"
    "    for (int i = 0; i < 16; i++) opaque = opaque && X[i].a == 255.0;\n"
    "    if (opaque && besterr > 128.0 && (pc.opts & 1u) != 0u) {\n"
    "        vec3 ts = vec3(0.0), tq0 = vec3(0.0), tq1 = vec3(0.0);\n"
    "        for (int i = 0; i < 16; i++) { vec3 v = X[i].rgb; ts += v; tq0 += v * v; tq1 += v * v.yzx; }\n"
    "        int top = 0; float tm = 1e30;\n"
    "        for (int sh = 0; sh < 64; sh++) {\n"
    "            vec3 s1 = vec3(0.0), a1 = vec3(0.0), b1q = vec3(0.0); int n1 = 0;\n"
    "            for (int i = 0; i < 16; i++) if (((P2[sh] >> uint(i)) & 1u) != 0u) { vec3 v = X[i].rgb; s1 += v; a1 += v * v; b1q += v * v.yzx; n1++; }\n"
    "            float m = misfit(16 - n1, ts - s1, tq0 - a1, tq1 - b1q) + misfit(n1, s1, a1, b1q);\n"
    "            if (m < tm) { tm = m; top = sh; }\n"
    "        }\n"
    "        float b1 = besterr;\n"
    "        {\n"
    "            int sh = top;\n"
    "            Ends1 r0, r1; int ix[16];\n"
    "            for (int i = 0; i < 16; i++) ix[i] = 0;\n"
    "            float err = fit1(~P2[sh] & 0xFFFFu, r0, ix) + fit1(P2[sh], r1, ix);\n"
    "            if (err < b1) {\n"
    "            b1 = err;\n"
    "            if ((ix[0] & 4) != 0) {\n"
    "                ivec3 t = r0.q0; r0.q0 = r0.q1; r0.q1 = t;\n"
    "                for (int i = 0; i < 16; i++) if (((P2[sh] >> uint(i)) & 1u) == 0u) ix[i] = 7 - ix[i];\n"
    "            }\n"
    "            if ((ix[A2[sh]] & 4) != 0) {\n"
    "                ivec3 t = r1.q0; r1.q0 = r1.q1; r1.q1 = t;\n"
    "                for (int i = 0; i < 16; i++) if (((P2[sh] >> uint(i)) & 1u) != 0u) ix[i] = 7 - ix[i];\n"
    "            }\n"
    "            o = uvec4(0u); pos = 0;\n"
    "            put(o, pos, 2u, 2);\n"
    "            put(o, pos, uint(sh), 6);\n"
    "            for (int c = 0; c < 3; c++) {\n"
    "                put(o, pos, uint(r0.q0[c]), 6); put(o, pos, uint(r0.q1[c]), 6);\n"
    "                put(o, pos, uint(r1.q0[c]), 6); put(o, pos, uint(r1.q1[c]), 6);\n"
    "            }\n"
    "            put(o, pos, uint(r0.p), 1); put(o, pos, uint(r1.p), 1);\n"
    "            for (int i = 0; i < 16; i++) put(o, pos, uint(ix[i]), (i == 0 || i == A2[sh]) ? 2 : 3);\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    uint at = pc.out_off + gid * 4u;\n"
    "    d[at] = o.x; d[at + 1u] = o.y; d[at + 2u] = o.z; d[at + 3u] = o.w;\n"
    "}\n";

static int bc7_state;  // 0 not tried yet, 1 ready, -1 unavailable (RGBA8 then)
static VkPipeline bc7_pipe;
static VkPipelineLayout bc7_layout;
static VkDescriptorSetLayout bc7_set_layout;
typedef struct { uint32_t in_off, out_off, w, h, bx, nblk, opts; } Bc7Push;  // opts: 1 mode 1 tried

bool vk_bc7_gpu_ready(void) {
    if (bc7_state) return bc7_state > 0;
    bc7_state = -1;
    if (!vk_astc_gpu_ready()) return false;  // (the texels it encodes come from the compute decoder)
    size_t n = 0;
    uint32_t *spv = vk_glsl_to_spirv(bc7_glsl, STAGE_COMPUTE, "bc7_encode", &n);
    if (!spv) { LOG("[astc] BC7 encoder failed to compile: ASTC textures stay RGBA8\n"); return false; }
    VkShaderModule m = vk_module(spv, n);
    free(spv);
    VkDescriptorSetLayoutBinding bind = {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                         .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo sl = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1,
                                          .pBindings = &bind};
    VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &sl, NULL, &bc7_set_layout));
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Bc7Push)};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &bc7_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &li, NULL, &bc7_layout));
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"},
                                      .layout = bc7_layout};
    VkResult r = vkCreateComputePipelines(g_vk.dev, g_vk.pcache, 1, &ci, NULL, &bc7_pipe);
    vkDestroyShaderModule(g_vk.dev, m, NULL);
    if (r != VK_SUCCESS) { LOG("[astc] BC7 encoder pipeline failed (%d): ASTC textures stay RGBA8\n", r); return false; }
    bc7_state = 1;
    LOG("[astc] ASTC textures kept as BC7 (encoded on the GPU after decoding: a quarter of RGBA8's memory)\n");
    return true;
}

// The decoder's texels (its writes done first) -> the encoder, which reads them from the same span [off, off + size)
void vk_bc7_gpu_bind(VkCommandBuffer cb, VkBuffer buf, uint64_t off, uint64_t size) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
    VkDescriptorSet set = vk_alloc_set(bc7_set_layout);
    VkDescriptorBufferInfo span = {buf, off, size};
    VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
                              .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &span};
    vkUpdateDescriptorSets(g_vk.dev, 1, &w, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, bc7_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, bc7_layout, 0, 1, &set, 0, NULL);
}

// One level: w x h RGBA8 texels from byte in_off of the span (4-aligned) -> its BC7 blocks, a row of (w + 3) / 4,
// from byte out_off (16-aligned)
void vk_bc7_gpu_dispatch(VkCommandBuffer cb, uint64_t in_off, uint64_t out_off, uint32_t w, uint32_t h) {
    uint32_t bx = (w + 3) / 4, by = (h + 3) / 4;
    static int mode1 = -1;  // (test) LARECOMP_BC7_MODE1=0: mode 6 alone
    if (mode1 < 0) mode1 = !getenv("LARECOMP_BC7_MODE1") || atoi(getenv("LARECOMP_BC7_MODE1")) != 0;
    Bc7Push p = {(uint32_t)(in_off / 4), (uint32_t)(out_off / 4), w, h, bx, bx * by, mode1 ? 1u : 0u};
    vkCmdPushConstants(cb, bc7_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    uint32_t groups = (p.nblk + 63) / 64, gx = groups < 32768 ? groups : 32768;
    vkCmdDispatch(cb, gx, (groups + gx - 1) / gx, 1);
}

// (test) Blocks decoded by both decoders, at once (a submission and a wait: outside the frame's recording): how
// many texels differ, the first few logged
static uint64_t compare_decoders(const uint8_t *blocks, uint32_t w, uint32_t h, uint32_t bw, uint32_t bh, bool srgb,
                                 const char *what) {
    uint32_t bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
    uint64_t in_sz = (uint64_t)bx * by * 16, out_sz = (uint64_t)w * h * 4;
    uint8_t *cpu = malloc(out_sz), *gpu = malloc(out_sz);
    astc_decode_ldr(blocks, w, h, bw, bh, srgb, cpu);
    // (LARECOMP_BC7_CHECK=1) the GPU's texels encoded as BC7 too, behind them, decoded back by bcdec below
    static int bc7chk = -1;
    if (bc7chk < 0) bc7chk = getenv("LARECOMP_BC7_CHECK") && vk_bc7_gpu_ready();
    uint32_t cbx = (w + 3) / 4, cby = (h + 3) / 4;
    uint64_t bc_sz = bc7chk ? (uint64_t)cbx * cby * 16 : 0, out_al = (out_sz + 15) & ~15ull;
    VkCommandBuffer cb = vk_upload_cmd();
    VkSpan s = vk_transient(in_sz + out_al + bc_sz, vk_astc_gpu_align());
    memcpy(s.ptr, blocks, in_sz);
    vk_astc_gpu_bind(cb, s.buf, s.off, in_sz + out_al + bc_sz);
    vk_astc_gpu_dispatch(cb, 0, in_sz, w, h, bw, bh, srgb);
    if (bc7chk) {
        vk_bc7_gpu_bind(cb, s.buf, s.off, in_sz + out_al + bc_sz);
        vk_bc7_gpu_dispatch(cb, in_sz, in_sz + out_al, w, h);
    }
    uint64_t seq = vk_pending_seq();
    vk_submit_extra(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE);
    vk_wait_seq(seq);
    memcpy(gpu, (uint8_t *)s.ptr + in_sz, out_sz);
    uint64_t bad = 0;
    for (uint64_t i = 0; i < out_sz / 4; i++) {
        if (!memcmp(cpu + 4 * i, gpu + 4 * i, 4) || bad++ >= 4) continue;
        uint32_t x = (uint32_t)(i % w), y = (uint32_t)(i / w), blk = y / bh * bx + x / bw;
        const uint8_t *b = blocks + 16 * blk;
        LOG("[astc] %s %ux%u%s block %u texel %u,%u: cpu %02x%02x%02x%02x gpu %02x%02x%02x%02x (block "
            "%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x)\n", what, bw, bh, srgb ? " srgb" : "", blk,
            x % bw, y % bh, cpu[4 * i], cpu[4 * i + 1], cpu[4 * i + 2], cpu[4 * i + 3], gpu[4 * i], gpu[4 * i + 1],
            gpu[4 * i + 2], gpu[4 * i + 3], b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11],
            b[12], b[13], b[14], b[15]);
    }
    if (bc7chk) {  // BC7 against the texels it encodes: error, blocks far off, how many took mode 1
        const uint8_t *bc = (const uint8_t *)s.ptr + in_sz + out_al;
        double se = 0, worst = 0;
        uint64_t far = 0, m1 = 0;
        for (uint32_t by_ = 0; by_ < cby; by_++)
            for (uint32_t bx_ = 0; bx_ < cbx; bx_++) {
                const uint8_t *blk = bc + ((uint64_t)by_ * cbx + bx_) * 16;
                uint8_t d[16 * 4];
                bcdec_bc7(blk, d, 16);
                m1 += (blk[0] & 3) == 2;
                double bse = 0;
                int n = 0;
                for (int i = 0; i < 16; i++) {
                    uint32_t x = bx_ * 4 + (i & 3), y = by_ * 4 + (i >> 2);
                    if (x >= w || y >= h) continue;
                    for (int c = 0; c < 4; c++) {
                        double e = (double)d[i * 4 + c] - gpu[((uint64_t)y * w + x) * 4 + c];
                        bse += e * e;
                    }
                    n++;
                }
                se += bse;
                double r = n ? sqrt(bse / (n * 4)) : 0;
                if (r > worst) worst = r;
                far += r > 24;
            }
        double mse = se / ((double)w * h * 4);
        LOG("[astc] BC7 check %ux%u: %.1f dB, worst block %.1f levels off, %llu of %llu blocks over 24, %llu mode 1\n", w,
            h, mse > 0 ? 10 * log10(255.0 * 255.0 / mse) : 99.0, worst, (unsigned long long)far,
            (unsigned long long)cbx * cby, (unsigned long long)m1);
    }
    free(cpu), free(gpu);
    return bad;
}

// (test) LARECOMP_ASTC_CHECK=<n>: the first n ASTC levels the game uploads are kept (textures.c) and decoded again by
// both decoders after a present - the game's own textures, as against the selftest's random blocks
typedef struct Check { uint8_t *blocks; uint32_t w, h, bw, bh; bool srgb; struct Check *next; } Check;
static Check *checks;
static long check_left = -1;
void vk_astc_gpu_check_note(const uint8_t *blocks, uint32_t w, uint32_t h, uint32_t bw, uint32_t bh, bool srgb) {
    if (check_left < 0) check_left = getenv("LARECOMP_ASTC_CHECK") ? atol(getenv("LARECOMP_ASTC_CHECK")) : 0;
    if (check_left <= 0) return;
    check_left--;
    Check *c = malloc(sizeof *c);
    uint64_t n = (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * 16;
    c->blocks = malloc(n);
    memcpy(c->blocks, blocks, n);
    c->w = w, c->h = h, c->bw = bw, c->bh = bh, c->srgb = srgb, c->next = checks;
    checks = c;
}
void vk_astc_gpu_check_run(void) {  // (device.c, after a present)
    static uint64_t levels, texels, bad;
    if (!checks) return;
    while (checks) {
        Check *c = checks;
        checks = c->next;
        bad += compare_decoders(c->blocks, c->w, c->h, c->bw, c->bh, c->srgb, "check");
        levels++, texels += (uint64_t)c->w * c->h;
        free(c->blocks), free(c);
    }
    LOG("[astc] check: %llu levels of the game's textures, %llu of %llu texels differ\n", (unsigned long long)levels,
        (unsigned long long)bad, (unsigned long long)texels);
}

// (test) LARECOMP_ASTC_SELFTEST=<blocks>: that many random blocks of every 2D footprint, linear and sRGB, decoded by
// both decoders; the differences are logged ("[astc] selftest")
void vk_astc_gpu_selftest(void) {
    const char *e = getenv("LARECOMP_ASTC_SELFTEST");
    if (!e || !vk_astc_gpu_ready()) return;
    uint32_t nblk = (uint32_t)atoi(e);
    if (nblk < 64) nblk = 64;
    static const uint8_t fp[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6}, {8, 8}, {10, 5}, {10, 6},
                                      {10, 8}, {10, 10}, {12, 10}, {12, 12}};
    uint64_t rng = 0x9E3779B97F4A7C15ull;
    uint64_t total = 0, bad_texels = 0;
    for (int f = 0; f < 14; f++) {
        for (int srgb = 0; srgb < 2; srgb++) {
            uint32_t bw = fp[f][0], bh = fp[f][1], bx = 256, by = (nblk + bx - 1) / bx, w = bx * bw, h = by * bh;
            uint64_t in_sz = (uint64_t)bx * by * 16;
            uint8_t *blocks = malloc(in_sz);
            for (uint64_t i = 0; i < in_sz; i += 8) {  // xorshift64*; every 4th block a void extent's shape
                rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
                uint64_t v = rng * 0x2545F4914F6CDD1Dull;
                memcpy(blocks + i, &v, 8);
            }
            for (uint64_t i = 0; i < in_sz; i += 64) blocks[i] = 0xFC, blocks[i + 1] = (uint8_t)(blocks[i + 1] | 0xD);
            uint32_t legal = 0;  // (blocks that aren't error blocks: what the comparison is worth)
            for (uint32_t i = 0; i < bx * by; i++) {
                uint8_t tmp[12 * 12 * 4];
                legal += astc_decode_block(blocks + 16 * i, bw, bh, srgb, tmp);
            }
            uint64_t bad = compare_decoders(blocks, w, h, bw, bh, srgb, "selftest");
            LOG("[astc] selftest %ux%u%s: %u blocks (%u legal), %llu of %llu texels differ\n", bw, bh, srgb ? " srgb" : "",
                bx * by, legal, (unsigned long long)bad, (unsigned long long)w * h);
            total += (uint64_t)w * h, bad_texels += bad;
            free(blocks);
        }
    }
    LOG("[astc] selftest: %llu of %llu texels differ\n", (unsigned long long)bad_texels, (unsigned long long)total);
}
