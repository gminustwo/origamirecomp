// nn::os fibers (Paper Mario: The Origami King: main imports InitializeFiber, SwitchToFiber and FinalizeFiber; first
// met walking out of Overlook Tower onto the mountain's top, W1G3_Observatory - the SDK's own SwitchToFiber crashed
// there, 2026-12-02). A fiber is a function with its own stack that a thread runs until it switches to another fiber; the
// SDK swaps the CPU's registers and stack pointer (its context at FiberType + 0x50) and returns into the other
// fiber. Recompiled code returns only to its host caller, so these replace the SDK's three: each fiber runs on a
// host fiber of its own - Windows' fibers, or elsewhere a host thread that runs while the others wait
// (LARECOMP_FIBER_THREADS=1 picks those on Windows too, to test them) - and the guest registers of the one leaving
// are kept while the one arriving gets its own back. The FiberType's fields are kept as the SDK keeps them (+0x20
// state: 1 ready, 2 running, 4 done; +0x28 function, +0x30 argument, +0x38 / +0x40 stack, +0x48 its size) in case
// the game reads them.
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "../hle.h"
#include "../kernel.h"
#ifdef _WIN32
#include "../platform/windows_threads.h"
#endif

void guest_call(Cpu *c, uint64_t addr);
void crash_handler_install(void);
void kernel_adopt_thread(KThread *t);

enum { F_READY = 1, F_RUNNING = 2, F_DONE = 4 };

typedef struct Fiber {
    uint64_t guest;                // its FiberType (0: a thread's own context, before it switched to a fiber)
    uint64_t func, arg, stack_top;
    Cpu regs;                      // its guest registers while another one runs
    int state;
    KThread *thread;               // the game thread running it (or that last did)
    Cpu *cpu;                      // that thread's registers (the recompiled code on its host stack works on these)
    // host side
    void *host;                    // Windows: its fiber
    bool th_started, go, die;      // threads: its host thread started; its turn; a reboot or Finalize ends it
    bool th_gone;                  // threads: its host thread ended (unwound by a reboot) before it was retired
    jmp_buf th_exit;               // threads: where its host thread ends
} Fiber;

// Each game thread's own context (the one it switches away from first) and the fiber it runs now
typedef struct { KThread *thread; Fiber self; Fiber *cur; } ThreadFibers;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;  // the tables; threads: every hand-over
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static Fiber *g_fibers[1024];
static int g_nfibers;
static ThreadFibers *g_threads[64];
static int g_nthreads, g_created;
static int g_mode = -1;  // 0 Windows fibers, 1 host threads

static bool use_threads(void) {
    if (g_mode < 0) {
#ifdef _WIN32
        const char *e = getenv("LARECOMP_FIBER_THREADS");
        g_mode = e && *e == '1';
#else
        g_mode = 1;
#endif
        LOG("[fiber] the game's fibers run on %s\n", g_mode ? "host threads, one at a time" : "Windows fibers");
    }
    return g_mode == 1;
}

static Fiber *fiber_of(uint64_t guest) {  // (g_lock)
    for (int i = 0; i < g_nfibers; i++) if (g_fibers[i]->guest == guest) return g_fibers[i];
    return NULL;
}

static ThreadFibers *thread_fibers(KThread *t, Cpu *c) {  // (g_lock)
    for (int i = 0; i < g_nthreads; i++) if (g_threads[i]->thread == t) return g_threads[i];
    if (g_nthreads == 64) FATAL("fibers: more than 64 game threads use fibers\n");
    ThreadFibers *tf = calloc(1, sizeof *tf);
    tf->thread = t;
    tf->self.state = F_RUNNING;
    tf->self.thread = t;
    tf->self.cpu = c;
    g_threads[g_nthreads++] = tf;
    return tf;
}

static void set_state(Fiber *f, int s) {
    f->state = s;
    if (f->guest) *(volatile uint8_t *)(uintptr_t)(f->guest + 0x20) = (uint8_t)s;
}

// A fiber no one will switch to again: its host fiber goes (or its host thread ends, freeing it). (g_lock)
static void retire(Fiber *f) {
    for (int i = 0; i < g_nfibers; i++) if (g_fibers[i] == f) { g_fibers[i] = g_fibers[--g_nfibers]; break; }
#ifdef _WIN32
    if (f->host) DeleteFiber(f->host);
#endif
    if (f->th_started && !f->th_gone) f->die = true, pthread_cond_broadcast(&g_cv);  // (its thread frees it)
    else free(f);
}

// The guest registers a fiber goes on with: its own, but for the thread's (TLS, thread object) - as they are now
static void load_regs(Cpu *c, const Cpu *saved) {
    uint64_t tpidr = c->tpidr, tpidrro = c->tpidrro;
    void *th = c->thread;
    memcpy(c, saved, sizeof *c);
    c->tpidr = tpidr, c->tpidrro = tpidrro, c->thread = th;
    c->excl_addr = ~0ull;
}

static void run_fiber(Fiber *f);

// ---------------------------------------------------------------- host side: switching
#ifdef _WIN32
static __thread void *t_host_self;  // this host thread as a Windows fiber
static VOID CALLBACK win_fiber_proc(LPVOID p) { run_fiber(p); }
#endif

static void *thread_fiber_main(void *p);

// Hand the host over from `from` to `to` and return when `from` runs again (its turn given back).
static void host_switch(Fiber *from, Fiber *to) {
    if (!use_threads()) {
#ifdef _WIN32
        if (!t_host_self) t_host_self = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(NULL);
        if (!from->host) from->host = t_host_self;  // (a thread's own context)
        if (!to->host) {
            to->host = CreateFiberEx(64 << 10, 256u << 20, 0, win_fiber_proc, to);
            if (!to->host) FATAL("fibers: CreateFiberEx failed (%lu)\n", (unsigned long)GetLastError());
        }
        SwitchToFiber(to->host);
        return;
#endif
    }
    pthread_mutex_lock(&g_lock);
    to->go = true;
    if (to->guest && !to->th_started) {  // (256 MB of stack, as a game thread's: kernel.c thread_start)
        to->th_started = true;
#ifdef _WIN32
        uintptr_t h = guest_thread_create(thread_fiber_main, to, 256u << 20);
        if (!h) FATAL("fibers: could not start a host thread (%lu)\n", (unsigned long)GetLastError());
        CloseHandle((HANDLE)h);
#else
        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 256ull << 20);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        int e = pthread_create(&th, &attr, thread_fiber_main, to);
        pthread_attr_destroy(&attr);
        if (e) FATAL("fibers: pthread_create failed (%d)\n", e);
#endif
    }
    pthread_cond_broadcast(&g_cv);
    while (!from->go && !from->die) pthread_cond_wait(&g_cv, &g_lock);
    from->go = false;
    bool die = from->die;
    pthread_mutex_unlock(&g_lock);
    if (die && from->guest) longjmp(from->th_exit, 1);  // (this fiber's host thread ends)
    if (from->guest) kernel_adopt_thread(from->thread);  // (as the game thread that switched here)
}

static __thread Fiber *t_thread_fiber;  // threads: the fiber this host thread runs

static void *thread_fiber_main(void *p) {
    Fiber *f = p;
    t_thread_fiber = f;
    crash_handler_install();
    pthread_mutex_lock(&g_lock);
    while (!f->go && !f->die) pthread_cond_wait(&g_cv, &g_lock);
    f->go = false;
    bool die = f->die;
    pthread_mutex_unlock(&g_lock);
    if (!die && !setjmp(f->th_exit)) {
        kernel_adopt_thread(f->thread);
        run_fiber(f);
    }
    kernel_adopt_thread(NULL);
    pthread_mutex_lock(&g_lock);  // (retired: no table holds it any more - or not yet: retire frees it)
    if (f->die) free(f);
    else f->th_gone = true;
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

// A fiber's first run: its function, with its argument, on its stack. What it returns is the fiber to go on with (0:
// the thread's own context); it never runs again.
static void run_fiber(Fiber *f) {
    Cpu *c = f->cpu, entry;
    memcpy(&entry, c, sizeof entry);
    memset(entry.x, 0, sizeof entry.x);
    entry.x[0] = f->arg;
    entry.sp = f->stack_top & ~15ull;
    load_regs(c, &entry);
    guest_call(c, f->func);
    uint64_t next = c->x[0];
    KThread *t = c->thread;
    pthread_mutex_lock(&g_lock);
    ThreadFibers *tf = thread_fibers(t, c);
    Fiber *to = next ? fiber_of(next) : &tf->self;
    if (!to || (to != &tf->self && to->state != F_READY))
        FATAL("fibers: fiber %llx ended into %llx, %s\n", (unsigned long long)f->guest, (unsigned long long)next,
              to ? "not ready" : "not a fiber");
    set_state(f, F_DONE);
    set_state(to, F_RUNNING);
    to->thread = t, to->cpu = c;
    tf->cur = to == &tf->self ? NULL : to;
    pthread_mutex_unlock(&g_lock);
    host_switch(f, to);  // (not back: a finished fiber isn't switched to; Finalize lets it go)
    FATAL("fibers: finished fiber %llx resumed\n", (unsigned long long)f->guest);
}

// ---------------------------------------------------------------- the SDK's functions
// nn::os::InitializeFiber(FiberType *fiber, FiberType *(*function)(void *), void *argument, void *stack, size_t
// stackSize, int flags)
HLE_FUNC("_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi", os_initialize_fiber) {
    uint64_t ft = c->x[0], func = c->x[1], arg = c->x[2], stack = c->x[3], size = c->x[4];
    use_threads();
    pthread_mutex_lock(&g_lock);
    Fiber *old = fiber_of(ft);
    if (old) retire(old);  // (initialized again without Finalize)
    if (g_nfibers == 1024) FATAL("fibers: more than 1024\n");
    Fiber *f = calloc(1, sizeof *f);
    g_fibers[g_nfibers++] = f;
    f->guest = ft, f->func = func, f->arg = arg, f->stack_top = stack + size;
    *(volatile uint64_t *)(uintptr_t)(ft + 0x28) = func;
    *(volatile uint64_t *)(uintptr_t)(ft + 0x30) = arg;
    *(volatile uint64_t *)(uintptr_t)(ft + 0x38) = stack;
    *(volatile uint64_t *)(uintptr_t)(ft + 0x40) = stack;
    *(volatile uint64_t *)(uintptr_t)(ft + 0x48) = size;
    *(volatile uint8_t *)(uintptr_t)(ft + 0x21) = 0;
    set_state(f, F_READY);
    int n = ++g_created, live = g_nfibers;
    pthread_mutex_unlock(&g_lock);
    if (n <= 4 || (n & (n - 1)) == 0)
        LOG("[fiber] fiber %d (%d now): %llx, function %llx, stack %llx + %#llx\n", n, live, (unsigned long long)ft,
            (unsigned long long)func, (unsigned long long)stack, (unsigned long long)size);
}

// nn::os::SwitchToFiber(FiberType *fiber): to that fiber (null: back to the thread's own context)
HLE_FUNC("_ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE", os_switch_to_fiber) {
    uint64_t target = c->x[0];
    KThread *t = c->thread;
    pthread_mutex_lock(&g_lock);
    ThreadFibers *tf = thread_fibers(t, c);
    Fiber *from = tf->cur ? tf->cur : &tf->self;
    Fiber *to = target ? fiber_of(target) : &tf->self;
    if (!to || (to != &tf->self && to->state != F_READY)) {
        pthread_mutex_unlock(&g_lock);
        FATAL("fibers: switch to %llx, %s\n", (unsigned long long)target, to ? "not ready" : "not a fiber");
    }
    if (to == from) { pthread_mutex_unlock(&g_lock); return; }
    if (to->cpu && to->cpu != c) {
        static int said;
        if (!said++) LOG("[fiber] fiber %llx goes on in another game thread than it ran in: not supported\n",
                         (unsigned long long)to->guest);
    }
    if (from->guest) set_state(from, F_READY);
    set_state(to, F_RUNNING);
    to->thread = t;
    if (!to->cpu) to->cpu = c;
    tf->cur = to == &tf->self ? NULL : to;
    pthread_mutex_unlock(&g_lock);
    memcpy(&from->regs, c, sizeof from->regs);
    host_switch(from, to);
    // back: this context's registers (whoever ran meanwhile left theirs in their own Fiber)
    load_regs(c, &from->regs);
    rt_unwind_point();  // (a reboot asked while another fiber ran: unwind from here, this thread's own stack)
}

// nn::os::FinalizeFiber(FiberType *fiber)
HLE_FUNC("_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE", os_finalize_fiber) {
    uint64_t ft = c->x[0];
    pthread_mutex_lock(&g_lock);
    Fiber *f = fiber_of(ft);
    if (f && f->state == F_RUNNING) {
        pthread_mutex_unlock(&g_lock);
        FATAL("fibers: finalize %llx while it runs\n", (unsigned long long)ft);
    }
    if (f) retire(f);
    *(volatile uint8_t *)(uintptr_t)(ft + 0x20) = 0;
    pthread_mutex_unlock(&g_lock);
}

// A reboot (kernel.c rt_unwind_point) unwinds a game thread to where it started, on its own host stack: from a
// fiber, go back to the thread's own context first, which unwinds from there (os_switch_to_fiber).
void fiber_before_unwind(void) {
    if (g_mode < 0) return;  // (no fiber ever)
    KThread *t = kernel_current_thread();
    if (!t) return;
    if (g_mode == 1 && t_thread_fiber) {
        Fiber *f = t_thread_fiber;
        pthread_mutex_lock(&g_lock);
        ThreadFibers *tf = thread_fibers(t, &t->cpu);
        tf->cur = NULL;
        tf->self.go = true;
        pthread_cond_broadcast(&g_cv);
        pthread_mutex_unlock(&g_lock);
        longjmp(f->th_exit, 1);
    }
#ifdef _WIN32
    if (g_mode == 0 && t_host_self && GetCurrentFiber() != t_host_self) {
        pthread_mutex_lock(&g_lock);
        thread_fibers(t, &t->cpu)->cur = NULL;
        pthread_mutex_unlock(&g_lock);
        SwitchToFiber(t_host_self);  // (this fiber stays where it is; the reset lets it go)
    }
#endif
}

RT_ON_RESET(fibers_reset) {
    pthread_mutex_lock(&g_lock);
    while (g_nfibers) retire(g_fibers[0]);
    for (int i = 0; i < g_nthreads; i++) free(g_threads[i]);
    g_nthreads = 0;
    g_created = 0;
    pthread_mutex_unlock(&g_lock);
}
