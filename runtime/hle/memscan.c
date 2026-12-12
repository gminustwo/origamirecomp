// (test) Searches of the game's memory, to find where it keeps something - Mario's HP and coins for the Cheats tab, a
// frame counter - before its code is known: LARECOMP_MEMSCAN="<frame>:<kind>:<arg>,..." runs each search when that
// many frames have been presented (game.c game_pace_present calls memscan_frame) and logs [scan] lines. Commands can
// also be written to ./scan-now.txt while the game runs, the frame being how many frames from then (0: at once).
//   u32:<n> / u16:<n> (decimal)   every aligned 32 / 16-bit word holding n, with the 64 bytes around the first hits
//   ptr:<hex address>             the 64-bit words in main's data and bss pointing within 0x8000 below .. 0x100 above it
//                                 (a global the game reaches it through)
//   near:<a>/<b>[/<c>]            32-bit a with b (and c) within 0x200 bytes: a record of known values
//   dump:<hex address>            the 256 bytes there
//   poke:<hex address>=<n>        writes the 32-bit n there (to see what a value does)
//   pdump:<hex global>[+<off>]    the 256 bytes at the pointer a global holds (plus off)
//   pwatch:<global>+<off>/<len>   the functions touching those bytes from then on ([watch] lines)
//   cnt:snap / find / keep / reset  frame-counted timers: words growing a fixed amount a frame, then which reset
//   mv:snap / find / same / still  positions: floats moving steadily while walking, then staying
//   trace:<hex>[/<hex>...]        logs the floats there (up to 8) every frame from then on ([trace] lines)
//   pokef:<hex address>=<float>   writes a float there
//   mvset:<x>/<y>/<z>/<y now>     the positions mv found (whose y is y now) set to x, y, z: a teleport
//   nar:<n> / nar8:<n>            narrowing: the first time every aligned 32-bit word (byte) of the heap holding n,
//                                 after that those of them holding n now (a count shown on screen, as it changes)
//   watch:<hex address>/<hex len> the functions touching those bytes from then on ([watch] lines)
//   narw:[<first>/]<n>            the same for n words nar left (up to 32), from the first-th
// Windows only (VirtualQuery for the committed parts of the guest window); never in a player's run.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "../hle.h"
#include "../rt.h"

#ifdef _WIN32
#include <windows.h>

static void dump(uint64_t a, unsigned n) {
    for (unsigned o = 0; o < n; o += 32) {
        char line[200];
        int l = snprintf(line, sizeof line, "[scan]   %llx:", (unsigned long long)(a + o));
        for (unsigned i = 0; i < 32; i += 4)
            l += snprintf(line + l, sizeof line - l, " %08x", *(const uint32_t *)(uintptr_t)(a + o + i));
        LOG("%s\n", line);
    }
}

static bool readable(uint64_t a, uint64_t *end) {
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi)) { *end = a + 0x10000; return false; }
    *end = (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
    DWORD p = mi.Protect & 0xff;
    return mi.State == MEM_COMMIT && !(mi.Protect & PAGE_GUARD) && p != PAGE_NOACCESS && p != 0;
}

static void scan_value(int bytes, uint32_t v) {
    int hits = 0;
    uint64_t total = 0;
    for (uint64_t a = GUEST_LO; a < GUEST_HI;) {
        uint64_t end;
        bool ok = readable(a, &end);
        if (end > GUEST_HI) end = GUEST_HI;
        if (ok) {
            total += end - a;
            for (uint64_t p = a; p + bytes <= end; p += bytes) {
                uint32_t w = bytes == 4 ? *(const uint32_t *)(uintptr_t)p : *(const uint16_t *)(uintptr_t)p;
                if (w != v) continue;
                if (hits < 64) LOG("[scan] u%d %u at %llx\n", bytes * 8, v, (unsigned long long)p);
                if (hits < 6) dump(p & ~0x1full, 64);
                hits++;
            }
        }
        a = end;
    }
    LOG("[scan] u%d %u: %d places in %llu MB\n", bytes * 8, v, hits, (unsigned long long)(total >> 20));
}

// near:<a>/<b>/<c>: 32-bit words holding a with b and c (if given) within 0x200 bytes either side - a record of
// several known values (coins with HP and max HP)
static void scan_near(const char *arg) {
    uint32_t v[3] = {0};
    int nv = sscanf(arg, "%u/%u/%u", &v[0], &v[1], &v[2]);
    if (nv < 2) return;
    int hits = 0;
    for (uint64_t a = GUEST_LO; a < GUEST_HI;) {
        uint64_t end;
        bool ok = readable(a, &end);
        if (end > GUEST_HI) end = GUEST_HI;
        for (uint64_t p = a; ok && p + 4 <= end; p += 4) {
            if (*(const uint32_t *)(uintptr_t)p != v[0]) continue;
            uint64_t lo = p >= a + 0x200 ? p - 0x200 : a, hi = p + 0x200 + 4 <= end ? p + 0x200 : end - 4;
            bool got[3] = {true, false, nv < 3};
            for (uint64_t q = lo; q <= hi; q += 4)
                for (int k = 1; k < nv; k++)
                    if (*(const uint32_t *)(uintptr_t)q == v[k]) got[k] = true;
            if (!got[1] || !got[2]) continue;
            if (p >= 0x723f000000ull && p < 0x7240000000ull) continue; // the main thread's stack: copies in flight
            if (hits++ < 12) {
                LOG("[scan] near: %u at %llx with the others\n", v[0], (unsigned long long)p);
                dump(((p > 0x100 ? p - 0x100 : p) & ~0x1full), 0x220);
            }
        }
        a = end;
    }
    LOG("[scan] near %s: %d places\n", arg, hits);
}

// ptreq:<hex address>: the 64-bit words in main's data and bss holding exactly that address, with the 64 bytes around
static void scan_ptr_exact(uint64_t target) {
    const Module *m = &g_modules[0];
    uint64_t lo = m->base + m->data_off, hi = m->base + m->size;
    int hits = 0;
    for (uint64_t p = lo; p + 8 <= hi; p += 8) {
        uint64_t end;
        if ((p & 0xfff) == 0 && !readable(p, &end)) { p = end - 8; continue; }
        if (*(const uint64_t *)(uintptr_t)p != target) continue;
        if (hits++ < 8) {
            LOG("[scan] main + %llx holds %llx\n", (unsigned long long)(p - m->base), (unsigned long long)target);
            dump((p - 0x20) & ~0x1full, 96);
        }
    }
    LOG("[scan] %d words in main's data hold %llx\n", hits, (unsigned long long)target);
}

static void scan_ptr(uint64_t target) {
    const Module *m = &g_modules[0];
    uint64_t lo = m->base + m->data_off, hi = m->base + m->size;
    int hits = 0;
    for (uint64_t p = lo; p + 8 <= hi; p += 8) {
        uint64_t end;
        if ((p & 0xfff) == 0 && !readable(p, &end)) { p = end - 8; continue; }
        uint64_t w = *(const uint64_t *)(uintptr_t)p;
        if (w + 0x8000 >= target && w <= target + 0x100) {
            if (hits++ < 32)
                LOG("[scan] main + %llx -> %llx (%s%llx)\n", (unsigned long long)(p - m->base), (unsigned long long)w,
                    w <= target ? "-" : "+", (unsigned long long)(w <= target ? target - w : w - target));
        }
    }
    LOG("[scan] pointers to near %llx in main's data: %d\n", (unsigned long long)target, hits);
}

// Counters (cnt:snap / cnt:find / cnt:keep / cnt:reset): words that grow by a fixed amount each frame - a frame-counted
// timer. snap copies the game's memory; find, some frames later, keeps the 32-bit words that grew by exactly that many
// frames as integers, or as floats by 1, 2, 1/30 or 1/60 a frame; keep drops those that didn't grow the same way
// since; reset lists those that went down since (a button press restarts an idle timer).
static struct { uint64_t lo, hi; uint8_t *copy; } snap_r[4096];
static int snap_n;
static uint64_t snap_frame;
typedef struct { uint64_t a; uint32_t v; float rate; uint8_t isf; } Cand;
static Cand *cand;
static size_t ncand;

static void counter_snap(uint64_t frame) {
    for (int i = 0; i < snap_n; i++) free(snap_r[i].copy);
    snap_n = 0;
    uint64_t total = 0;
    for (uint64_t a = GUEST_LO; a < GUEST_HI && snap_n < 4096;) {
        uint64_t end;
        bool ok = readable(a, &end);
        if (end > GUEST_HI) end = GUEST_HI;
        if (ok && (snap_r[snap_n].copy = malloc(end - a))) {
            memcpy(snap_r[snap_n].copy, (void *)(uintptr_t)a, end - a);
            snap_r[snap_n].lo = a, snap_r[snap_n].hi = end, snap_n++;
            total += end - a;
        }
        a = end;
    }
    snap_frame = frame;
    LOG("[scan] counters: %d regions, %llu MB copied at frame %llu\n", snap_n, (unsigned long long)(total >> 20),
        (unsigned long long)frame);
}

static void counter_find(uint64_t frame) {
    double d = (double)(frame - snap_frame);
    static const float rates[] = {1.0f, 2.0f, 1.0f / 30, 1.0f / 60};
    size_t cap = 1 << 16;
    free(cand), cand = malloc(cap * sizeof *cand), ncand = 0;
    for (int i = 0; i < snap_n; i++) {
        for (uint64_t a = snap_r[i].lo; a + 4 <= snap_r[i].hi; a += 4) {
            uint32_t o = *(const uint32_t *)(snap_r[i].copy + (a - snap_r[i].lo));
            uint32_t v = *(const volatile uint32_t *)(uintptr_t)a;
            if (o == v) continue;
            Cand c = {a, v, 1, 0};
            bool hit = v - o == (uint32_t)d && o < 10000000;
            if (!hit) {
                float fo, fv;
                memcpy(&fo, &o, 4), memcpy(&fv, &v, 4);
                if (fo == fo && fv == fv && fo >= 0 && fv < 1e7f)
                    for (unsigned r = 0; r < sizeof rates / sizeof rates[0] && !hit; r++) {
                        double want = rates[r] * d;
                        if (fabs((fv - fo) - want) < want * 0.002) hit = true, c.isf = 1, c.rate = rates[r];
                    }
            }
            if (!hit) continue;
            if (ncand == cap) cand = realloc(cand, (cap *= 2) * sizeof *cand);
            cand[ncand++] = c;
        }
        free(snap_r[i].copy);
    }
    snap_n = 0;
    snap_frame = frame;
    LOG("[scan] counters: %zu words grew like frame counters in %.0f frames\n", ncand, d);
}

static void counter_keep(uint64_t frame, bool reset) {
    double d = (double)(frame - snap_frame);
    size_t k = 0, shown = 0;
    for (size_t i = 0; i < ncand; i++) {
        Cand c = cand[i];
        uint32_t v = *(const volatile uint32_t *)(uintptr_t)c.a;
        float fo, fv;
        memcpy(&fo, &c.v, 4), memcpy(&fv, &v, 4);
        bool grew = c.isf ? fabs((fv - fo) - c.rate * d) < c.rate * d * 0.002 : v - c.v == (uint32_t)d;
        bool down = c.isf ? fv < fo : v < c.v;
        if (reset ? down : grew) {
            if (reset && shown++ < 200 && c.isf)
                LOG("[scan] counter %llx: %g -> %g (float, %g a frame)\n", (unsigned long long)c.a, (double)fo,
                    (double)fv, (double)c.rate);
            else if (reset && shown <= 200)
                LOG("[scan] counter %llx: %u -> %u\n", (unsigned long long)c.a, c.v, v);
            c.v = v;
            cand[k++] = c;
        }
    }
    ncand = k;
    snap_frame = frame;
    LOG("[scan] counters: %zu %s\n", ncand, reset ? "went down" : "still growing");
}

// Moving things (mv:snap / mv:find / mv:same / mv:still): floats that change at a steady rate while the player walks
// one way, then stay when they stop - a position. snap copies the game's memory; find keeps the floats that changed
// since (by 0.05 to 500, a coordinate under 5000); same keeps those that changed again by about as much (the same
// number of frames later); base takes where they are now (once stopped); still lists those that didn't change since,
// with their neighbours (x, y, z).
static void mover_find(void) {
    size_t cap = 1 << 16;
    free(cand), cand = malloc(cap * sizeof *cand), ncand = 0;
    for (int i = 0; i < snap_n; i++) {
        for (uint64_t a = snap_r[i].lo; a + 4 <= snap_r[i].hi; a += 4) {
            float fo, fv;
            memcpy(&fo, snap_r[i].copy + (a - snap_r[i].lo), 4);
            fv = *(const volatile float *)(uintptr_t)a;
            float dv = fv - fo;
            if (!(fabsf(dv) >= 0.05f && fabsf(dv) <= 500 && fabsf(fv) < 5000 && fabsf(fo) < 5000)) continue;
            if (ncand == cap) cand = realloc(cand, (cap *= 2) * sizeof *cand);
            uint32_t bits;
            memcpy(&bits, &fv, 4);
            cand[ncand++] = (Cand){a, bits, dv, 1};
        }
        free(snap_r[i].copy);
    }
    snap_n = 0;
    LOG("[scan] movers: %zu floats changed\n", ncand);
}

static void mover_keep(bool still, bool base) {
    size_t k = 0, shown = 0;
    for (size_t i = 0; i < ncand; i++) {
        Cand c = cand[i];
        float fo, fv = *(const volatile float *)(uintptr_t)c.a;
        memcpy(&fo, &c.v, 4);
        float dv = fv - fo;
        bool keep = base || (still ? fabsf(dv) < 1e-4f : (dv * c.rate > 0 && fabsf(dv - c.rate) <= fabsf(c.rate) * 0.15f));
        if (!keep) continue;
        if (still && shown++ < 120) {
            const volatile float *p = (const volatile float *)(uintptr_t)c.a;
            LOG("[scan] mover %llx: %.3f (moved %.3f a step) | %.3f %.3f [%.3f] %.3f %.3f\n", (unsigned long long)c.a,
                (double)fv, (double)c.rate, (double)p[-2], (double)p[-1], (double)p[0], (double)p[1], (double)p[2]);
        }
        memcpy(&c.v, &fv, 4);
        if (!still && !base) c.rate = dv;
        cand[k++] = c;
    }
    ncand = k;
    LOG("[scan] movers: %zu %s\n", ncand, base ? "(where they are now)" : still ? "then stayed" : "moved the same again");
}

// nar / nar8: the words (bytes) still holding the values asked for, as offsets from the heap's start
static uint32_t *nar_at;
static size_t nar_n;
static int nar_bytes;

static void narrow(int bytes, uint32_t v) {
    if (nar_at && nar_bytes != bytes) free(nar_at), nar_at = NULL;
    if (!nar_at) {
        size_t cap = 1u << 20, n = 0;
        nar_at = malloc(cap * sizeof *nar_at);
        for (uint64_t a = HEAP_BASE; a < HEAP_BASE + HEAP_MAX && nar_at;) {
            uint64_t end;
            bool ok = readable(a, &end);
            if (end > HEAP_BASE + HEAP_MAX) end = HEAP_BASE + HEAP_MAX;
            if (ok)
                for (uint64_t q = a; q + bytes <= end; q += bytes) {
                    uint32_t w = bytes == 4 ? *(const uint32_t *)(uintptr_t)q : *(const uint8_t *)(uintptr_t)q;
                    if (w != v) continue;
                    if (n == cap) {
                        uint32_t *more = realloc(nar_at, (cap *= 2) * sizeof *nar_at);
                        if (!more) { free(nar_at), nar_at = NULL; break; }
                        nar_at = more;
                    }
                    nar_at[n++] = (uint32_t)((q - HEAP_BASE) / bytes);
                }
            a = end;
        }
        nar_n = nar_at ? n : 0, nar_bytes = bytes;
    } else {
        size_t k = 0;
        uint64_t lo = 0, hi = 0;  // (the region last asked about, readable or not: the offsets go up)
        bool ok = false;
        for (size_t i = 0; i < nar_n; i++) {
            uint64_t q = HEAP_BASE + (uint64_t)nar_at[i] * bytes;
            if (q < lo || q >= hi) lo = q, ok = readable(q, &hi);
            if (!ok) continue;
            uint32_t w = bytes == 4 ? *(const uint32_t *)(uintptr_t)q : *(const uint8_t *)(uintptr_t)q;
            if (w == v) nar_at[k++] = nar_at[i];
        }
        nar_n = k;
    }
    LOG("[scan] narrowing (%d-byte) to %u: %zu left\n", bytes, v, nar_n);
    for (size_t i = 0; i < nar_n && i < 40; i++) {
        uint64_t q = HEAP_BASE + (uint64_t)nar_at[i] * bytes;
        LOG("[scan]   at %llx\n", (unsigned long long)q);
        if (nar_n <= 8) dump(q & ~0x1full, 64);
    }
}

static uint64_t trace_at[8], trace_off[8];  // (an address, or a pointer's address and an offset into what it points to)
static bool trace_via_pointer[8];
static int ntrace;

static float trace_value(int i) {
    uint64_t a = trace_at[i];
    if (trace_via_pointer[i]) {
        a = *(const volatile uint64_t *)(uintptr_t)a;
        if (a < GUEST_LO || a + trace_off[i] + 4 > GUEST_HI) return 0.0f;
        a += trace_off[i];
    }
    return *(const volatile float *)(uintptr_t)a;
}

// The searches in spec that are for this frame
static void run_spec(const char *spec, uint64_t frame) {
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", spec);
    char *save = NULL;
    for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        unsigned long long f = 0;
        char kind[8] = "", arg[64] = "";
        if (sscanf(tok, "%llu:%7[a-z0-9]:%63s", &f, kind, arg) != 3 || f != frame) continue;
        if (!strcmp(kind, "u32")) scan_value(4, (uint32_t)strtoul(arg, NULL, 10));
        else if (!strcmp(kind, "u16")) scan_value(2, (uint32_t)strtoul(arg, NULL, 10));
        else if (!strcmp(kind, "ptr")) scan_ptr(strtoull(arg, NULL, 16));
        else if (!strcmp(kind, "ptreq")) scan_ptr_exact(strtoull(arg, NULL, 16));
        else if (!strcmp(kind, "near")) scan_near(arg);
        else if (!strcmp(kind, "cnt")) {
            if (!strcmp(arg, "snap")) counter_snap(frame);
            else if (!strcmp(arg, "find") && snap_n) counter_find(frame);
            else if (!strcmp(arg, "keep") || !strcmp(arg, "reset")) counter_keep(frame, arg[0] == 'r');
        }
        else if (!strcmp(kind, "mv")) {
            if (!strcmp(arg, "snap")) counter_snap(frame);
            else if (!strcmp(arg, "find") && snap_n) mover_find();
            else if (!strcmp(arg, "same") || !strcmp(arg, "still") || !strcmp(arg, "base"))
                mover_keep(arg[1] == 't', arg[0] == 'b');
        }
        else if (!strcmp(kind, "mvset")) {
            // mvset:<x>/<y>/<z>/<y now>: the movers left (x coordinates that moved, then stayed) whose next float is
            // the y now (within 3) get x, y, z - every copy of a position found walking along x (a teleport)
            float x, y, z, ynow;
            if (sscanf(arg, "%f/%f/%f/%f", &x, &y, &z, &ynow) != 4) continue;
            int n = 0;
            for (size_t i = 0; i < ncand; i++) {
                volatile float *p = (volatile float *)(uintptr_t)cand[i].a;
                if (fabsf(p[1] - ynow) > 3.0f) continue;
                p[0] = x, p[1] = y, p[2] = z;
                n++;
            }
            LOG("[scan] moved %d copies to %g %g %g\n", n, (double)x, (double)y, (double)z);
        }
        else if (!strcmp(kind, "nar")) narrow(4, (uint32_t)strtoul(arg, NULL, 10));
        else if (!strcmp(kind, "nar8")) narrow(1, (uint32_t)strtoul(arg, NULL, 10));
        else if (!strcmp(kind, "nard")) {  // nard: each word nar left (up to 64): the bytes before it, main's pointers near
            for (size_t i = 0; i < nar_n && i < 64; i++) {
                uint64_t q = HEAP_BASE + (uint64_t)nar_at[i] * nar_bytes, end;
                LOG("[scan] candidate %zu at %llx:\n", i, (unsigned long long)q);
                if (readable((q - 0x100) & ~0x1full, &end)) dump((q - 0x100) & ~0x1full, 0x140);
                scan_ptr(q);
            }
        }
        else if (!strcmp(kind, "narw")) {
            extern void watch_add(uint64_t lo, uint64_t hi);
            size_t first = 0, n = 32;
            if (strchr(arg, '/')) sscanf(arg, "%zu/%zu", &first, &n);
            else n = strtoul(arg, NULL, 10);
            for (size_t i = first; i < nar_n && i < first + n && i < first + 32; i++) {
                uint64_t q = HEAP_BASE + (uint64_t)nar_at[i] * nar_bytes;
                watch_add(q, q + nar_bytes);
            }
        }
        else if (!strcmp(kind, "watch")) {  // watch:<hex address>/<hex length>: the accesses to those bytes from now on
            unsigned long long a = 0, len = 4;
            uint64_t end;
            if (sscanf(arg, "%llx/%llx", &a, &len) < 1 || !readable(a, &end)) continue;
            extern uint64_t g_watch_lo, g_watch_hi;
            extern void watch_arm(void);
            g_watch_lo = a, g_watch_hi = a + len;
            watch_arm();
            LOG("[scan] watching %llx .. %llx\n", a, a + len);
        }
        else if (!strcmp(kind, "trace")) {  // trace:<hex>[/<hex>...] floats; *<hex>+<hex>: the float at an offset in what a pointer there points to
            ntrace = 0;
            for (char *s = arg; *s && ntrace < 8;) {
                bool via = *s == '*';
                s += via;
                uint64_t a = strtoull(s, &s, 16), off = 0, end;
                if (via && *s == '+') off = strtoull(s + 1, &s, 16);
                if (*s == '/') s++;
                if (!readable(a, &end)) continue;  // (checked once: a check each frame cost 50 ms)
                trace_at[ntrace] = a, trace_off[ntrace] = off, trace_via_pointer[ntrace++] = via;
            }
            LOG("[scan] tracing %d addresses\n", ntrace);
        }
        else if (!strcmp(kind, "hwwatch")) {  // hwwatch:<hex address>: a CPU breakpoint on writes to those 4 bytes ([hwwatch] lines)
            extern bool plat_hw_watch(uint64_t addr);
            uint64_t a = strtoull(arg, NULL, 16);
            LOG("[scan] hardware watch on %llx: %s\n", (unsigned long long)a, plat_hw_watch(a) ? "set" : "failed");
        }
        else if (!strcmp(kind, "fncap")) {  // fncap:<hex function>: the registers of its next 60 entries
            extern void fnprof_capture(uint64_t a);
            fnprof_capture(strtoull(arg, NULL, 16));
            LOG("[scan] capturing %s\n", arg);
        }
        else if (!strcmp(kind, "fnprof")) {  // fnprof:on, fnprof:off=<name>: the functions entered between, in build/fnprof-<name>.txt
            extern void fnprof_window(bool on, const char *out);
            char out[80];
            snprintf(out, sizeof out, "build/fnprof-%s.txt", strchr(arg, '=') ? strchr(arg, '=') + 1 : "window");
            fnprof_window(!strncmp(arg, "on", 2), out);
        }
        else if (!strcmp(kind, "pokef")) {  // pokef:<hex address>=<float>: a float written there
            unsigned long long a = 0;
            float v = 0;
            uint64_t end;
            if (sscanf(arg, "%llx=%f", &a, &v) == 2 && readable(a, &end)) {
                *(volatile float *)(uintptr_t)a = v;
                LOG("[scan] wrote %g at %llx\n", (double)v, a);
            }
        }
        else if (!strcmp(kind, "poke")) {  // poke:<hex address>=<decimal>: a 32-bit write there
            unsigned long long a = 0;
            unsigned v = 0;
            uint64_t end;
            if (sscanf(arg, "%llx=%u", &a, &v) == 2 && readable(a, &end)) {
                *(volatile uint32_t *)(uintptr_t)a = v;
                LOG("[scan] wrote %u at %llx\n", v, a);
            }
        }
        else if (!strcmp(kind, "dump")) {
            uint64_t a = strtoull(arg, NULL, 16), end;
            if (readable(a, &end)) dump(a, 256);
        }
        else if (!strcmp(kind, "pdump") || !strcmp(kind, "pwatch")) {
            // pdump:<hex global>[+<hex offset>]: the 256 bytes at the pointer the global holds (plus the offset);
            // pwatch:<hex global>+<hex offset>/<hex length>: the accesses to those bytes from now on, by the
            // function making them (runtime/dispatch.c rt_fault_watch: "[watch]" lines)
            unsigned long long g = 0, o = 0, len = 4;
            uint64_t end;
            if (sscanf(arg, "%llx+%llx/%llx", &g, &o, &len) < 1 || !readable(g, &end)) continue;
            uint64_t p = *(const uint64_t *)(uintptr_t)g;
            if (!readable(p + o, &end)) { LOG("[scan] %llx holds %llx: not readable\n", g, (unsigned long long)p); continue; }
            LOG("[scan] %llx holds %llx\n", g, (unsigned long long)p);
            if (kind[1] == 'd') dump(p + o, 256);
            else {
                extern uint64_t g_watch_lo, g_watch_hi;
                extern void watch_arm(void);
                g_watch_lo = p + o, g_watch_hi = p + o + len;
                watch_arm();
            }
        }
    }
}

// Commands from ./scan-now.txt, each waiting for its frame: <frames from now>:<kind>:<arg>
static struct { uint64_t due; char cmd[80]; } pending[32];
static int npending;

static void read_command_file(uint64_t frame) {
    FILE *f = fopen("scan-now.txt", "rb");
    if (!f) return;
    char cmds[1024];
    size_t n = fread(cmds, 1, sizeof cmds - 1, f);
    fclose(f);
    remove("scan-now.txt");
    cmds[n] = 0;
    LOG("[scan] frame %llu: %s\n", (unsigned long long)frame, cmds);
    char *save = NULL;
    for (char *tok = strtok_r(cmds, ",\r\n", &save); tok; tok = strtok_r(NULL, ",\r\n", &save)) {
        unsigned long long delay;
        char rest[72];
        if (npending == 32 || sscanf(tok, "%llu:%71s", &delay, rest) != 2) continue;
        pending[npending].due = frame + delay;
        snprintf(pending[npending++].cmd, sizeof pending[0].cmd, "%s", rest);
    }
}

// LARECOMP_MEMSCAN set to anything: also each frame, the commands in ./scan-now.txt (the file is deleted once read)
void memscan_frame(uint64_t frame) {
    static const char *spec;
    static int init;
    if (!init) init = 1, spec = getenv("LARECOMP_MEMSCAN");
    if (!spec) return;
    if (ntrace) {  // (one line per change: a line every frame slowed the game to 14 fps)
        static float last[8];
        float now[8];
        bool changed = false;
        for (int i = 0; i < ntrace; i++) {
            now[i] = trace_value(i);
            changed |= now[i] != last[i];
        }
        if (changed) {
            char line[200];
            int l = snprintf(line, sizeof line, "[trace] frame %llu:", (unsigned long long)frame);
            for (int i = 0; i < ntrace; i++) l += snprintf(line + l, sizeof line - l, " %.4f", (double)now[i]);
            LOG("%s\n", line);
            memcpy(last, now, sizeof last);
        }
    }
    run_spec(spec, frame);
    read_command_file(frame);
    for (int i = 0; i < npending;) {
        if (pending[i].due > frame) { i++; continue; }
        char tok[100];
        snprintf(tok, sizeof tok, "%llu:%s", (unsigned long long)frame, pending[i].cmd);
        pending[i] = pending[--npending];
        run_spec(tok, frame);
    }
}
#else
void memscan_frame(uint64_t frame) { (void)frame; }
#endif
