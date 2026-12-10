// Host layer parts macOS and Linux share (runtime/platform.h): the log file, the fatal error box, child processes.
// The rest is in runtime/platform/macos.c and linux.c; the Makefile builds this file with either.
#ifdef __linux__
#define _GNU_SOURCE
#endif
#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <ftw.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../platform.h"
#include "../launcher_cli.h"
#include "../log.h"
#include "posix.h"

// ---- log
// The session log (runtime/log.c): user/logs/origamirecomp_<date>_<time>.log in the data folder, the newest 10 kept,
// whether OrigamiRecomp was started from a desktop, Steam or a terminal (which still gets every line). The folder is
// chosen as runtime/paths.c does (rt_paths_init runs later): LARECOMP_DATA_ROOT, the starting folder when it has
// extracted/ (a source checkout, or game files set up next to the AppImage), else data_dir. (Until 2026-12-08 the
// program's own folder in that second case: inside an AppImage that is its read-only mount, so a game folder next to
// the AppImage got no log at all - issue #3.) (Until 2026-11-29: origamirecomp.log there, written only without a
// terminal, and origamirecomp.previous.log the run before - both join the others at the first start.)
const char *plat_log_path(void) { return log_path(); }

void posix_log_to_file(const char *data_dir) {
    if (prime_headless) return;  // keep the setup progress pipe on every POSIX host
    char dir[1100], cwd[1000];
    const char *env = getenv("LARECOMP_DATA_ROOT");
    struct stat st;
    if (env && *env) snprintf(dir, sizeof dir, "%s/user/logs", env);
    else if (stat("extracted", &st) == 0 && S_ISDIR(st.st_mode) && getcwd(cwd, sizeof cwd))
        snprintf(dir, sizeof dir, "%s/user/logs", cwd);
    else if (data_dir && *data_dir) snprintf(dir, sizeof dir, "%s/user/logs", data_dir);
    else return;
    log_start(dir);
}

// Fatal error without a terminal: the last FATAL / signal line of the log in a message box rather than vanishing
// (as on Windows).
void plat_fatal_notice(void) {
    const char *path = log_path();
    if (!path[0] || log_stderr_elsewhere()) return;  // (a terminal shows it)
    fflush(stderr);
    char text[1200] = "OrigamiRecomp stopped because of an error.";
    FILE *f = fopen(path, "rb");
    if (f) {
        static char tail[16384];
        fseek(f, 0, SEEK_END);
        long sz = ftell(f), from = sz > (long)sizeof tail - 1 ? sz - (long)sizeof tail + 1 : 0;
        fseek(f, from, SEEK_SET);
        size_t got = fread(tail, 1, sizeof tail - 1, f);
        tail[got] = 0;
        fclose(f);
        char *line = NULL;
        for (char *p = tail; (p = strstr(p, "FATAL: ")) != NULL; p++) line = p;
        if (!line) for (char *p = tail; (p = strstr(p, "*** ")) != NULL; p++) line = p;
        if (line) {
            char *end = strchr(line, '\n');
            if (end) *end = 0;
            snprintf(text, sizeof text, "OrigamiRecomp stopped because of an error:\n\n%.600s", line);
#ifdef __linux__
            if (strstr(line, "Vulkan") || strstr(line, "VK_") || strstr(line, "vk")) {
                size_t l = strlen(text);
                snprintf(text + l, sizeof text - l, "\n\nOrigamiRecomp needs a graphics driver with Vulkan 1.3 (Mesa "
                         "RADV / ANV, or NVIDIA's): update your distribution's graphics drivers.");
            }
#endif
        }
    }
    size_t l = strlen(text);
    snprintf(text + l, sizeof text - l, "\n\nDetails: %s", path);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "OrigamiRecomp", text, NULL);
}

// ---- process
// End the process at once, skipping the library teardown: as on Windows, the GPU driver's threads crashed in exit()
// while the game's threads still submitted work.
void plat_terminate(void) { _exit(0); }

// Exported symbols only (Linux links with -rdynamic); frames in the generated code are left to the caller, which maps
// them to guest functions (runtime/dispatch.c).
const char *plat_symbol(uint64_t pc, uint64_t *offset) {
    Dl_info di = {0};
    if (!dladdr((void *)(uintptr_t)pc, &di) || !di.dli_sname) return NULL;
    if (offset) *offset = pc - (uint64_t)(uintptr_t)di.dli_saddr;
    return di.dli_sname;
}

// (no other thread's stack here: the freeze watch logs where the loop was, without one)
PlatThread plat_thread_current(void) { return NULL; }
int plat_thread_stack(PlatThread t, uint64_t *pcs, int max) { (void)t, (void)pcs, (void)max; return 0; }

void plat_pc_name(uint64_t pc, char *buf, size_t n) {
    Dl_info di = {0};
    if (dladdr((void *)(uintptr_t)pc, &di) && di.dli_fname) {
        const char *b = strrchr(di.dli_fname, '/');
        snprintf(buf, n, "%s+%llx", b ? b + 1 : di.dli_fname, (unsigned long long)(pc - (uint64_t)(uintptr_t)di.dli_fbase));
    } else {
        snprintf(buf, n, "%llx", (unsigned long long)pc);
    }
}

// ---- child processes
extern char **environ;

PlatProc plat_spawn(const char *const argv[], const char *log_path, bool append_log) {
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, log_path ? log_path : "/dev/null",
                                     O_WRONLY | O_CREAT | (append_log ? O_APPEND : O_TRUNC), 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_t at;  // (its own process group: plat_proc_kill ends what it starts, e.g. a compiler's own child)
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&at, 0);
    pid_t pid;
    int rc = posix_spawn(&pid, argv[0], &fa, &at, (char *const *)argv, environ);
    posix_spawnattr_destroy(&at);
    posix_spawn_file_actions_destroy(&fa);
    return rc ? 0 : (PlatProc)pid;
}

void plat_proc_kill(PlatProc p) {
    kill(-(pid_t)p, SIGKILL);
    waitpid((pid_t)p, NULL, 0);
}

int plat_proc_wait(PlatProc p, bool block) {
    int st = 0;
    pid_t r = waitpid((pid_t)p, &st, block ? 0 : WNOHANG);
    if (r == 0) return -1;
    if (r < 0) return 255;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 255;
}

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb, (void)flag, (void)ftw;
    return remove(path);
}
bool plat_remove_tree(const char *dir) { return nftw(dir, rm_entry, 16, FTW_DEPTH | FTW_PHYS) == 0; }
bool plat_replace_file(const char *from, const char *to) { return rename(from, to) == 0; }

void plat_mem_describe(uint64_t addr, char *buf, size_t n) { (void)addr; if (n) *buf = 0; }
