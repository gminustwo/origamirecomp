// (test) Searches of the game's memory, to find where it keeps something - Mario's HP and coins for the Cheats tab, a
// frame counter - before its code is known: LARECOMP_MEMSCAN="<frame>:<kind>:<arg>,..." runs each search when that
// many frames have been presented (game.c game_pace_present calls memscan_frame) and logs [scan] lines.
//   u32:<n> / u16:<n> (decimal)   every aligned 32 / 16-bit word holding n, with the 64 bytes around the first hits
//   ptr:<hex address>             the 64-bit words in main's data and bss pointing within 0x8000 below .. 0x100 above it
//                                 (a global the game reaches it through)
//   near:<a>/<b>[/<c>]            32-bit a with b (and c) within 0x200 bytes: a record of known values
//   dump:<hex address>            the 256 bytes there
//   poke:<hex address>=<n>        writes the 32-bit n there (to see what a value does)
// Windows only (VirtualQuery for the committed parts of the guest window); never in a player's run.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
            if (hits++ < 12) {
                LOG("[scan] near: %u at %llx with the others\n", v[0], (unsigned long long)p);
                dump(((p > 0x100 ? p - 0x100 : p) & ~0x1full), 0x220);
            }
        }
        a = end;
    }
    LOG("[scan] near %s: %d places\n", arg, hits);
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

void memscan_frame(uint64_t frame) {
    static const char *spec;
    static int init;
    if (!init) init = 1, spec = getenv("LARECOMP_MEMSCAN");
    if (!spec) return;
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
        else if (!strcmp(kind, "near")) scan_near(arg);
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
    }
}
#else
void memscan_frame(uint64_t frame) { (void)frame; }
#endif
