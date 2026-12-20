// Guest address -> recompiled function lookup, and host (HLE) function registry.
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gamelib.h"
#include "hle.h"
#include "log.h"

typedef struct { const uint64_t *addrs; const GuestFn *fns; uint64_t count, lo, hi; const unsigned char *resumable; } FnTable;
static FnTable tables[GAME_NMODULES];

// HLE stubs live at fake addresses HLE_BASE + 16*i
#define MAX_HLE 4096
typedef struct { const char *name; HostFn fn; } HleSlot;
static HleSlot hle_slots[MAX_HLE];
static int hle_count;

// Overrides of recompiled guest functions (by address)
#define MAX_OVERRIDE 1024
static struct { uint64_t addr; HostFn fn; const char *name; } overrides[MAX_OVERRIDE];
static int override_count;

// Host implementations registered by name (runtime/hle/*.c fill this via HLE_FUNC)
typedef struct { const char *name; HostFn fn; } HleImpl;
#ifdef __APPLE__
extern const HleImpl __start_hle_impls[] __asm__("section$start$__DATA$__hle_impls");
extern const HleImpl __stop_hle_impls[] __asm__("section$end$__DATA$__hle_impls");
#elif defined(__linux__)
extern const HleImpl __start_hle_impls[], __stop_hle_impls[];  // (ELF: defined by the linker)
#else
// PE/COFF: the linker sorts .hle$a < .hle$m (entries, hle.h) < .hle$z by the text after '$'.
__attribute__((section(".hle$a"), used)) static const HleImpl __start_hle_impls[1];
__attribute__((section(".hle$z"), used)) static const HleImpl __stop_hle_impls[1];
#endif

HostFn hle_lookup_impl(const char *name) {
    const char *skip = getenv("LARECOMP_HLE_SKIP");  // debugging: disable HLE for names containing this
    if (skip && strstr(name, skip)) return NULL;
    const HleImpl *start = __start_hle_impls, *stop = __stop_hle_impls;
    __asm__("" : "+r"(start), "+r"(stop));  // separate objects: keep the compiler from reasoning about them
    for (const HleImpl *p = start; p < stop; p++)
        if (p->name && !strcmp(p->name, name)) return p->fn;
    return NULL;
}

static void hle_unimplemented(Cpu *c);

uint64_t hle_register(const char *name, HostFn fn) {
    for (int i = 0; i < hle_count; i++)
        if (!strcmp(hle_slots[i].name, name)) return HLE_BASE + 16ull * i;
    if (hle_count == MAX_HLE) FATAL("too many HLE stubs\n");
    hle_slots[hle_count].name = strdup(name);
    hle_slots[hle_count].fn = fn;
    return HLE_BASE + 16ull * hle_count++;
}

void hle_override(uint64_t addr, HostFn fn, const char *name) {
    if (override_count == MAX_OVERRIDE) FATAL("too many overrides\n");
    overrides[override_count].addr = addr;
    overrides[override_count].fn = fn;
    overrides[override_count].name = name;
    override_count++;
}

static __thread uint64_t unimpl_pc;
static int unimpl_counts[MAX_HLE];
static void hle_unimplemented(Cpu *c) {
    int i = (int)((unimpl_pc - HLE_BASE) / 16);
    if (unimpl_counts[i]++ < 3)
        LOG("[hle] UNIMPLEMENTED %s (x0=%llx x1=%llx lr=%llx) -> returning 0\n", hle_slots[i].name, c->x[0],
            c->x[1], c->x[30]);
    c->x[0] = 0;
}

uint64_t guest_sym(const char *name) {
    // small cache: callers pass string literals, so pointer identity is a good key
    static struct { const char *name; uint64_t addr; } cache[64];
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    for (int i = 0; i < 64 && cache[i].name; i++)
        if (cache[i].name == name) { uint64_t a = cache[i].addr; pthread_mutex_unlock(&m); return a; }
    pthread_mutex_unlock(&m);
    uint64_t a = loader_find_symbol(name);
    if (!a) FATAL("guest symbol %s not found\n", name);
    pthread_mutex_lock(&m);
    for (int i = 0; i < 64; i++) if (!cache[i].name) { cache[i].name = name; cache[i].addr = a; break; }
    pthread_mutex_unlock(&m);
    return a;
}

static uint64_t hle_next = HLE_HEAP;
RT_ON_RESET(hle_heap_reset) { hle_next = HLE_HEAP; }  // (guest memory, wiped by the reboot)

void *hle_alloc(uint64_t size) {
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    uint64_t a = hle_next;
    hle_next += (size + 63) & ~63ull;
    if (hle_next > HLE_HEAP + HLE_HEAP_SIZE)
        FATAL("HLE heap exhausted (asked for %llu bytes, %llu in use)\n", (unsigned long long)size,
              (unsigned long long)(a - HLE_HEAP));
    pthread_mutex_unlock(&m);
    plat_commit(a, size);
    memset((void *)a, 0, size);
    return (void *)a;
}

void dispatch_init(void) {  // (after gamelib_load)
    const GameLibTables *g = gamelib_tables();
    for (uint32_t t = 0; t < g->nmods && t < GAME_NMODULES; t++) {
        uint64_t n = *g->counts[t];
        tables[t] = (FnTable){g->addrs[t], g->fns[t], n, n ? g->addrs[t][0] : 1, n ? g->addrs[t][n - 1] : 0, g->resumable[t]};
    }
}

GuestFn dispatch_lookup(uint64_t addr) {
    for (int t = 0; t < GAME_NMODULES; t++) {
        FnTable *ft = &tables[t];
        if (addr < ft->lo || addr > ft->hi) continue;
        uint64_t lo = 0, hi = ft->count;
        while (lo < hi) {
            uint64_t mid = (lo + hi) / 2;
            if (ft->addrs[mid] < addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo < ft->count && ft->addrs[lo] == addr) return ft->fns[lo];
    }
    return NULL;
}

// The middle of a function: fine if the function containing it is resumable (tools/gen.py). Sets Cpu.resume.
static GuestFn resume_lookup(Cpu *c, uint64_t pc) {
    for (int t = 0; t < GAME_NMODULES; t++) {
        FnTable *ft = &tables[t];
        if (pc < ft->lo || !ft->count) continue;
        uint64_t lo = 0, hi = ft->count;  // last function starting at or before pc
        while (hi - lo > 1) {
            uint64_t mid = (lo + hi) / 2;
            if (ft->addrs[mid] <= pc) lo = mid;
            else hi = mid;
        }
        if (ft->addrs[lo] <= pc && ft->resumable[lo]) {
            c->resume = pc;
            return ft->fns[lo];
        }
    }
    return NULL;
}

// ------------------------------------------------------------------ the game's setjmp / longjmp
// The SDK's JPEG code (and its font code) ends an encode that failed with a longjmp to the setjmp at its start: the
// picture of a save slot that doesn't fit its 24 KB at quality 90 is encoded again at 87, 84... that way. Guest calls
// are host calls, so the host's frames have to go too: each setjmp call's caller continues inside rt_setjmp, and the
// jump back to it (longjmp's last instruction: the saved address, with the saved sp) unwinds the host to there.
typedef struct SetjmpFrame { struct SetjmpFrame *up; uint64_t pc, sp; jmp_buf host; } SetjmpFrame;
static __thread SetjmpFrame *t_setjmp;  // this thread's live ones, innermost first

void rt_setjmp(Cpu *c, GuestFn save) {
    SetjmpFrame s = {.up = t_setjmp, .pc = c->x[30], .sp = c->sp};
    save(c);  // the game's own: its registers into its jmp_buf, 0 in x0
    (void)!setjmp(s.host);  // (a longjmp comes back here, the registers as the game's longjmp restored them)
    t_setjmp = &s;  // (the ones inside it are gone)
    GuestFn rest = dispatch_lookup(s.pc);
    if (!rest) rest = resume_lookup(c, s.pc);
    if (!rest) FATAL("setjmp: no function at %llx to go on in\n", (unsigned long long)s.pc);
    rest(c);  // the rest of the caller, to its return
    t_setjmp = s.up;
}

static void guest_longjmp(Cpu *c) {
    for (SetjmpFrame *s = t_setjmp; s; s = s->up)
        if (s->pc == c->pc && s->sp == c->sp) longjmp(s->host, 1);
}

// Small direct-mapped cache in front of the binary search
#define DCACHE 4096
static __thread struct { uint64_t addr; GuestFn fn; } dcache[DCACHE];

static GuestFn dispatch_slow(Cpu *c) {
    uint64_t pc = c->pc;
    if (pc >= HLE_BASE && pc < HLE_BASE + HLE_SIZE) {
        rt_unwind_point();  // (HLE calls aren't cached below, so every one passes here: a reboot's safe point)
        int i = (int)((pc - HLE_BASE) / 16);
        if (i < hle_count) {
            if (hle_slots[i].fn) return hle_slots[i].fn;
            unimpl_pc = pc;
            return hle_unimplemented;
        }
    }
    for (int i = 0; i < override_count; i++)
        if (overrides[i].addr == pc) return overrides[i].fn;
    guest_longjmp(c);
    GuestFn f = dispatch_lookup(pc);
    if (!f) {
        if ((f = resume_lookup(c, pc))) return f;  // (not cached: the next jump here sets resume again)
        uint64_t off;
        const char *s = loader_symbol_at(c->x[30], &off);
        FATAL("no function at %llx (lr=%llx %s+%llx)\n", pc, c->x[30], s ? s : "?", off);
    }
    unsigned h = (unsigned)(pc >> 2) & (DCACHE - 1);
    dcache[h].addr = pc;
    dcache[h].fn = f;
    return f;
}

// Always tail-calls, so chains of indirect jumps don't grow the host stack.
void rt_dispatch(Cpu *c) {
    unsigned h = (unsigned)(c->pc >> 2) & (DCACHE - 1);
    GuestFn f = dcache[h].addr == c->pc ? dcache[h].fn : dispatch_slow(c);
    __attribute__((musttail)) return f(c);
}

void guest_call(Cpu *c, uint64_t addr) {
    uint64_t lr = c->x[30];
    c->x[30] = 0;
    c->pc = addr;
    rt_dispatch(c);
    c->x[30] = lr;
}

// Host pc -> recompiled guest function containing it ("f_<addr>"), for hosts without symbol lookup.
static int cmp_host(const void *a, const void *b) {
    uint64_t x = ((const uint64_t *)a)[0], y = ((const uint64_t *)b)[0];
    return x < y ? -1 : x > y;
}
const char *rt_host_fn_name(uint64_t pc, uint64_t *offset) {
    static uint64_t (*byhost)[2];  // {host address, guest address}, sorted by host address
    static uint64_t n;
    static __thread char name[32];
    if (!byhost) {
        uint64_t total = 0, k = 0;
        for (int t = 0; t < GAME_NMODULES; t++) total += tables[t].count;
        uint64_t (*v)[2] = malloc(total * sizeof *v);
        if (!v) return NULL;
        for (int t = 0; t < GAME_NMODULES; t++)
            for (uint64_t i = 0; i < tables[t].count; i++) {
                v[k][0] = (uint64_t)(uintptr_t)tables[t].fns[i];
                v[k++][1] = tables[t].addrs[i];
            }
        qsort(v, k, sizeof *v, cmp_host);
        n = k;
        byhost = v;
    }
    uint64_t lo = 0, hi = n;  // last entry with host address <= pc
    while (lo < hi) {
        uint64_t mid = (lo + hi) / 2;
        if (byhost[mid][0] <= pc) lo = mid + 1;
        else hi = mid;
    }
    if (!lo || pc - byhost[lo - 1][0] > 0x100000) return NULL;
    snprintf(name, sizeof name, "f_%llx", (unsigned long long)byhost[lo - 1][1]);
    if (offset) *offset = pc - byhost[lo - 1][0];
    return name;
}

static const char *host_sym(uint64_t pc, uint64_t *offset) {
    // (game functions first: they live in origamigame.dll, which the OS lookup can only name as a whole)
    const char *s = rt_host_fn_name(pc, offset);
    return s ? s : plat_symbol(pc, offset);
}

void rt_fatal_trace(void) {
    log_crash_sync();  // (what was written is in the session's log file; the rest of the report goes straight there)
    fprintf(stderr, "host backtrace (guest functions are f_<addr>):\n");
    plat_print_backtrace();
    Cpu *c = kernel_current_cpu();
    if (c) {
        fprintf(stderr, "guest: sp=%llx lr=%llx\n", c->sp, c->x[30]);
        for (int i = 0; i < 31; i += 4)
            fprintf(stderr, "  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx\n", i, c->x[i], i + 1,
                    c->x[i + 1], i + 2, c->x[i + 2], i + 3, c->x[i + 3]);
        // guest call stack: the frame pointer chain (named from the modules' symbols)
        uint64_t off, fp = c->x[29];
        const char *n = loader_symbol_at(c->x[30], &off);
        fprintf(stderr, "guest stack:\n  lr %llx %s+%llx\n", c->x[30], n ? n : "?", off);
        for (int i = 0; i < 32 && fp >= GUEST_LO && fp + 16 <= GUEST_HI && !(fp & 7); i++) {
            uint64_t ra = *(uint64_t *)(uintptr_t)(fp + 8);
            n = loader_symbol_at(ra, &off);
            fprintf(stderr, "  #%-2d %llx %s+%llx\n", i, ra, n ? n : "?", off);
            uint64_t next = *(uint64_t *)(uintptr_t)fp;
            if (next <= fp) break;
            fp = next;
        }
    }
    extern void playlog_crash_note(void);  // (runtime/hle/playlog.c: where Samus was)
    playlog_crash_note();
    extern void vk_crash_note(void);  // (runtime/nvn/vulkan/exec.c: the draw or dispatch being recorded)
    vk_crash_note();
    plat_fatal_notice();
    // our crash handler also catches SIGABRT: without this abort() re-entered it forever (a 5 GB log)
    signal(SIGABRT, SIG_DFL);
    abort();
}

void rt_udf(Cpu *c, uint64_t pc) {
    (void)c;
    FATAL("undefined instruction / trap at %llx\n", pc);
}

void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) {
    (void)c;
    FATAL("brk #%u at %llx\n", imm, pc);
}

// ---- crash reporting

// Debug data watchpoints: the pages are protected; accesses in [lo, hi) are attributed to the host
// function (f_<guest addr>) doing them, then the page is reopened until the next re-arm. g_watch_lo / hi: the one
// range watch_arm adds; watch_add adds more (up to 32: runtime/hle/memscan.c narw).
uint64_t g_watch_lo, g_watch_hi;
static struct { uint64_t lo, hi, page; } watch_r[32];
static _Atomic int watch_n;
static void *watch_thread(void *a) {
    (void)a;
    for (;;) {
        for (int i = 0; i < watch_n; i++) plat_protect(watch_r[i].page, PLAT_PAGE, PLAT_PROT_NONE);
        usleep(100);
    }
    return NULL;
}
static void watch_add_range(uint64_t lo, uint64_t hi) {
    static bool started;
    if (watch_n >= 32) return;
    for (int k = 0; k < watch_n; k++)
        if (watch_r[k].lo == lo && watch_r[k].hi == hi) return;  // (input.c re-arms every frame)
    int i = watch_n;
    watch_r[i].lo = lo, watch_r[i].hi = hi, watch_r[i].page = lo & ~(uint64_t)(PLAT_PAGE - 1);
    watch_n = i + 1;
    int r = plat_protect(watch_r[i].page, PLAT_PAGE, PLAT_PROT_NONE);
    fprintf(stderr, "[watch] %d: %llx .. %llx (page protect -> %d)\n", i, (unsigned long long)lo,
            (unsigned long long)hi, r);
    if (!started) {
        started = true;
        pthread_t t;
        pthread_create(&t, NULL, watch_thread, NULL);
    }
}
void watch_arm(void) {
    if (g_watch_lo) watch_add_range(g_watch_lo, g_watch_hi);
}
void watch_add(uint64_t lo, uint64_t hi) { watch_add_range(lo, hi); }

// The game's own call chain for a watch report: lr, then the frame pointer chain
static void print_guest_chain(Cpu *cpu) {
    if (!cpu) return;
    uint64_t off, lr = cpu->x[30], fp = cpu->x[29];
    const char *n = loader_symbol_at(lr, &off);
    fprintf(stderr, "[watch]    lr %llx %s+%llx\n", (unsigned long long)lr, n ? n : "?", (unsigned long long)off);
    for (int d = 0; d < 6 && fp >= GUEST_LO && fp + 16 <= GUEST_HI && !(fp & 7); d++) {
        uint64_t ra = *(uint64_t *)(uintptr_t)(fp + 8);
        n = loader_symbol_at(ra, &off);
        fprintf(stderr, "[watch]    #%d %llx %s+%llx\n", d, (unsigned long long)ra, n ? n : "?", (unsigned long long)off);
        uint64_t next = *(uint64_t *)(uintptr_t)fp;
        if (next <= fp) break;
        fp = next;
    }
}

// A hardware data breakpoint hit (platform windows.c plat_hw_watch): the writer, its caller and the value now
void rt_hw_watch_hit(uint64_t addr, uint64_t pc) {
    static char seen[64][64];
    static int nseen;
    Cpu *cpu = kernel_current_cpu();
    uint64_t off;
    const char *nm = host_sym(pc, &off);
    char key[64];
    snprintf(key, sizeof key, "%.30s+%llx %llx", nm ? nm : "?", (unsigned long long)off, (unsigned long long)(cpu ? cpu->x[30] : 0));
    for (int k = 0; k < nseen; k++)
        if (!strcmp(seen[k], key)) return;
    if (nseen == 64) return;
    snprintf(seen[nseen++], sizeof seen[0], "%s", key);
    extern uint64_t renderer_present_count(void);
    fprintf(stderr, "[hwwatch] %llx written by %s+%#llx (host pc %llx), frame %llu, now %.4f\n", (unsigned long long)addr,
            nm ? nm : "?", (unsigned long long)off, (unsigned long long)pc, (unsigned long long)renderer_present_count(),
            (double)*(volatile float *)(uintptr_t)addr);
    if (cpu) {  // x0..x3 and x19..x22 as the game has them, and a record of floats where one points into guest memory
        fprintf(stderr, "[hwwatch]    x0-3 %llx %llx %llx %llx, x19-22 %llx %llx %llx %llx\n", cpu->x[0], cpu->x[1], cpu->x[2],
                cpu->x[3], cpu->x[19], cpu->x[20], cpu->x[21], cpu->x[22]);
        for (int r = 0; r < 23; r++) {
            uint64_t p = cpu->x[r];
            if (p >= GUEST_LO && p + 16 <= GUEST_HI && !(p & 3) && (r < 4 || r >= 19))
                fprintf(stderr, "[hwwatch]    [x%d] %.3f %.3f %.3f %.3f\n", r, (double)((volatile float *)(uintptr_t)p)[0],
                        (double)((volatile float *)(uintptr_t)p)[1], (double)((volatile float *)(uintptr_t)p)[2],
                        (double)((volatile float *)(uintptr_t)p)[3]);
        }
    }
    print_guest_chain(cpu);
}

bool rt_fault_watch(uint64_t fa, uint64_t pc) {
    bool ours = false;
    for (int i = 0; i < watch_n; i++) {
        if (fa < watch_r[i].page || fa >= watch_r[i].page + PLAT_PAGE) continue;
        ours = true;
        if (fa < watch_r[i].lo || fa >= watch_r[i].hi) continue;
        static char seen[256][56];
        static int nseen;
        const char *nm = host_sym(pc, NULL);
        if (!nm) nm = "?";
        Cpu *cpu = kernel_current_cpu();
        uint64_t lr = cpu ? cpu->x[30] : 0;
        char key[64];  // (each range, function, offset and guest caller once)
        snprintf(key, sizeof key, "%d %.30s+%llx %llx", i, nm, (unsigned long long)(fa - watch_r[i].lo),
                 (unsigned long long)lr);
        bool found = false;
        for (int k = 0; k < nseen; k++) found |= !strcmp(seen[k], key);
        if (!found && nseen < 256) {
            snprintf(seen[nseen++], sizeof seen[0], "%s", key);
            extern uint64_t renderer_present_count(void);
            fprintf(stderr, "[watch] %d (%llx) +%#llx by %s, frame %llu, now %08x\n", i,
                    (unsigned long long)watch_r[i].lo, (unsigned long long)(fa - watch_r[i].lo), nm,
                    (unsigned long long)renderer_present_count(), *(volatile uint32_t *)(uintptr_t)watch_r[i].lo);
            print_guest_chain(cpu);
        }
    }
    if (!ours) return false;
    for (int i = 0; i < watch_n; i++)
        if (fa >= watch_r[i].page && fa < watch_r[i].page + PLAT_PAGE)
            plat_protect(watch_r[i].page, PLAT_PAGE, PLAT_PROT_RW);
    return true;
}

void rt_fault_report(const char *what, uint64_t fa, uint64_t pc, uint64_t lr) {
    log_crash_sync();
    uint64_t po = 0, lo = 0;
    const char *ps = host_sym(pc, &po), *ls = host_sym(lr, &lo);
    fprintf(stderr, "\n*** %s accessing %#llx\n    host pc %llx (%s+%llx)\n    host lr %llx (%s)\n", what,
            (unsigned long long)fa, (unsigned long long)pc, ps ? ps : "?", (unsigned long long)po,
            (unsigned long long)lr, ls ? ls : "?");
    if (fa >= GUEST_LO && fa < GUEST_HI) {  // (what the guest and the host think is there)
        char m[160];
        plat_mem_describe(fa, m, sizeof m);
        extern int kernel_phys_state(uint64_t addr);
        int ph = kernel_phys_state(fa);
        fprintf(stderr, "    guest memory: %s%s\n", m, ph < 0 ? "" : ph ? ", physical memory mapped there" :
                ", no physical memory mapped there");
    }
    rt_fatal_trace();
}

void crash_handler_install(void) { plat_crash_handler_install(); }
