// Function-entry profiler. LARECOMP_FNPROF=<from>:<to> counts guest function entries (every generated
// function calls FN_ENTER) between those presented frames, then writes build/fnprof.txt (addr count, most
// called first). Diffing two runs shows which game functions a change brings in; counts also show hot code.
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "hle.h"
#include "kernel.h"
#include "platform.h"

volatile int g_fnprof;

#define NSLOT (1 << 18)
static struct { _Atomic uint64_t addr; _Atomic uint64_t count; } slots[NSLOT];

// LARECOMP_FNPROF_BT=<hex addr>[,...]: also print the host backtrace (guest functions are f_<addr>) the first time
// each listed function is entered inside the window - who calls it
static uint64_t bt_addrs[256];
static int bt_n = -1;
static _Atomic uint8_t bt_done[256];

uint64_t g_bt_first_x0;

static void bt_check(uint64_t a, uint64_t lr, uint64_t x0) {
    if (bt_n < 0) {
        bt_n = 0;
        const char *e = getenv("LARECOMP_FNPROF_BT");
        for (const char *p = e; p && *p && bt_n < 256;) {
            bt_addrs[bt_n++] = strtoull(p, (char **)&p, 16);
            while (*p == ',' || *p == ' ') p++;
        }
    }
    for (int i = 0; i < bt_n; i++)
        if (bt_addrs[i] == a && !atomic_exchange(&bt_done[i], 1)) {
            if (i == 0) g_bt_first_x0 = x0;
            uint64_t vt = x0 >= GUEST_LO && x0 < GUEST_HI ? *(uint64_t *)(uintptr_t)x0 : 0;
            uint64_t v100 = vt >= GUEST_LO && vt < GUEST_HI ? *(uint64_t *)(uintptr_t)(vt + 0x100) : 0;
            uint64_t p8 = x0 >= GUEST_LO && x0 < GUEST_HI ? *(uint64_t *)(uintptr_t)(x0 + 8) : 0;
            fprintf(stderr, "[fnprof-bt] %llx entered from guest lr %llx x0 %llx (vtable %llx, +0x100 %llx, [x0+8] %llx):\n",
                    (unsigned long long)a, (unsigned long long)lr, (unsigned long long)x0, (unsigned long long)vt,
                    (unsigned long long)v100, (unsigned long long)p8);
            plat_print_backtrace();  // (execinfo is macOS / glibc only)
        }
}

static uint64_t cap_fn;
static int cap_left;

// runtime/hle/memscan.c, fncap:<hex>: logs the registers of the function's next 60 entries (x1's record at +0xe18 and +0xe00)
void fnprof_capture(uint64_t a) {
    cap_fn = a, cap_left = 60, g_fnprof = 1;
}

static uint64_t guest_q(uint64_t a) { return a >= GUEST_LO && a + 8 <= GUEST_HI ? *(uint64_t *)(uintptr_t)a : 0; }

void fnprof_hit(uint64_t a, uint64_t lr, uint64_t x0) {
    if (a == cap_fn && cap_left > 0) {
        cap_left--;
        uint64_t x1 = kernel_current_cpu()->x[1], rec = guest_q(x1 + 0xe18), dat = guest_q(x1 + 0xe00);
        LOG("[fncap] %llx x0 %llx x1 %llx rec %llx data %llx lr %llx\n", (unsigned long long)a, (unsigned long long)x0,
            (unsigned long long)x1, (unsigned long long)rec, (unsigned long long)dat, (unsigned long long)lr);
        if (rec >= GUEST_LO && rec + 0x48 <= GUEST_HI)
            for (int o = 0; o < 0x48; o += 0x10) {
                const float *f = (const float *)(uintptr_t)(rec + o);
                const uint32_t *w = (const uint32_t *)(uintptr_t)(rec + o);
                LOG("[fncap]   rec+%02x: %g %g %g %g (%x %x %x %x)\n", o, (double)f[0], (double)f[1], (double)f[2],
                    (double)f[3], w[0], w[1], w[2], w[3]);
            }
    }
    if (bt_n) bt_check(a, lr, x0);
    KThread *t = kernel_current_thread();  // (the hang dump shows each thread's last guest function)
    if (t) t->last_fn = a, t->last_fn_lr = lr;
    // LARECOMP_FNTRACE_THREAD=<handle hex>: every guest function that thread enters (the first 20000), named
    static long trace_handle = -2;
    if (trace_handle == -2) trace_handle = getenv("LARECOMP_FNTRACE_THREAD") ? strtol(getenv("LARECOMP_FNTRACE_THREAD"), NULL, 16) : -1;
    if (trace_handle >= 0 && t && t->handle == (uint32_t)trace_handle) {
        static _Atomic int n;
        if (atomic_fetch_add(&n, 1) < 20000) {
            uint64_t off, o2;
            const char *fn = loader_symbol_at(a, &off), *fl = loader_symbol_at(lr, &o2);
            LOG("[fntrace] %llx %s+%llx <- %s+%llx x0 %llx x1 %llx\n", (unsigned long long)a, fn ? fn : "?",
                (unsigned long long)off, fl ? fl : "?", (unsigned long long)o2, (unsigned long long)x0,
                (unsigned long long)kernel_current_cpu()->x[1]);
        }
    }
    uint32_t h = (uint32_t)((a >> 2) * 0x9E3779B1u) & (NSLOT - 1);
    for (int n = 0; n < NSLOT; n++, h = (h + 1) & (NSLOT - 1)) {
        uint64_t cur = atomic_load_explicit(&slots[h].addr, memory_order_relaxed);
        if (cur == a || (cur == 0 && atomic_compare_exchange_strong(&slots[h].addr, &cur, a)) || cur == a) {
            atomic_fetch_add_explicit(&slots[h].count, 1, memory_order_relaxed);
            return;
        }
    }
}

static int cmp(const void *x, const void *y) {
    uint64_t a = ((const uint64_t *)x)[1], b = ((const uint64_t *)y)[1];
    return a < b ? 1 : a > b ? -1 : 0;
}

static int fnprof_dump(const char *out) {
    uint64_t (*rows)[2] = malloc(sizeof(uint64_t[2]) * NSLOT);
    int n = 0;
    for (int i = 0; i < NSLOT; i++)
        if (slots[i].addr) { rows[n][0] = slots[i].addr; rows[n][1] = slots[i].count; n++; }
    qsort(rows, n, sizeof rows[0], cmp);
    FILE *f = fopen(out, "w");
    for (int i = 0; f && i < n; i++) fprintf(f, "%llx %llu\n", (unsigned long long)rows[i][0], (unsigned long long)rows[i][1]);
    if (f) fclose(f);
    free(rows);
    return n;
}

void fnprof_frame(uint64_t frame) {
    static long from = -2, to;
    if (from == -2) {
        from = -1;
        const char *e = getenv("LARECOMP_FNPROF");
        if (e && sscanf(e, "%ld:%ld", &from, &to) != 2) from = -1;
    }
    if (from < 0) return;
    if ((long)frame == from) { g_fnprof = 1; LOG("[fnprof] on at frame %llu\n", (unsigned long long)frame); }
    if ((long)frame != to) return;
    g_fnprof = 0;
    const char *out = getenv("LARECOMP_FNPROF_OUT") ? getenv("LARECOMP_FNPROF_OUT") : "build/fnprof.txt";  // (parallel runs)
    LOG("[fnprof] %d functions, written %s (frames %ld-%ld)\n", fnprof_dump(out), out, from, to);
    from = -1;
}

// runtime/hle/memscan.c, fnprof:on / fnprof:off:<file>: a counting window opened and closed while the game runs
void fnprof_window(bool on, const char *out) {
    if (on) {
        for (int i = 0; i < NSLOT; i++) slots[i].addr = 0, slots[i].count = 0;
        g_fnprof = 1;
        return;
    }
    g_fnprof = 0;
    LOG("[fnprof] %d functions, written %s\n", fnprof_dump(out), out);
}

// LARECOMP_FNPROF=0:<to>: profile from process start (threads the game starts before the first frame)
__attribute__((constructor)) static void fnprof_early(void) {
    const char *e = getenv("LARECOMP_FNPROF");
    if (e && e[0] == '0' && e[1] == ':') g_fnprof = 1;
}
