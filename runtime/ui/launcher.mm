// Start screen, shown before the game boots (user 2026-10-08, styled after Dusklight's launcher; TTYD's stage since
// 2026-11-29 - theme.h, the curtains and the game's own pictures below): PLAY, SETTINGS, QUIT, game-files status at
// the lower left. Nothing of the game ships
// with OrigamiRecomp: on first launch the user picks the folder with their own game files (v1.0.1), we check the main
// module's build id, copy the files and build the game's data image; PLAY stays disabled until that worked. The
// background is the game's opening movie (the storybook, from the user's files), on a loop.
//
// Skipped with --play, LARECOMP_NO_LAUNCHER=1, or any scripted test run (LARECOMP_INPUT): tests boot straight in.
// The in-game menu's "Quit to Start Screen" comes back here without leaving the process (runtime/main.c reboots the game).
#include <SDL3/SDL.h>
#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <algorithm>
#include <atomic>
#include <thread>

#include "imgui.h"
#include "imgui_internal.h"  // (SetKeyOwner)
#include "option_rows.h"
#include "osk.h"
#include "theme.h"
#include "imgui_impl_vulkan.h"
#include "imgui_impl_sdl3.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include "platform.h"
#include "paths.h"
#include "gamebuild.h"
#include "launcher_cli.h"
#include "gamelib.h"
#include "romfs_build.h"
#include "nup.h"
#include "saveimport.h"
#include "save_sync.h"
#include "settings.h"
#include "update.h"
#include "input_bind.h"
#include "game_art.h"
void controls_bindings_draw(float scale);  // ui/controls_ui.mm
void ui_window_init(void);
SDL_Window *ui_window(void);
// runtime/nvn/vulkan: window frames and ImGui plumbing
bool vk_frame_begin(const float clear[4]);
void vk_frame_end(const char *shot_path);
void *vk_frame_cmd(void);
bool vk_imgui_backend_init(void);
void vk_imgui_backend_shutdown(void);
uint64_t vk_imgui_texture_rgba(const void *rgba, int w, int h);
void vk_imgui_texture_update(uint64_t id, const void *rgba, int w, int h);
void vk_imgui_texture_free(uint64_t id);
void vk_preload_start(void);  // runtime/nvn/vulkan/exec.c: Video > Pre-load shaders
bool vk_preload_progress(int *done, int *total);
void vk_preload_seed_progress(int *done, int *total);  // (its first step: the shipped shader list's programs found)
void vk_log_window_event(const SDL_Event *e, bool start_screen);  // ([window] lines)
}

// ---- freeze watch: the start screen's loop says which step it's in, and a thread logs a [stall] line when one step
// takes over 250 ms (which step, how long, and on Windows the main thread's stack), then how long it took once it
// goes on. A player's start screen froze for good after they minimized it, and its log said nothing (issue #1).
static std::atomic<const char *> g_ls_step{nullptr};  // (nullptr: not on the start screen)
static std::atomic<uint64_t> g_ls_since{0};           // when that step began (plat_now_ns)
static void ls_step(const char *s) {
    g_ls_since.store(plat_now_ns());  // (before the step: the watch reads the step first)
    g_ls_step.store(s);
}

static void ls_watch_start(void) {
    static bool started;
    if (started) return;
    started = true;
    static PlatThread main_thread = plat_thread_current();
    std::thread([] {
        const uint64_t limit = 250000000ull;
        int logged = 0;
        uint64_t stuck_since = 0;  // (the start of the step reported stuck; 0: none)
        const char *stuck_step = nullptr;
        for (;;) {
            plat_sleep_until_ns(plat_now_ns() + 50000000ull);
            const char *s = g_ls_step.load();
            uint64_t since = g_ls_since.load(), now = plat_now_ns();
            if (stuck_since && (since != stuck_since || !s)) {
                fprintf(stderr, "[stall] start screen went on after about %.0f ms (%s)\n", (now - stuck_since) / 1e6, stuck_step);
                stuck_since = 0;
            }
            if (!s || stuck_since || since > now || now - since < limit || logged >= 20) continue;
            stuck_since = since, stuck_step = s;
            uint64_t pcs[32];
            int n = plat_thread_stack(main_thread, pcs, 32);
            std::string stack;
            for (int i = 0; i < n; i++) {
                char b[128];
                plat_pc_name(pcs[i], b, sizeof b);
                stack += i ? ", " : "; main thread: ";
                stack += b;
            }
            fprintf(stderr, "[stall] start screen stuck %s for %.0f ms so far%s\n", s, (now - since) / 1e6, stack.c_str());
            if (++logged == 20) fprintf(stderr, "[stall] (no more start screen stall lines this session)\n");
        }
    }).detach();
}

static const uint8_t BUILD_ID[8] = {0xe7, 0x43, 0x95, 0xf0, 0x66, 0xfd, 0x8c, 0xcb};  // Paper Mario: The Origami King v1.0.1 main
// The release tag this build is (also names the release files; Makefile / tools/bundle_macos.sh / make_dmg.sh read
// it): v<major>.<minor>.<patch>; playtest builds add a letter (v0.1.0a). The start screen asks GitHub for the newest
// release (runtime/update.c).
#define LARECOMP_VERSION "v0.1.6a"
extern "C" const char *rt_version(void) { return LARECOMP_VERSION; }  // (the log's first line: runtime/main.c)
extern "C" void input_gamecube_update(void);  // runtime/hle/input.c
// The project's Discord server (the README's invite): the start screen's DISCORD. Chat and news only - bug reports go
// on GitHub Issues (Settings: Report a bug)
#define DISCORD_INVITE "https://discord.gg/RKHtppyDE9"  // (empty: the start screen shows no DISCORD)
// Where players can support the project (the README's Buy Me a Coffee badge): the start screen's BUY ME A COFFEE
#define SUPPORT_URL "https://buymeacoffee.com/rengar"

// "Alpha 1" / "Beta 2" / "Version 1.0.0"
static std::string tag_label(const std::string &t) {
    int n;
    char end;
    if (sscanf(t.c_str(), "alpha_%d%c", &n, &end) == 1) return "Alpha " + std::to_string(n);
    if (sscanf(t.c_str(), "beta_%d%c", &n, &end) == 1) return "Beta " + std::to_string(n);
    return "Version " + (t.size() > 1 && t[0] == 'v' ? t.substr(1) : t);
}

// ------------------------------------------------------------------ game files
static std::string g_root;  // extracted game: <root>/exefs, <root>/romfs

static bool file_exists(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

// The copied game files alone ("" = there), without the game code built from them
static std::string check_copied_files(const std::string &root) {
    FILE *f = fopen((root + "/exefs/main").c_str(), "rb");
    if (!f) return "No game files";
    uint8_t id[8] = {0};
    fseek(f, 0x40, SEEK_SET);
    size_t n = fread(id, 1, 8, f);
    fclose(f);
    if (n != 8 || memcmp(id, BUILD_ID, 8)) return "Wrong game version (needs v1.0.1)";
    if (!file_exists(root + "/romfs/mobj")) return "Game data missing";
    return "";
}

// The game's own data files all in a romfs folder (runtime/romfs_files.h; 9959 stat calls, so not every frame): "" =
// yes, else how many are missing, with the first few (issue #34: a romfs 20 files short crashed as the game started)
static std::string missing_game_data(const std::string &romfs) {
    struct Ctx { std::string names; int n; } c = {"", 0};
    int missing = romfs_check_files(romfs.c_str(), NULL, [](void *p, const char *path, long long have, unsigned long long) {
        Ctx *c = (Ctx *)p;
        if (have >= 0 || c->n++ >= 3) return;
        c->names += (c->names.empty() ? "" : ", ") + std::string(path);
    }, &c);
    if (!missing) return "";
    return std::to_string(missing) + " of the game's " + std::to_string(romfs_game_file_count()) + " files missing: " +
           c.names + (missing > 3 ? "..." : "");
}

static const char *const FILES_INCOMPLETE = "Game files incomplete";  // (check_game_files)

// "" = ready to play, else what is wrong (detail: for FILES_INCOMPLETE, which files)
static std::string check_game_files(const std::string &root, std::string *detail = NULL) {
    std::string why = check_copied_files(root);
    if (why.empty()) {
        std::string m = missing_game_data(root + "/romfs");
        if (!m.empty()) {
            if (detail) *detail = m;
            return FILES_INCOMPLETE;
        }
    }
    if (why.empty() && !gamelib_present(root.c_str())) return "Game code not built yet";
    return why;
}

// v0.0.7 - v0.0.10 could set up from a game package (NSP / XCI), its game data read from the package as the game
// played. That's gone: what such a setup left (romfs.src, which said how to read the package) is deleted, and the start
// screen asks for the extracted folders instead. true: there was one.
static bool remove_package_setup(void) {
    bool had = false;
    for (const char *n : {"romfs.src", "romfs.src.tmp"})
        if (file_exists(g_root + "/" + n)) {
            had = true;
            if (rt_remove_game_file(g_root.c_str(), n)) fprintf(stderr, "[launcher] removed %s (a game package setup)\n", n);
        }
    return had;
}

// Updates keep the game files: in the same data root (macOS, Linux; on Windows a copy unpacked over the earlier one)
// only the game code is built again, by itself on the start screen (an update changes what it's built from); a
// Windows copy unpacked into another folder takes an earlier copy's files instead (paths.h rt_earlier_copies), and
// its saves and settings.
static std::string g_earlier;  // that copy's data root ("" = none: this one has game files, or there's none)
static void find_earlier_copy(void) {
    g_earlier.clear();
    if (check_copied_files(g_root) != "No game files") return;
    char roots[8][1100];
    int n = rt_earlier_copies(roots, 8);
    for (int i = 0; i < n && g_earlier.empty(); i++)
        if (check_copied_files(std::string(roots[i]) + "/extracted").empty()) g_earlier = roots[i];
}

static std::string parent_dir(const std::string &p) {
    size_t i = p.find_last_of("/\\");
    return i == std::string::npos ? "." : p.substr(0, i);
}

// ------------------------------------------------------------------ setup (background thread)
// The player brings their own game files: a folder holding exefs/ and romfs/. They're copied into the data root (APFS
// clones / hard links where the file system allows); the game reads romfs/ in place (runtime/services/fs.c).
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static std::string g_src;           // the picked folder
static std::string g_job;           // current setup step / result for the status line
static std::string g_job_hint;      // a failure: what to do about it (shown under it)
static bool g_busy, g_job_failed;
static bool g_confirm_delete;       // game-files page: "Delete the game files?" shown

static void set_job(const std::string &s, bool failed = false, const std::string &hint = "") {
    pthread_mutex_lock(&g_lock);
    g_job = s;
    g_job_failed = failed;
    g_job_hint = hint;
    pthread_mutex_unlock(&g_lock);
}

// Setup failures: a short headline and what to do next (also LARECOMP_LAUNCHER_SHOT=<f>:fail<1-11>, screenshots);
// detail: which files, after the hint
enum { FAIL_NOT_FOUND = 1, FAIL_UNUSABLE, FAIL_COPY, FAIL_VERSION, FAIL_MISSING, FAIL_BUILD, FAIL_NO_EXEFS, FAIL_NO_ROMFS,
       FAIL_PACKAGE, FAIL_BUILD_ALL_CORES, FAIL_CUT_SHORT, FAIL_COUNT };
static void set_failure(int k, const std::string &detail = "") {
    static const char *const head[] = {"", "No game files found in that folder", "Those files can't be used",
                                       "Setup didn't finish", "Wrong version of the game", "Game files incomplete",
                                       "The game code didn't build", "Found the romfs, but no exefs",
                                       "Found the exefs, but no romfs", "That game package can't be read",
                                       "The game code didn't build", "Setup didn't finish last time"};
    static const char *const hint[] = {
        "",
        "Choose the folder that holds the game's extracted exefs and romfs folders.",
        "Game packages (NSP, XCI) can't be used: choose the folder that holds the game's extracted exefs and romfs "
        "folders, or a .nup package of the game.",
        "Make sure there's about 16 GB free and try again.",
        "OrigamiRecomp needs version 1.0.1 of the game: install its update (in Ryujinx: right-click the game, Manage "
        "Title Updates) before extracting the game's data.",
        "Some of the game's files are missing. Extract the game's romfs again (in Ryujinx: right-click the game, "
        "Extract Data -> RomFS) and choose that folder.",
        "Make sure there's about 2 GB free and try again. If it keeps happening, report it on GitHub.",
        // (issue #8: a romfs alone chosen, "no game files" didn't say what was missing)
        "The game's code is in its exefs folder (main, main.npdm), extracted apart from the romfs: in Ryujinx, "
        "right-click the game, Extract Data -> ExeFS. Put the exefs and romfs folders side by side and choose either "
        "one, or the folder holding both.",
        "The game's data is in its romfs folder (with folders like map, mobj and sound inside), extracted apart from "
        "the exefs: in Ryujinx, right-click the game, Extract Data -> RomFS. Put the exefs and romfs folders side by "
        "side and choose either one, or the folder holding both.",
        "It may be incomplete or damaged: copy it again, or choose the folder with the game's extracted exefs and "
        "romfs instead.",
        // (all cores at full load: what an unstable processor fails under - build_game_code)
        "Setup used all of your processor's cores, which some PCs can't keep up. Turn off \"Use all processor cores\" "
        "and set up again: it takes longer but is easier on the processor. If it still fails, make sure there's about "
        "2 GB free, and report it on GitHub.",
        "Setup was cut short while it was using all of your processor's cores. If your PC froze, restarted or shut "
        "down, turn off \"Use all processor cores\" and set up again: it takes longer but is easier on the processor."};
    static_assert(sizeof head / sizeof *head == FAIL_COUNT && sizeof hint / sizeof *hint == FAIL_COUNT, "a line each");
    if (k >= 1 && k < FAIL_COUNT) set_job(head[k], true, detail.empty() ? hint[k] : std::string(hint[k]) + " (" + detail + ")");
}

static bool is_dir(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// exefs: the folder with main and main.npdm; romfs: the folder with mobj (one of the game's data folders). Found
// in the picked folder or a few levels below it (some folder layouts nest them). unusable: game packages there (NSP,
// XCI, NSZ, XCZ, NCA), which OrigamiRecomp doesn't read.
static void find_game(const std::string &dir, int depth, std::string &exefs, std::string &romfs, bool &unusable) {
    if (depth > 4 || (!exefs.empty() && !romfs.empty())) return;
    if (exefs.empty() && file_exists(dir + "/main") && file_exists(dir + "/main.npdm")) exefs = dir;
    if (romfs.empty() && is_dir(dir + "/mobj")) romfs = dir;
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    std::vector<std::string> sub;
    while (struct dirent *e = readdir(d)) {
        std::string n = e->d_name;
        if (n[0] == '.') continue;
        std::string ext = n.size() > 4 ? n.substr(n.size() - 4) : "";
        for (auto &ch : ext) ch = (char)tolower((unsigned char)ch);
        if (ext == ".xci" || ext == ".nsp" || ext == ".nca" || ext == ".nsz" || ext == ".xcz") unusable = true;
        if (n != "mobj" && is_dir(dir + "/" + n)) sub.push_back(dir + "/" + n);
    }
    closedir(d);
    std::sort(sub.begin(), sub.end());
    for (auto &s : sub) find_game(s, depth + 1, exefs, romfs, unusable);
}

// The ExeFS's own files (main, main.npdm, rtld, sdk, subsdk0-9): an exefs and a romfs extracted into one folder are
// told apart by them (issue #25: setup copied the whole folder as both, 7 GB twice where nothing is shared)
static bool is_exefs_file(const char *n, bool dir) {
    return !dir && (!strcmp(n, "main") || !strcmp(n, "main.npdm") || !strcmp(n, "rtld") || !strcmp(n, "sdk") ||
                    (!strncmp(n, "subsdk", 6) && n[6] >= '0' && n[6] <= '9' && !n[7]));
}
static bool not_exefs_file(const char *n, bool dir) { return !is_exefs_file(n, dir); }

static bool build_id_ok(const std::string &main_path) {
    FILE *f = fopen(main_path.c_str(), "rb");
    if (!f) return false;
    uint8_t id[8] = {0};
    fseek(f, 0x40, SEEK_SET);
    size_t n = fread(id, 1, 8, f);
    fclose(f);
    return n == 8 && !memcmp(id, BUILD_ID, 8);
}

// progress (the overlay's bar): the romfs copy (bytes)
static std::atomic<unsigned long long> g_done, g_total;
// The bar: copying is a tenth, building the game code (runtime/gamebuild.c) the rest (the two can run at once)
static std::atomic<unsigned long long> g_phase_base;
static std::atomic<float> g_build_frac{-1};  // -1: not building
static std::atomic<bool> g_copy_skipped;                  // (only the game code to build: the bar is all of that)
static std::atomic<float> g_copy_share{0.1f};            // (1: an earlier copy's game code is used, nothing to build)
// what the setup does, for the overlay's words: from the player's folder, the game code again after an update, an
// earlier copy's files (find_earlier_copy, or such a folder picked)
enum { SETUP_NEW, SETUP_UPDATE, SETUP_EARLIER };
static std::atomic<int> g_setup_kind{SETUP_NEW};
static void setup_progress(uint64_t done, uint64_t) { g_done = g_phase_base + done; }
static void build_progress(double f, const char *step) {
    g_build_frac = (float)f;
    static const char *last;
    if (step != last) last = step, set_job(step);
}
static float extract_progress(void) {  // (the copy and the build can run at once: copy_romfs)
    unsigned long long t = g_total, d = g_done;
    float s = g_copy_share, b = g_build_frac < 0 ? 0 : g_build_frac.load();
    float copied = t ? (float)((double)d / (double)t) : g_build_frac >= 0 ? 1 : 0;
    float f = g_copy_skipped ? b : s * copied + (1 - s) * b;
    return f < 0 ? 0 : f > 0.99f ? 0.99f : f;
}

// Builds the game code from the copied files (a few minutes); false = failed (the job line says so).
// Compiles at once, a GB of RAM each with 2 left over: with "Use all processor cores" (on by default: the Setup page,
// Settings > Prelaunch) one per logical core else half of them, about
// one per physical core, at most 16: every core at full load for minutes is what brings down a PC with an unstable CPU
// (2026-10-31, an i9-14900K on a 2023 BIOS: 32 compiles, corrected machine-check errors all through, then a fatal one
// and a reboot, twice), and the PC stays usable meanwhile. LARECOMP_BUILD_JOBS=<n> sets it.
// A build on all cores leaves ALL_CORES_MARK until it ends or OrigamiRecomp quits: still there at the next start, that
// setup was cut short (a crash, a freeze, a restart), and the start screen says to turn the option off instead of
// setting up again by itself; a headless setup (--prepare) takes half the cores that once.
static const char *const ALL_CORES_MARK = ".origamirecomp-setup-all-cores";  // (in the data root)
static void remove_all_cores_mark(void) { remove(ALL_CORES_MARK); }
static bool g_half_cores_once;  // (--prepare after a setup on all cores was cut short)
static std::string g_prepare_source;  // headless setup's validated source
static bool note_setup_source(void) {
    if (g_prepare_source.empty()) return true;
    FILE *f = fopen(".origamirecomp-setup-source.tmp", "wb");
    if (!f) return false;
    bool ok = fwrite(g_prepare_source.data(), 1, g_prepare_source.size(), f) == g_prepare_source.size();
    ok = fclose(f) == 0 && ok;
    return ok && plat_replace_file(".origamirecomp-setup-source.tmp", ".origamirecomp-setup-source");
}

static bool build_game_code(void) {
    // Only record a source after its staged files passed validation. A failed pick must never certify old files.
    if (!note_setup_source()) { set_failure(FAIL_COPY); return false; }
    int cores = SDL_GetNumLogicalCPUCores(), ram_gb = SDL_GetSystemRAM() / 1024;
    const char *e = getenv("LARECOMP_BUILD_JOBS");
    bool all = g_settings.setup_all_cores && !g_half_cores_once && !e;
    int jobs = all ? cores : cores / 2 > 16 ? 16 : cores / 2;
    if (jobs > ram_gb - 2) jobs = ram_gb - 2;
    if (e) jobs = atoi(e);
    if (jobs < 1) jobs = 1;
    fprintf(stderr, "[launcher] game code: %d compiles at once (%s; %d logical cores, %d GB of RAM)\n", jobs,
            e ? "LARECOMP_BUILD_JOBS" : all ? "all processor cores" : "half the processor cores", cores, ram_gb);
    remove_all_cores_mark();  // (an earlier setup's, cut short: this one is under way)
    if (all) {
        static bool registered;
        if (!registered) registered = true, atexit(remove_all_cores_mark);  // (quitting mid-setup isn't a crash)
        if (FILE *f = fopen(ALL_CORES_MARK, "wb")) fprintf(f, "%d compiles\n", jobs), fclose(f);
    }
    GameBuildOpts o = {build_progress, jobs};
    char why[256] = "";
    g_build_frac = 0;
    bool ok = gamebuild_run(g_root.c_str(), &o, why, sizeof why);
    if (all) remove_all_cores_mark();
    if (!ok) {
        fprintf(stderr, "[launcher] game code: %s\n", why);
        set_failure(all ? FAIL_BUILD_ALL_CORES : FAIL_BUILD);
    }
    return ok;
}

// A romfs copied into this copy's (the exefs first, by the caller); with build, the game code built meanwhile: the
// generator reads only the exefs, and the copy is disk work while the build is processor work, so a setup takes about as
// long as the build alone (the copy is seconds from an NVMe drive, minutes from a hard disk or an SD card).
// false = failed (the job line says which).
static bool copy_romfs(const std::string &from, bool (*keep)(const char *, bool), bool build) {
    struct Copy {
        std::string from, to;
        bool (*keep)(const char *, bool);
        bool ok;
        std::atomic<bool> done;
    } c{from, g_root + "/romfs", keep, false, {false}};
    auto run = [](void *p) -> void * {
        Copy *c = (Copy *)p;
        uint64_t t0 = plat_now_ns();
        c->ok = romfs_copy_tree_filtered(c->from.c_str(), c->to.c_str(), setup_progress, c->keep);
        fprintf(stderr, "[launcher] romfs %s in %.1f s (%.1f GB)\n", c->ok ? "copied" : "copy failed",
                (double)(plat_now_ns() - t0) / 1e9, (double)g_done / 1e9);
        c->done = true;
        return NULL;
    };
    pthread_t th;
    bool apart = build && pthread_create(&th, NULL, run, &c) == 0;
    if (!apart) run(&c);  // (no thread: one after the other)
    bool built = !build || ((apart || c.ok) && build_game_code());
    if (apart) {
        if (built && !c.done) set_job("Copying the game files...");  // (the build done first: a slow disk)
        pthread_join(th, NULL);
    }
    if (!c.ok) {
        set_failure(FAIL_COPY);
        return false;
    }
    return built;  // (else build_game_code said why)
}

// The game files of another copy (an earlier version's game dir, `from`) as they were set up there: hard links where
// the file system allows (no second copy; that copy stays as it was), and its game code when this build can load it.
// (Not an older version's romfs.bin: the game reads romfs/ itself.)
static bool take_copy(const std::string &from) {
    g_setup_kind = SETUP_EARLIER;
    std::string lib = from + "/" GAMELIB_NAME;
    bool reuse_code = gamelib_current(lib.c_str());
    g_copy_share = reuse_code ? 1.0f : 0.1f;
    rt_remove_game_files(g_root.c_str());  // (an interrupted setup's)
    mkdir(g_root.c_str(), 0755);
    unsigned long long rbytes = romfs_dir_bytes((from + "/romfs").c_str());
    g_total = rbytes;
    set_job("Bringing over your game files...");
    fprintf(stderr, "[launcher] game files from %s%s\n", from.c_str(), reuse_code ? " (game code too)" : "");
    if (!romfs_copy_tree((from + "/exefs").c_str(), (g_root + "/exefs").c_str(), NULL)) {
        set_failure(FAIL_COPY);
        return false;
    }
    if (!copy_romfs(from + "/romfs", NULL, !reuse_code)) return false;
    g_phase_base = rbytes, g_done = rbytes;
    if (!reuse_code) return true;  // (built meanwhile)
    if (romfs_copy_file(lib.c_str(), (g_root + "/" GAMELIB_NAME).c_str(), NULL) &&
        romfs_copy_file((lib + ".id").c_str(), (g_root + "/" GAMELIB_NAME ".id").c_str(), NULL))
        return true;
    g_copy_share = 0.1f;
    return build_game_code();
}

// A .nup game package (runtime/nup.c: the game's files packed, nothing encrypted) chosen instead of the folders: its
// v1.0.1 title's exefs and romfs unpacked into OrigamiRecomp's copy, as a folder's are copied, then the same checks
static void nup_progress(uint64_t done, uint64_t total) { g_total = total, g_done = done; }
static bool take_package(const std::string &path) {
    rt_remove_game_files(g_root.c_str());  // (an earlier or interrupted setup's; removes the folder too)
    mkdir(g_root.c_str(), 0755);
    set_job("Unpacking the game package...");
    fprintf(stderr, "[launcher] game files from the package %s\n", path.c_str());
    char why[300] = "";
    int r = nup_extract(path.c_str(), BUILD_ID, sizeof BUILD_ID, (g_root + "/exefs").c_str(), (g_root + "/romfs").c_str(),
                        nup_progress, why, sizeof why);
    if (r != NUP_OK) {
        fprintf(stderr, "[launcher] the package: %s\n", why);
        set_failure(r == NUP_VERSION ? FAIL_VERSION : r == NUP_WRITE ? FAIL_COPY : FAIL_PACKAGE, why);
        return false;
    }
    std::string m = missing_game_data(g_root + "/romfs");
    if (!m.empty()) { set_failure(FAIL_MISSING, m); return false; }
    g_phase_base = g_total.load(), g_done = g_total.load();
    return build_game_code();
}

// The one .nup package in a folder, top level ("" = none, or more than one)
static std::string package_in(const std::string &dir) {
    DIR *d = opendir(dir.c_str());
    if (!d) return "";
    std::string found;
    int n = 0;
    while (struct dirent *e = readdir(d)) {
        std::string name = e->d_name, path = dir + "/" + name;
        if (name[0] != '.' && !is_dir(path) && nup_is_package(path.c_str())) found = path, n++;
    }
    closedir(d);
    return n == 1 ? found : "";
}

static void prepare_game(void) {
    std::string src;
    pthread_mutex_lock(&g_lock);
    src = g_src;
    pthread_mutex_unlock(&g_lock);
    g_done = 0, g_total = 0, g_phase_base = 0, g_build_frac = -1, g_copy_skipped = false, g_copy_share = 0.1f;
    g_setup_kind = SETUP_NEW;
    std::string exefs, romfs;
    bool unusable = false;  // (game packages rather than its files)
    if (src.empty() && check_copied_files(g_root).empty()) {  // copied already (an update needs new game code)
        {
            std::string detail;  // (short of files: no use building the game code for them)
            if (check_game_files(g_root, &detail) == FILES_INCOMPLETE) { set_failure(FAIL_MISSING, detail); goto done; }
        }
        g_copy_skipped = true;
        if (file_exists(g_root + "/" GAMELIB_NAME ".id")) g_setup_kind = SETUP_UPDATE;  // (else a first setup cut short)
        if (!build_game_code()) goto done;
        goto check;
    }
    if (src.empty() && !g_earlier.empty()) {  // none here, an earlier copy's (find_earlier_copy)
        if (!take_copy(g_earlier + "/extracted")) goto done;
        goto check;
    }
    if (!src.empty() && !is_dir(src)) {  // a file chosen: a game package
        if (!nup_is_package(src.c_str())) { set_failure(FAIL_UNUSABLE); goto done; }
        if (!take_package(src)) goto done;
        goto check;
    }
    set_job("Looking for the game files...");
    find_game(src, 0, exefs, romfs, unusable);
    if (exefs.empty() && romfs.empty()) {  // no folders there, but a package (.nup)
        std::string pkg = package_in(src);
        if (!pkg.empty()) {
            if (!take_package(pkg)) goto done;
            goto check;
        }
    }
    // one of the two chosen itself (romfs/ or exefs/): the other is usually beside it (not another game's beside it)
    if (exefs.empty() != romfs.empty()) {
        std::string e = exefs, r = romfs;
        bool u = false;
        find_game(parent_dir(src), 3, e, r, u);
        if (exefs.empty() && !e.empty() && build_id_ok(e + "/main")) exefs = e;
        if (romfs.empty()) romfs = r;
    }
    if (exefs.empty() || romfs.empty()) {
        set_failure(unusable && exefs.empty() && romfs.empty() ? FAIL_UNUSABLE : exefs.empty() && !romfs.empty() ? FAIL_NO_EXEFS :
                    romfs.empty() && !exefs.empty() ? FAIL_NO_ROMFS : FAIL_NOT_FOUND);
        goto done;
    }
    if (!build_id_ok(exefs + "/main")) { set_failure(FAIL_VERSION); goto done; }
    {
        std::string m = missing_game_data(romfs);  // (the chosen romfs short of files: said before copying any)
        if (!m.empty()) { set_failure(FAIL_MISSING, m); goto done; }
    }
    {
        // (the picked folder can't be OrigamiRecomp's own copy: setting up again deletes that first)
        char a[4096], b[4096];
        mkdir(g_root.c_str(), 0755);
        if (realpath(exefs.c_str(), a) && realpath(g_root.c_str(), b) && !strncmp(a, b, strlen(b)) &&
            (a[strlen(b)] == '/' || a[strlen(b)] == '\\' || !a[strlen(b)])) {
            set_failure(FAIL_NOT_FOUND);
            goto done;
        }
        // another OrigamiRecomp's folder picked (an earlier version unpacked elsewhere): its files as set up there, and its
        // saves where this copy has none (its settings were read already: the window's)
        std::string dir = parent_dir(exefs);
        if (parent_dir(romfs) == dir && check_copied_files(dir).empty()) {
            if (!take_copy(dir)) goto done;
            rt_copy_saves(parent_dir(dir).c_str(), false);
            goto check;
        }
        rt_remove_game_files(g_root.c_str());  // (an earlier or interrupted setup's; removes the folder too)
        mkdir(g_root.c_str(), 0755);
        unsigned long long rbytes = romfs_dir_bytes(romfs.c_str());
        g_total = rbytes;
        set_job("Copying the game files...");
        char re[4096], rr[4096];  // (the exefs and romfs extracted into one folder: each copy only its own files)
        bool one = realpath(exefs.c_str(), re) && realpath(romfs.c_str(), rr) && !strcmp(re, rr);
        if (one) fprintf(stderr, "[launcher] the exefs and romfs are one folder: copied apart\n");
        if (!romfs_copy_tree_filtered(exefs.c_str(), (g_root + "/exefs").c_str(), NULL, one ? is_exefs_file : NULL)) {
            set_failure(FAIL_COPY);
            goto done;
        }
        if (!copy_romfs(romfs, one ? not_exefs_file : NULL, true)) goto done;  // (and the game code built meanwhile)
        g_phase_base = rbytes, g_done = rbytes;
    }
check:
    {
        std::string detail, why = check_game_files(g_root, &detail);
        if (why.empty()) set_job("Game files ready."), rt_note_copy();
        else set_failure(why.find("version") != std::string::npos ? FAIL_VERSION : FAIL_MISSING, detail);
    }
done:
    pthread_mutex_lock(&g_lock);
    g_busy = false;
    pthread_mutex_unlock(&g_lock);
}

static void *extract_thread(void *) {
    prepare_game();
    return NULL;
}

extern "C" bool prime_game_ready(const char *root) { return check_game_files(root).empty(); }

// Reuse the UI's setup state and progress, but never initialize its SDL window, Vulkan, audio or dialogs.
static std::string setup_source(const char *source) {
    std::string path = source ? source : "", result = std::to_string(path.size()) + ":" + path + "\n";
    struct stat st;
    const char *names[] = {"", "/exefs/main", "/exefs/sdk", "/exefs/main.npdm", "/main", "/sdk", "/main.npdm"};
    for (const char *name : names)
        if (!path.empty() && !stat((path + name).c_str(), &st))
            result += std::string(name) + ":" + std::to_string((long long)st.st_size) + ":" +
                      std::to_string((long long)st.st_mtime) + "\n";
    return result + "0:\n0:\n";  // (two empty fields: a stamp written by an earlier version still matches)
}

extern "C" int prime_prepare(const char *source) {
    g_root = "extracted";
    g_src = source ? source : "";
    g_job_failed = false;
    g_job.clear();
    g_job_hint.clear();
    remove_package_setup();
    if (file_exists(ALL_CORES_MARK)) {  // (no one to ask here: half of them, once - build_game_code)
        remove_all_cores_mark();
        g_half_cores_once = true;
        fprintf(stderr, "[launcher] the last setup, on all processor cores, didn't finish: this one uses half of them\n");
    }
    std::string stamp = setup_source(source), previous;
    if (FILE *f = fopen(".origamirecomp-setup-source", "rb")) {
        char buf[1024]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, f))) previous.append(buf, n);
        fclose(f);
    }
    if (previous == stamp && check_copied_files(g_root).empty() &&
        (!is_dir(g_root + "/romfs") || missing_game_data(g_root + "/romfs").empty())) {
        if (prime_game_ready(g_root.c_str())) {
            const char *ini = getenv("LARECOMP_SETTINGS");
            if (!ini || !*ini) ini = "user/origamirecomp.ini";
            if (!file_exists(ini)) { settings_load(); settings_save(); }
            if (!file_exists(ini)) return 1;
            return printf("progress 1.0000 Game files ready.\n") < 0 || fflush(stdout) ? 1 : 0;
        }
        g_src.clear();  // retry/rebuild game code from the already validated files
    }
    g_prepare_source = stamp;
    g_busy = true;
    pthread_t worker;
    if (pthread_create(&worker, NULL, extract_thread, NULL)) return 1;
    float last = -1;
    std::string last_job;
    uint64_t last_time = 0;
    for (;;) {
        pthread_mutex_lock(&g_lock);
        bool busy = g_busy, failed = g_job_failed;
        std::string job = g_job, hint = g_job_hint;
        pthread_mutex_unlock(&g_lock);
        float progress = extract_progress();
        uint64_t now = plat_now_ns();
        if (progress > last + 0.001f || job != last_job || now - last_time > 1000000000ull || !busy) {
            if (progress < last) progress = last;
            // A disconnected launcher's pipe means cancellation too (Linux SIGPIPE is ignored in main).
            if (printf("progress %.4f %s\n", progress, job.c_str()) < 0 || fflush(stdout))
                exit(130);  // gamebuild's atexit handler ends its subprocess groups
            last = progress, last_job = job, last_time = now;
        }
        if (!busy) {
            pthread_join(worker, NULL);
            if (failed) fprintf(stderr, "[setup] %s: %s\n", job.c_str(), hint.c_str());
            if (failed || !prime_game_ready(g_root.c_str()) || !note_setup_source()) return 1;
            const char *ini = getenv("LARECOMP_SETTINGS");
            if (!ini || !*ini) ini = "user/origamirecomp.ini";
            if (!file_exists(ini)) { settings_load(); settings_save(); }
            if (!file_exists(ini)) return 1;
            return printf("progress 1.0000 Game files ready.\n") < 0 || fflush(stdout) ? 1 : 0;
        }
        plat_sleep_until_ns(now + 100000000ull);
    }
}

// ------------------------------------------------------------------ folder dialog (SDL calls back on any thread)
// files NULL: the dialog didn't open (SDL_GetError says why). On Linux SDL's dialog is the desktop's file chooser portal
// (xdg-desktop-portal and a backend for the desktop) or else zenity: a desktop with neither got nothing at all, not
// even a log line (issue #4). It's logged and said under the rows now, with the other ways in: typing the path, or
// dropping the folder / package on the window (use_typed_source).
static const char k_pick_failed[] = "The file picker didn't open";
static void picker_failed(void) {
    const char *why = SDL_GetError();
    std::string w = why && *why ? why : "no reason given";
    fprintf(stderr, "[launcher] the file picker didn't open: %s\n", w.c_str());
#if defined(__linux__) && !defined(__ANDROID__)
    set_job(k_pick_failed, true, "Type the path in \"Or type its path\" instead, or drag the folder or package onto this "
            "window. The picker is your desktop's file chooser (xdg-desktop-portal with a backend for your desktop, "
            "such as xdg-desktop-portal-gtk or -kde) or else zenity: installing one brings it back. (" + w + ")");
#else
    set_job(k_pick_failed, true, "Type the path in \"Or type its path\" instead, or drag the folder or package onto this "
            "window. (" + w + ")");
#endif
}
static void picked_source(const std::string &path, const char *how) {
    fprintf(stderr, "[launcher] game files %s: %s\n", how, path.c_str());
    pthread_mutex_lock(&g_lock);
    g_src = path;
    if (g_job == k_pick_failed || g_job_failed) g_job.clear(), g_job_hint.clear(), g_job_failed = false;  // (a new choice)
    pthread_mutex_unlock(&g_lock);
}
static void SDLCALL picked(void *, const char *const *files, int) {
    if (!files) { picker_failed(); return; }
    if (!files[0]) { fprintf(stderr, "[launcher] the file picker closed with nothing chosen\n"); return; }
    picked_source(files[0], "chosen in the file picker");
}

// A path typed in (the "Or type its path" row) or dropped on the window: the game files folder or a .nup package.
// Spaces and quotes around it, a file:// in front (with %20 and the like) and a leading ~ are taken off. False, with
// the reason under the rows, when nothing usable is there.
static void trim_spaces(std::string &p) {
    while (!p.empty() && isspace((unsigned char)p.back())) p.pop_back();
    size_t a = 0;
    while (a < p.size() && isspace((unsigned char)p[a])) a++;
    p.erase(0, a);
}
static bool use_typed_source(std::string p, const char *how) {
    trim_spaces(p);
    if (p.size() >= 2 && (p[0] == '"' || p[0] == '\'') && p.back() == p[0]) p = p.substr(1, p.size() - 2);
    if (p.rfind("file://", 0) == 0) {
        std::string d;
        for (size_t i = 7; i < p.size(); i++) {
            if (p[i] == '%' && i + 2 < p.size() && isxdigit((unsigned char)p[i + 1]) && isxdigit((unsigned char)p[i + 2]))
                d += (char)strtol(p.substr(i + 1, 2).c_str(), NULL, 16), i += 2;
            else d += p[i];
        }
        p = d;
#ifdef _WIN32
        if (p.size() > 3 && p[0] == '/' && isalpha((unsigned char)p[1]) && p[2] == ':') p.erase(0, 1);  // (file:///D:/...)
#endif
        trim_spaces(p);
    }
    if (!p.empty() && p[0] == '~' && (p.size() == 1 || p[1] == '/' || p[1] == '\\')) {
        const char *home = getenv("HOME");
#ifdef _WIN32
        if (!home || !*home) home = getenv("USERPROFILE");
#endif
        if (home && *home) p = home + p.substr(1);
    }
    while (p.size() > 1 && (p.back() == '/' || p.back() == '\\') && !(p.size() == 3 && p[1] == ':')) p.pop_back();
    if (p.empty()) return false;
    pthread_mutex_lock(&g_lock);
    bool busy = g_busy;
    pthread_mutex_unlock(&g_lock);
    if (busy) return false;
    if (!is_dir(p) && !(file_exists(p) && nup_is_package(p.c_str()))) {
        bool there = file_exists(p);
        fprintf(stderr, "[launcher] game files %s: %s - %s\n", how, p.c_str(), there ? "not a folder or a .nup package" : "nothing there");
        set_job(there ? "That's not a folder or a .nup package" : "Nothing is at that path", true, p);
        return false;
    }
    picked_source(p, how);
    return true;
}

// ------------------------------------------------------------------ background: the game's storybook
// The opening movie's first seconds (romfs movie/opening.webm, VP9, 1600 x 900: the red storybook with the star, on a
// desk, the camera drifting): the start screen plays 0 - BG_LOOP_END s of it on a loop, muted, at 960 x 540, straight
// from the player's files, dimmed at the loop's seam (bg_seam). (PrimeRecomp copied a movie out of Prime's UI archive.)
static uint64_t g_bg;  // ImGui texture id (Vulkan descriptor set)
#define BG_TEXID ((ImTextureID)g_bg)
enum { BG_W = 960, BG_H = 540 };
static int g_bg_w, g_bg_h;
static struct {
    AVFormatContext *fmt;
    AVCodecContext *cc;
    SwsContext *sws;
    AVPacket *pkt;
    AVFrame *fr;
    int si;
    double t0, shown;  // when the loop started (seconds), the frame time on screen
    double frame;      // a frame's time (the stream's frame rate)
    std::vector<uint8_t> rgba;
} g_mv;

#define BG_LOOP_END 10.0  // (seconds: the book's cover opens at about 12)

// the movie's file in the player's romfs ("" if it isn't there)
static std::string bg_movie_file(void) {
    std::string p = g_root + "/romfs/movie/opening.webm";
    struct stat st;
    return stat(p.c_str(), &st) == 0 && st.st_size > 100000 ? p : "";
}

// how much of the movie shows (0 - 1): dimmed for the last and first half second of the loop, so its jump back
// reads as a fade
static float bg_seam(void) {
    double t = g_mv.shown < 0 ? 0 : g_mv.shown;
    float in = (float)(t / 0.5), out = (float)((BG_LOOP_END - t) / 0.5);
    float v = in < out ? in : out;
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

static void bg_close(void) {
    if (g_mv.sws) sws_freeContext(g_mv.sws);
    if (g_mv.fr) av_frame_free(&g_mv.fr);
    if (g_mv.pkt) av_packet_free(&g_mv.pkt);
    if (g_mv.cc) avcodec_free_context(&g_mv.cc);
    if (g_mv.fmt) avformat_close_input(&g_mv.fmt);
    g_mv.sws = NULL;
}

static void load_background(void) {
    bg_close();
    std::string path = bg_movie_file();
    if (path.empty() || avformat_open_input(&g_mv.fmt, path.c_str(), NULL, NULL) < 0) return;
    g_mv.si = av_find_best_stream(g_mv.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    const AVCodec *codec = g_mv.si >= 0 && avformat_find_stream_info(g_mv.fmt, NULL) >= 0
                               ? avcodec_find_decoder(g_mv.fmt->streams[g_mv.si]->codecpar->codec_id) : NULL;
    if (!codec) { bg_close(); return; }
    g_mv.cc = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(g_mv.cc, g_mv.fmt->streams[g_mv.si]->codecpar);
    if (avcodec_open2(g_mv.cc, codec, NULL) != 0) { bg_close(); return; }
    g_mv.pkt = av_packet_alloc();
    g_mv.fr = av_frame_alloc();
    g_mv.rgba.assign((size_t)BG_W * BG_H * 4, 0);
    AVStream *st = g_mv.fmt->streams[g_mv.si];
    double fps = av_q2d(st->avg_frame_rate) > 0 ? av_q2d(st->avg_frame_rate) : av_q2d(st->r_frame_rate);
    g_mv.frame = 1.0 / (fps >= 10 && fps <= 120 ? fps : 30);
    g_mv.t0 = SDL_GetTicksNS() / 1e9;
    g_mv.shown = -1;
}

// One decoded frame into g_mv.rgba (false at the end)
static bool bg_decode(double *t) {
    AVStream *st = g_mv.fmt->streams[g_mv.si];
    for (;;) {
        if (avcodec_receive_frame(g_mv.cc, g_mv.fr) == 0) {
            *t = g_mv.fr->best_effort_timestamp * av_q2d(st->time_base);
            return true;
        }
        if (av_read_frame(g_mv.fmt, g_mv.pkt) < 0) return false;
        if (g_mv.pkt->stream_index == g_mv.si) avcodec_send_packet(g_mv.cc, g_mv.pkt);
        av_packet_unref(g_mv.pkt);
    }
}

// Each start-screen frame: the movie frame for now, at most the movie's frame rate (from the start at the end)
static void bg_update(void) {
    if (!g_mv.cc) return;
    double now = SDL_GetTicksNS() / 1e9 - g_mv.t0, t = 0;
    // (the next frame from half a frame before its time: at 60 Hz a frame's own time would fall on the refresh, and
    // the timer's jitter held one and skipped the next now and then)
    if (g_mv.shown >= 0 && now < g_mv.shown + g_mv.frame / 2) return;
    bool got = false;
    for (int guard = 0; guard < 8; guard++) {  // (catch up: skip frames older than now)
        if (!bg_decode(&t) || t > BG_LOOP_END) {  // (the file's end, or the loop's)
            av_seek_frame(g_mv.fmt, g_mv.si, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(g_mv.cc);
            g_mv.t0 = SDL_GetTicksNS() / 1e9, now = 0, g_mv.shown = -1;
            continue;
        }
        got = true;
        if (t >= now - g_mv.frame / 2) break;
    }
    if (!got) return;
    g_mv.shown = t;
    g_mv.sws = sws_getCachedContext(g_mv.sws, g_mv.fr->width, g_mv.fr->height, (AVPixelFormat)g_mv.fr->format, BG_W, BG_H,
                                    AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
    uint8_t *dst[1] = {g_mv.rgba.data()};
    int dst_ls[1] = {BG_W * 4};
    sws_scale(g_mv.sws, g_mv.fr->data, g_mv.fr->linesize, 0, g_mv.fr->height, dst, dst_ls);
    if (!g_bg) g_bg = vk_imgui_texture_rgba(g_mv.rgba.data(), BG_W, BG_H);
    else vk_imgui_texture_update(g_bg, g_mv.rgba.data(), BG_W, BG_H);
    g_bg_w = BG_W, g_bg_h = BG_H;
}

// ------------------------------------------------------------------ the game's own pictures, and the festival
// From the player's romfs (runtime/game_art.h), loaded when the game files are there: the title logo in the game's
// language (ui/title/TitleLogo.bfres keeps one per language, TitleLogo.<code>.bntx), the red corner brackets the
// game's menus put around what's selected, and the title screen's five pictures of Toad Town and Peach's Castle
// (ui/title/Title.bfres, 3840 x 2160), shown one after another behind the start screen (pics_draw). Without them (no
// game files yet) the start screen draws a festival sky and the title as text.
enum { ART_LOGO, ART_CURSOR, ART_N };
static struct { uint64_t id; int w, h; } g_art[ART_N];
#define ART_TEX(i) ((ImTextureID)g_art[i].id)
enum { N_PICS = 5 };
static struct { uint64_t id; int w, h; } g_pic[N_PICS];
static GameArt g_pic_px[N_PICS];             // decoded on a thread of their own, uploaded on the next frame
static std::atomic<int> g_pic_state[N_PICS];  // 0 not asked, 1 decoding, 2 decoded, 3 on the GPU (or not there)
static std::thread g_pic_thread;
static double g_pics_t0 = -1;                 // the first picture's first frame (seconds)

static void art_load(void) {
    char logo[64];
    snprintf(logo, sizeof logo, "TitleLogo.%s.bntx/lg_UI_TitleLogo", settings_language());
    const struct { const char *file, *name; } src[ART_N] = {
        {"ui/title/TitleLogo.bfres.zst", logo},
        {"ui/cmn/Cursor.bfres.zst", "Cursor"},
    };
    if (getenv("LARECOMP_NO_GAME_ART")) return;  // (test: the start screen as it is before the game files are set up)
    uint64_t t0 = plat_now_ns();
    int got = 0;
    for (int i = 0; i < ART_N; i++) {
        if (g_art[i].id) { got++; continue; }
        GameArt a;
        if (!game_art_load((g_root + "/romfs/" + src[i].file).c_str(), src[i].name, &a)) continue;
        g_art[i].id = vk_imgui_texture_rgba(a.rgba, a.w, a.h);
        g_art[i].w = a.w, g_art[i].h = a.h;
        game_art_free(&a);
        got += g_art[i].id != 0;
    }
    fprintf(stderr, "[launcher] the game's pictures: %d of %d (%.0f ms)\n", got, ART_N, (plat_now_ns() - t0) / 1e6);
    if (g_pic_thread.joinable() || g_pic_state[0]) return;
    for (int i = 0; i < N_PICS; i++) g_pic_state[i] = 1;
    std::string title = g_root + "/romfs/ui/title/Title.bfres.zst";
    g_pic_thread = std::thread([title] {
        static const char *const names[N_PICS] = {"picture_1", "picture_2", "picture_4", "picture_5", "picture_6"};
        for (int i = 0; i < N_PICS; i++) {
            if (!game_art_load(title.c_str(), names[i], &g_pic_px[i])) memset(&g_pic_px[i], 0, sizeof g_pic_px[i]);
            g_pic_state[i] = 2;
        }
    });
}

// the pictures decoded since the last frame onto the GPU
static void pics_upload(void) {
    for (int i = 0; i < N_PICS; i++)
        if (g_pic_state[i] == 2) {
            if (g_pic_px[i].rgba) {
                g_pic[i].id = vk_imgui_texture_rgba(g_pic_px[i].rgba, g_pic_px[i].w, g_pic_px[i].h);
                g_pic[i].w = g_pic_px[i].w, g_pic[i].h = g_pic_px[i].h;
            }
            game_art_free(&g_pic_px[i]);
            g_pic_state[i] = 3;
        }
}

// The pictures behind the start screen, each PIC_S seconds, the next fading in over PIC_FADE_S; each drifts and
// grows a little while it shows (alternately to the left and the right). Cover the window, keep the aspect.
#define PIC_S 9.0
#define PIC_FADE_S 1.8
static void pic_draw(ImDrawList *dl, ImVec2 ds, int i, float age, int alpha) {
    if (!g_pic[i].id || alpha <= 0) return;
    float ia = (float)g_pic[i].w / g_pic[i].h, wa = ds.x / ds.y;
    float uw = wa > ia ? 1.0f : wa / ia, vh = wa > ia ? ia / wa : 1.0f;  // (the part of the picture the window shows)
    float z = 1.0f / (1.0f + 0.07f * age / (float)(PIC_S + PIC_FADE_S));  // (zooming in: less of it shows)
    uw *= z, vh *= z;
    float drift = (i & 1 ? 1 : -1) * (1 - z) * 0.5f;
    ImVec2 uv0(0.5f - uw / 2 + drift, 0.5f - vh / 2), uv1(0.5f + uw / 2 + drift, 0.5f + vh / 2);
    dl->AddImage((ImTextureID)g_pic[i].id, ImVec2(0, 0), ds, uv0, uv1, IM_COL32(255, 255, 255, alpha));
}

static bool pics_draw(ImDrawList *dl, ImVec2 ds) {
    pics_upload();
    int have[N_PICS], n = 0;
    for (int i = 0; i < N_PICS; i++) if (g_pic[i].id) have[n++] = i;
    if (!n) return false;
    double now = ImGui::GetTime();
    if (g_pics_t0 < 0) g_pics_t0 = now;
    double t = now - g_pics_t0;
    int k = (int)(t / PIC_S);
    float in = (float)(t - k * PIC_S);  // (seconds into this picture's turn)
    int cur = have[k % n], prev = have[(k + n - 1) % n];
    if (k > 0 && in < PIC_FADE_S && prev != cur) {  // (the last one still under it while this one fades in)
        pic_draw(dl, ds, prev, in + (float)PIC_S, 255);
        pic_draw(dl, ds, cur, in, (int)(255 * (in / PIC_FADE_S)));
    } else pic_draw(dl, ds, cur, in, 255);
    return true;
}

static void art_free(void) {
    for (auto &a : g_art) vk_imgui_texture_free(a.id), a = {};
    if (g_pic_thread.joinable()) g_pic_thread.join();
    pics_upload();
    for (int i = 0; i < N_PICS; i++) vk_imgui_texture_free(g_pic[i].id), g_pic[i] = {}, g_pic_state[i] = 0;
    g_pics_t0 = -1;
}

// The festival: a string of paper pennants across the top (Toad Town's Origami Festival is strung with them), swaying a
// little. The start screen fades in from white paper as it comes up and out to it on PLAY (curtain_open: the names are
// TTYDRecomp's stage's, whose curtains did the same).
#define CURTAIN_OPEN_S 0.9
#define CURTAIN_CLOSE_S 0.55
static double g_curtain_t0 = -1;   // the start screen's first frame (seconds)
static double g_close_t0 = -1;     // PLAY chosen: the fade to paper, then the game
static bool g_curtain_instant;     // (tests, autoplay: no fading in or out)

static float smooth01(float x) { x = x < 0 ? 0 : x > 1 ? 1 : x; return x * x * (3 - 2 * x); }

// How far the start screen has come in (0 white paper - 1 all there), now
static float curtain_open(void) {
    if (g_curtain_instant) return 1;
    double now = SDL_GetTicksNS() / 1e9;
    if (g_curtain_t0 < 0) g_curtain_t0 = now;
    float o = 1 - powf(1 - fminf((float)((now - g_curtain_t0) / CURTAIN_OPEN_S), 1), 3);  // (eases out)
    if (g_close_t0 >= 0) o = fminf(o, 1 - smooth01((float)((now - g_close_t0) / CURTAIN_CLOSE_S)));
    return o;
}

// The pennants' string sags between posts a whole number of spans across the window; a pennant every PENNANT_GAP
// along it, in the festival's colors, each a folded paper triangle (its two halves lit differently), hanging from the
// string and swaying. *height: how far down the window they reach.
static void draw_stage(ImDrawList *dl, ImVec2 ds, float s, float open, float *side_w, float *valance_h) {
    static const ImU32 colors[][2] = {  // (each: the lit half, the half in shadow)
        {IM_COL32(236, 58, 52, 255), IM_COL32(186, 34, 38, 255)},   {IM_COL32(250, 150, 40, 255), IM_COL32(210, 108, 22, 255)},
        {IM_COL32(252, 214, 60, 255), IM_COL32(214, 172, 30, 255)}, {IM_COL32(86, 196, 84, 255), IM_COL32(52, 150, 60, 255)},
        {IM_COL32(64, 160, 236, 255), IM_COL32(38, 112, 196, 255)}, {IM_COL32(150, 96, 220, 255), IM_COL32(110, 64, 176, 255)},
        {IM_COL32(244, 120, 176, 255), IM_COL32(204, 82, 140, 255)},
    };
    const float y0 = 14 * s, sag = 26 * s, gap = 46 * s, pw = 30 * s, ph = 40 * s;
    int spans = (int)fmaxf(2, roundf(ds.x / (520 * s)));
    float span = ds.x / spans, t = (float)ImGui::GetTime();
    auto string_y = [&](float x) { float f = fmodf(x, span) / span; return y0 + sag * 4 * f * (1 - f); };
    // the string: a shadow, then the cord
    for (int pass = 0; pass < 2; pass++) {
        dl->PathClear();
        for (int i = 0; i <= 160; i++) {
            float x = ds.x * i / 160;
            dl->PathLineTo(ImVec2(x, string_y(fminf(x, ds.x - 0.01f)) + (pass ? 0 : 3 * s)));
        }
        dl->PathStroke(pass ? IM_COL32(250, 246, 236, 255) : IM_COL32(10, 20, 40, 70), 0, (pass ? 2.2f : 3.0f) * s);
    }
    int n = (int)(ds.x / gap);
    for (int i = 0; i <= n; i++) {
        float x = (ds.x - n * gap) * 0.5f + i * gap;
        if (fmodf(x, span) < gap * 0.4f || fmodf(x, span) > span - gap * 0.4f) continue;  // (not on the posts)
        float y = string_y(x), sway = 0.10f * sinf(t * 1.3f + i * 0.9f) + 0.04f * sinf(t * 2.9f + i * 1.7f);
        const ImU32 *c = colors[(i * 3 + i / 7) % 7];
        ImVec2 l(x - pw / 2, y), r(x + pw / 2, y), tip(x + sinf(sway) * ph, y + cosf(sway) * ph);
        ImVec2 mid((l.x + r.x) * 0.5f, y);
        dl->AddTriangleFilled(ImVec2(l.x + 3 * s, l.y + 4 * s), ImVec2(r.x + 3 * s, r.y + 4 * s), ImVec2(tip.x + 3 * s, tip.y + 4 * s),
                              IM_COL32(10, 20, 40, 60));  // (its shadow)
        dl->AddTriangleFilled(l, mid, tip, c[0]);  // (the fold down its middle: two halves)
        dl->AddTriangleFilled(mid, r, tip, c[1]);
        dl->AddLine(mid, tip, IM_COL32(255, 255, 255, 70), 1.2f * s);
        dl->AddRectFilled(ImVec2(l.x, y - 1.5f * s), ImVec2(r.x, y + 2.5f * s), IM_COL32(250, 246, 236, 255));  // (the fold over the cord)
    }
    *side_w = 0;
    *valance_h = y0 + sag + ph + 6 * s;
    if (open < 1) dl->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(252, 250, 244, (int)(255 * (1 - open))));  // (white paper)
}

// Rotates what was drawn since vertex v0 about c (radians): the selected word tilting like a paper cut-out
static void rotate_since(ImDrawList *dl, int v0, ImVec2 c, float a) {
    float cs = cosf(a), sn = sinf(a);
    for (int i = v0; i < dl->VtxBuffer.Size; i++) {
        ImVec2 &p = dl->VtxBuffer[i].pos;
        float x = p.x - c.x, y = p.y - c.y;
        p = ImVec2(c.x + x * cs - y * sn, c.y + x * sn + y * cs);
    }
}

// ------------------------------------------------------------------ screen
static ImFont *g_font_title, *g_font_menu, *g_font_small;
enum Page { MAIN, SETTINGS, SETUP };  // SETTINGS: the in-game menu's tabs (runtime/ui/menu.mm)
static int g_refocus = MAIN;  // back on the main page: select the item of the page we came from (controllers)

void menu_tabs_draw(float scale, ImFont *font, ImFont *font_big, bool in_game, void (*prelaunch)(float));  // menu.mm
bool menu_window_header(float scale, ImFont *title_font, const char *title);  // menu.mm: the card, its title, a close X
bool menu_key_event(const SDL_Event *e, void (*emit)(ImGuiKey key, bool down, void *ctx), void *ctx);  // menu.mm
void menu_tabs_focus(bool first_tab);
extern int g_tab_request_ext;
extern "C" void menu_apply_window_requests(void *sdl_window);
extern "C" int g_start_screen;  // runtime/hle/game.c: the start screen is up (no game loaded: don't read its memory)
static float g_menu_gap = 0.35f;  // space under each item, in line heights

// The first PLAY ever (settings.menu_tip_seen): a note on opening the OrigamiRecomp menu in game (it isn't obvious),
// OK starts the game. Returns true once OK is pressed. (LAS Recomp asked "authentic 16:9 or unlocked?" first; the
// Aspect ratio setting only matters on windows wider than 16:9, so that isn't asked.)
static bool g_tip_test;  // (LARECOMP_LAUNCHER_SHOT=<frame>:tip)
static bool g_update_test;  // (LARECOMP_LAUNCHER_SHOT=<frame>:update)
static bool menu_tip(float s) {
    bool go = false;
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fminf(ds.x * 0.8f, 760 * s), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(36 * s, 28 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16 * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::panel);
    bool open = ImGui::BeginPopupModal("##menutip", NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (open) {
        ImGui::SetWindowFontScale(1.25f);
        // both sticks pressed in first (Steam keeps the home button for its overlay), then the home button
        static const char *const home[] = {"Home button", "Xbox button", "PlayStation button"};  // (bind_label_family)
        static const char *const sticks[] = {"both sticks pressed in", "LS + RS pressed in", "L3 + R3"};
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted("OrigamiRecomp has its own menu: resolution, frame rate, controls, motion controls and more.");
        ImGui::Spacing();
        int fam = bind_label_family() % 3;
        ImGui::Text("Open it in game with F1, or on a controller with %s (or the %s).", sticks[fam], home[fam]);
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 14 * s));
        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - 180 * s) * 0.5f);
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("OK", ImVec2(180 * s, 44 * s)) || ImGui::IsKeyPressed(ImGuiKey_Enter) ||
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown)) {
            g_settings.menu_tip_seen = true;
            settings_save();
            ImGui::CloseCurrentPopup();
            go = true;
        }
        ImGui::EndPopup();
    }
    return go;
}

// The start screen's UPDATE item (issue #36, runtime/update.c): what's new, then Update now (installed here, then
// restarted) or, where this copy can't install it, the release page
static void update_popup(float s) {
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fminf(ds.x * 0.85f, 900 * s), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(36 * s, 28 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16 * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::panel);
    bool open = ImGui::BeginPopupModal("##update", NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (!open) return;
    UpdateInfo u;
    char msg[300];
    int st = update_state(&u, NULL, msg, sizeof msg);
    ImGui::SetWindowFontScale(1.15f);
    ImGui::PushFont(g_font_menu);
    ImGui::TextColored(theme::heading, "OrigamiRecomp %s", u.tag[0] == 'v' ? u.tag + 1 : u.tag);
    ImGui::PopFont();
    ImGui::PushTextWrapPos(0);
    if (u.name[0]) ImGui::TextUnformatted(u.name);
    ImGui::Spacing();
    if (st == UPD_FAILED) {
        ImGui::TextColored(theme::warn, "%s", msg);
        ImGui::TextDisabled("OrigamiRecomp is as it was. The release page has the download.");
    } else {
        for (int i = 0; i < u.nnews; i++) ImGui::BulletText("%s", u.news[i]);
        ImGui::Spacing();
        ImGui::TextDisabled(u.installs ? "Your game files, saves and settings stay. OrigamiRecomp restarts by itself."
                                       : "Download it from the release page (this copy can't update itself).");
    }
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 14 * s));
    float bw = 260 * s, bh = 44 * s;
    if (st == UPD_AVAILABLE && u.installs) {
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("Update now", ImVec2(bw, bh))) update_install_start(), ImGui::CloseCurrentPopup();
        ImGui::SameLine();
    }
    if (ImGui::Button(u.installs && st != UPD_FAILED ? "Release notes" : "Open the release page", ImVec2(bw, bh)))
        SDL_OpenURL(u.page);
    ImGui::SameLine();
    if (ImGui::Button("Not now", ImVec2(bw * 0.7f, bh)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
        ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// Start-screen text: a soft drop shadow, then the text with a top-to-bottom colour gradient (top == bottom: flat)
static void text_fx(ImDrawList *dl, ImFont *font, float size, ImVec2 p, ImU32 top, ImU32 bottom, const char *t,
                    float shadow) {
    if (shadow > 0)
        for (float d : {shadow, shadow * 0.5f}) dl->AddText(font, size, ImVec2(p.x + d, p.y + d), IM_COL32(60, 10, 6, 150), t);
    int v0 = dl->VtxBuffer.Size;
    dl->AddText(font, size, p, top, t);
    if (top == bottom) return;
    float y0 = p.y + size * 0.2f, y1 = p.y + size * 0.85f;
    for (int i = v0; i < dl->VtxBuffer.Size; i++) {
        float f = (dl->VtxBuffer[i].pos.y - y0) / (y1 - y0);
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        ImVec4 a = ImGui::ColorConvertU32ToFloat4(top), b = ImGui::ColorConvertU32ToFloat4(bottom);
        dl->VtxBuffer[i].col = ImGui::ColorConvertFloat4ToU32(ImVec4(a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f,
                                                                     a.z + (b.z - a.z) * f, a.w + (b.w - a.w) * f));
    }
}

// Text with extra space between the letters (the title's REMASTERED / RECOMPILED), shadowed; returns its width
static float text_spaced(ImDrawList *dl, ImFont *font, float size, ImVec2 p, ImU32 col, const char *t, float spacing,
                         float shadow) {
    float x = p.x;
    for (const char *c = t; *c; c++) {
        char ch[2] = {*c, 0};
        if (shadow > 0) dl->AddText(font, size, ImVec2(x + shadow, p.y + shadow), IM_COL32(60, 10, 6, 160), ch);
        dl->AddText(font, size, ImVec2(x, p.y), col, ch);
        x += font->CalcTextSizeA(size, FLT_MAX, 0, ch).x + (c[1] ? spacing : 0);
    }
    return x - p.x;
}

using theme::paper_text;  // (theme.h: a word as a paper cut-out)

// A big menu word (paper_text): the curtain's red; the selected one (focused or hovered: keyboard, controller or
// mouse) in the logo's yellow to orange under a spotlight, tilting a little, with the game's white glove pointing at
// it; gray paper when disabled
static bool menu_item(const char *label, bool enabled, bool *hovered = NULL) {
    ImGui::PushFont(g_font_menu);
    ImGui::BeginDisabled(!enabled);
    ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    ImVec2 sz = ImGui::CalcTextSize(label);
    // (EnableNav: otherwise an InvisibleButton can't be reached with the d-pad / arrow keys - ImGui 1.91)
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));  // (the glove shows the selection, no box)
    bool clicked = ImGui::InvisibleButton("##b", ImVec2(sz.x + 40, sz.y + 6), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    bool hot = (ImGui::IsItemFocused() || ImGui::IsItemHovered()) && enabled;
    ImGui::PopID();
    if (hovered) *hovered = hot;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImFont *font = ImGui::GetFont();
    float fs = ImGui::GetFontSize(), t = (float)ImGui::GetTime(), edge = fs * 0.075f;
    // (Baloo 2's capitals sit from about 0.3 to 0.75 of its line)
    ImVec2 mid(at.x + sz.x * 0.5f, at.y + sz.y * 0.53f);
    if (hot)  // a soft white glow behind it, brightest in the middle, no edge to it
        for (int i = 0; i < 24; i++) {
            float k = sqrtf(1 - i / 24.0f);
            dl->AddEllipseFilled(mid, ImVec2((sz.x * 0.62f + fs * 1.1f) * k, fs * 0.85f * k), IM_COL32(255, 255, 250, 5), 0, 48);
        }
    int v0 = dl->VtxBuffer.Size;
    if (!enabled) paper_text(dl, font, fs, at, IM_COL32(150, 156, 170, 255), IM_COL32(118, 124, 140, 255), label, edge, 120);
    else if (hot)  // (the logo's red-orange)
        paper_text(dl, font, fs, at, IM_COL32(255, 150, 60, 255), IM_COL32(226, 40, 36, 255), label, edge, 255,
                   IM_COL32(70, 14, 10, 255));
    else paper_text(dl, font, fs, at, IM_COL32(255, 255, 255, 255), IM_COL32(200, 218, 248, 255), label, edge, 255,
                    IM_COL32(20, 32, 64, 255));
    if (hot) rotate_since(dl, v0, mid, -0.03f + 0.018f * sinf(t * 2.3f));
    if (hot) {  // the game's cursor: red corner brackets around it, breathing in and out as the game's do
        float pad = fs * (0.16f + 0.05f * (0.5f + 0.5f * sinf(t * 6.0f))), c = fs * 0.36f;
        ImVec2 a0(at.x - pad - fs * 0.12f, mid.y - fs * 0.42f - pad), a1(at.x + sz.x + pad + fs * 0.08f, mid.y + fs * 0.40f + pad);
        if (g_art[ART_CURSOR].id) {  // (its four quarters at the four corners)
            for (int q = 0; q < 4; q++) {
                bool rx = q & 1, by = q >> 1;
                ImVec2 p0(rx ? a1.x - c : a0.x, by ? a1.y - c : a0.y);
                ImVec2 uv0(rx ? 0.5f : 0, by ? 0.5f : 0);
                dl->AddImage(ART_TEX(ART_CURSOR), ImVec2(p0.x + 2 * edge, p0.y + 2 * edge), ImVec2(p0.x + c + 2 * edge, p0.y + c + 2 * edge),
                             uv0, ImVec2(uv0.x + 0.5f, uv0.y + 0.5f), IM_COL32(10, 20, 40, 90));
                dl->AddImage(ART_TEX(ART_CURSOR), p0, ImVec2(p0.x + c, p0.y + c), uv0, ImVec2(uv0.x + 0.5f, uv0.y + 0.5f));
            }
        } else {  // (no game files: the brackets drawn)
            float th = fs * 0.07f, l = c * 0.8f;
            ImU32 red = IM_COL32(222, 36, 52, 255);
            for (int q = 0; q < 4; q++) {
                float x = q & 1 ? a1.x : a0.x, y = q >> 1 ? a1.y : a0.y, sx = q & 1 ? -1.0f : 1.0f, sy = q >> 1 ? -1.0f : 1.0f;
                dl->AddRectFilled(ImVec2(fminf(x, x + sx * l), fminf(y, y + sy * th)), ImVec2(fmaxf(x, x + sx * l), fmaxf(y, y + sy * th)), red);
                dl->AddRectFilled(ImVec2(fminf(x, x + sx * th), fminf(y, y + sy * l)), ImVec2(fmaxf(x, x + sx * th), fmaxf(y, y + sy * l)), red);
            }
        }
    }
    if (g_menu_gap >= 0) ImGui::Dummy(ImVec2(0, sz.y * g_menu_gap));  // line spacing
    else ImGui::SetCursorPosY(ImGui::GetCursorPosY() + sz.y * g_menu_gap);  // (tighter than the font's line height)
    ImGui::EndDisabled();
    ImGui::PopFont();
    return clicked;
}

// Controllers, as in the in-game menu (runtime/ui/menu.mm): read straight from SDL; A confirms, B goes back (the face
// buttons as the Face buttons setting has them: bind_face_label); d-pad / left stick move.
// (ImGui's own SDL gamepad handling is switched off: it used the Xbox layout and, per the user, didn't work on the
// start screen.)
static ImGuiKey launcher_pad_key(SDL_JoystickID which, Uint8 b) {
    switch (bind_face_label(which, b)) {
    case BIND_A: return ImGuiKey_GamepadFaceDown;   // activate
    case BIND_B: return ImGuiKey_GamepadFaceRight;  // back
    case BIND_X: return ImGuiKey_GamepadFaceUp;
    case BIND_Y: return ImGuiKey_GamepadR3;  // (not FaceLeft: ImGui's window-switching key - menu.mm key_from_pad)
    default: break;
    }
    switch (b) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

static void launcher_pad_open_all(void) {
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n; i++) SDL_OpenGamepad(ids[i]);
    SDL_free(ids);
}

// true when the event was a controller event (handled here)
static bool launcher_pad_event(const SDL_Event &e) {
    ImGuiIO &io = ImGui::GetIO();
    switch (e.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        SDL_OpenGamepad(e.gdevice.which);
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        ImGuiKey k = launcher_pad_key(e.gbutton.which, e.gbutton.button);
        if (k != ImGuiKey_None) io.AddKeyEvent(k, e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        float v = e.gaxis.value / 32767.0f;
        // the left stick also works as the d-pad (ImGui moves between items with the d-pad only; the stick scrolls):
        // pressed past half way, released under 0.3
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            static bool held[4];  // left, right, up, down
            bool x = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;
            int neg = x ? 0 : 2, pos = neg + 1;
            const ImGuiKey keys[4] = {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadDpadUp,
                                      ImGuiKey_GamepadDpadDown};
            for (int i : {neg, pos}) {
                float m = i == neg ? -v : v;
                bool now = held[i] ? m > 0.3f : m > 0.5f;
                if (now != held[i]) { held[i] = now; io.AddKeyEvent(keys[i], now); }
            }
        }
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft, v < -0.3f, v < -0.3f ? -v : 0);
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, v > 0.3f, v > 0.3f ? v : 0);
        } else if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp, v < -0.3f, v < -0.3f ? -v : 0);
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown, v > 0.3f, v > 0.3f ? v : 0);
        }
        return true;
    }
    default: return false;
    }
}

// Returns when PLAY is chosen; QUIT exits.
// Settings' first tab, on the start screen only: the extracted game files (size, delete) and the user's own Switch
// fonts (import / back to the substitute)
// Open a folder in Finder / Explorer (relative paths are in the data root, the working directory)
static void reveal_folder(const std::string &dir) {
    std::string path = dir;
    bool abs = !path.empty() && (path[0] == '/' || path[0] == '\\' || (path.size() > 1 && path[1] == ':'));
    if (!abs) path = std::string(rt_data_root()) + "/" + path;
    std::string url = "file://";
    if (path[0] != '/') url += "/";  // (Windows: file:///C:/...)
    for (char ch : path) {
        if (ch == '\\') ch = '/';
        if (ch == ' ') url += "%20";
        else if (ch == '%') url += "%25";
        else if (ch == '#') url += "%23";
        else url += ch;
    }
    SDL_OpenURL(url.c_str());
}

static SDL_Window *g_launcher_win;
static bool g_files_deleted;  // set here: the start screen goes back to setting the game files up
// Prelaunch, "Saves": where OrigamiRecomp's save is, and a save imported from a Switch emulator or a folder
// (runtime/saveimport.c) - the current one moved aside as a backup, listed with the others to go back to.
// LARECOMP_LAUNCHER_SHOT=<frame>:askimport (test): the list; :askimport<n> the question for its n-th; :import<n> that
// one imported, as if Import was chosen.
static std::string g_save_pick;  // (the folder dialog's pick: SDL calls back on any thread - under g_lock)
static void SDLCALL picked_save_folder(void *, const char *const *files, int) {
    if (!files) {  // (didn't open: the log says why - issue #4)
        const char *why = SDL_GetError();
        fprintf(stderr, "[launcher] the save folder picker didn't open: %s\n", why && *why ? why : "no reason given");
        return;
    }
    if (!files[0]) return;
    pthread_mutex_lock(&g_lock);
    g_save_pick = files[0];
    pthread_mutex_unlock(&g_lock);
}

static std::string when(long long t) {  // "Feb 6, 2026, 23:00"
    time_t tt = (time_t)t;
    struct tm *tm = localtime(&tt);
    char b[64];
    if (!tm || !strftime(b, sizeof b, "%b %d, %Y, %H:%M", tm)) return "?";
    if (b[4] == '0') memmove(b + 4, b + 5, strlen(b + 5) + 1);  // (Feb 6, not Feb 06)
    return b;
}

static std::string save_label(const FoundSave &s) {  // "Eden (joe) - Feb 6, 2026, 23:00 - 266 KB"
    std::string l = !strcmp(s.from, "Backup") ? "Your save before an import" : s.from;
    if (s.user[0]) l += std::string(" (") + s.user + ")";
    char sz[32];
    snprintf(sz, sizeof sz, "%.0f KB", s.bytes / 1024.0 < 1 ? 1 : s.bytes / 1024.0);
    return l + " - " + when(s.mtime) + " - " + sz;
}

static bool own_save(void) {  // (OrigamiRecomp has a save: what an import moves aside)
    std::string d = std::string(saves_dir()) + "/save_0";
    DIR *dir = opendir(d.c_str());
    bool any = false;
    struct dirent *e;
    while (dir && !any && (e = readdir(dir))) any = e->d_name[0] != '.';
    if (dir) closedir(dir);
    return any;
}

static void saves_section(float sc) {
    static FoundSave found[24], chosen;
    static int nfound;
    static std::string result;
    static bool result_failed, ask, has_own;
    static const char *shot = getenv("LARECOMP_LAUNCHER_SHOT") ? strchr(getenv("LARECOMP_LAUNCHER_SHOT"), ':') : NULL;
    static bool shot_list = shot && !strcmp(shot, ":askimport");
    static int shot_ask = shot && !strncmp(shot, ":askimport", 10) && shot[10] ? atoi(shot + 10) + 1 : 0;
    static int shot_import = shot && !strncmp(shot, ":import", 7) ? atoi(shot + 7) + 1 : 0;
    auto do_import = [&] {
        char backup[1200], msg[600];
        bool ok = saves_import(&chosen, backup, sizeof backup, msg, sizeof msg);
        result = msg, result_failed = !ok;
        if (ok) recomp_saves_retry();  // (save sync, when on: asks the server again - the imported save goes up)
        if (ok && backup[0]) {
            const char *base = strrchr(backup, '/');
            result += std::string(" The save you had is kept (") + (base ? base + 1 : backup) +
                      "): Import a save lists it as \"Your save before an import\".";
        }
    };
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("OrigamiRecomp's save is in %s", saves_dir());
    ImGui::PopTextWrapPos();
    if (ImGui::Button("Show save folder")) {
        mkdir(saves_dir(), 0755);
        reveal_folder(saves_dir());
    }
    ImGui::SameLine();
    if (ImGui::Button("Import a save...") || shot_list || shot_ask || shot_import) {
        nfound = saves_find(found, 24);
        if (shot_ask || shot_import) {  // (test: the n-th found)
            int k = (shot_ask ? shot_ask : shot_import) - 1;
            if (k < nfound) {
                chosen = found[k], has_own = own_save();
                if (shot_import) do_import();
                else ask = true;
            }
        } else {
            ImGui::OpenPopup("##importsave");
        }
        shot_list = false, shot_ask = shot_import = 0;
    }
    {   // a folder picked (Choose a folder): its save, then the question
        pthread_mutex_lock(&g_lock);
        std::string pick = g_save_pick;
        g_save_pick.clear();
        pthread_mutex_unlock(&g_lock);
        if (!pick.empty()) {
            if (saves_from_folder(pick.c_str(), &chosen)) ask = true, has_own = own_save();
            else result = "No Paper Mario: The Origami King save in " + pick + " (its data00.bin and cf.bin).", result_failed = true;
        }
    }
    if (!result.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(result_failed ? theme::warn : theme::accent, "%s", result.c_str());
        ImGui::PopTextWrapPos();
    }
    ImVec2 vs = ImGui::GetMainViewport()->Size;
    ImGui::SetNextWindowSizeConstraints(ImVec2(fminf(760 * sc, vs.x * 0.9f), 0), ImVec2(vs.x * 0.9f, vs.y * 0.85f));
    if (ImGui::BeginPopupModal("##importsave", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::PushFont(g_font_menu);
        ImGui::TextColored(theme::heading, "Import a save");
        ImGui::PopFont();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + fminf(760 * sc, vs.x * 0.85f));
        if (!nfound)
            ImGui::TextDisabled("No Paper Mario: The Origami King saves found in Ryujinx, yuzu, suyu, Sudachi, Citron, Eden or "
                                "torzu.");
        else
            ImGui::TextDisabled("Paper Mario: The Origami King saves found on this computer, latest first:");
        ImGui::Spacing();
        for (int i = 0; i < nfound; i++) {
            ImGui::PushID(i);
            if (ImGui::Selectable(save_label(found[i]).c_str())) {
                chosen = found[i], ask = true, has_own = own_save();
                ImGui::CloseCurrentPopup();
            }
            if (i == 0) ImGui::SetItemDefaultFocus();
            if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) ImGui::SetItemTooltip("%s", found[i].dir);
            ImGui::PopID();
        }
        ImGui::Spacing();
        ImGui::TextDisabled("From a Switch (a save backup, such as JKSV's) or a portable emulator: choose its folder.");
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (ImGui::Button("Choose a folder...", ImVec2(260 * sc, 0))) {
            SDL_ShowOpenFolderDialog(picked_save_folder, NULL, g_launcher_win, NULL, false);
            ImGui::CloseCurrentPopup();
        }
        if (!nfound) ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(220 * sc, 0)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (ask) ImGui::OpenPopup("##importask"), ask = false;
    if (ImGui::BeginPopupModal("##importask", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::PushFont(g_font_menu);
        ImGui::TextColored(theme::warn, "Import this save?");
        ImGui::PopFont();
        ImGui::Text("%s", save_label(chosen).c_str());
        ImGui::TextDisabled("%s", chosen.dir);
        ImGui::Spacing();
        if (has_own) {
            ImGui::Text("It replaces OrigamiRecomp's save - every slot in it.");
            ImGui::TextDisabled("Yours is kept: moved aside, and listed under Import a save to go back to.");
        } else {
            ImGui::Text("OrigamiRecomp has no save yet: this becomes it.");
        }
        ImGui::Spacing();
        if (ImGui::Button("Import", ImVec2(220 * sc, 0))) {
            do_import();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("Cancel", ImVec2(220 * sc, 0)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// Save sync (runtime/save_sync.c; nothing of it shows unless it's on - user/save_server.json): the save server's latest
// answer, under Settings > Prelaunch. When this device's save and the server's both changed, the main page asks which
// to keep as well (sync_popup); each answer asks first, as Delete game files does.
static const char *sync_word(const RecompSavesStatus &st) {  // (the main page's status line)
    switch (st.phase) {
    case RECOMP_SAVES_CHECKING: return "asking the server...";
    case RECOMP_SAVES_SYNCED: return "up to date";
    case RECOMP_SAVES_UPLOADING: return "uploading...";
    case RECOMP_SAVES_DOWNLOADING: return "downloading the server's save...";
    case RECOMP_SAVES_CONFLICT: return "two different saves - choose one";
    case RECOMP_SAVES_OFFLINE: return "the server isn't reachable";
    default: return "failed (Settings > Prelaunch)";
    }
}

static void sync_sides(const RecompSavesStatus &st) {  // a conflict's two saves
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::warn, "%s", st.text);
    ImGui::Text("This device's save: last changed %s", st.local_when[0] ? st.local_when : "(unknown)");
    ImGui::Text("The server's save: from %s at %s%s%s", st.server_device[0] ? st.server_device : "another device",
                st.server_when, st.server_note[0] ? ", in " : "", st.server_note);
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
}

static int g_sync_ask;  // the answer being asked about: 1 keep this device's save, 2 use the server's
static void sync_answers(float sc) {
    if (ImGui::Button("Keep this device's save")) g_sync_ask = 1, ImGui::OpenPopup("##syncask");
    ImGui::SameLine();
    if (ImGui::Button("Use the server's save")) g_sync_ask = 2, ImGui::OpenPopup("##syncask");
    if (ImGui::BeginPopupModal("##syncask", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        bool keep = g_sync_ask == 1;
        ImGui::PushFont(g_font_menu);
        ImGui::TextColored(theme::warn, "%s", keep ? "Keep this device's save?" : "Use the server's save?");
        ImGui::PopFont();
        ImGui::TextUnformatted(keep ? "It goes up to the server, and your other devices get it at their next start."
                                    : "It replaces this device's save before the game starts.");
        ImGui::TextDisabled("%s", keep ? "The server keeps the other save in its history."
                                       : "This device's save is kept as a copy in user/save-sync/backups.");
        ImGui::Spacing();
        if (ImGui::Button(keep ? "Keep this device's" : "Use the server's", ImVec2(300 * sc, 0))) {
            if (keep) recomp_saves_keep_local();
            else recomp_saves_use_server();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        bool cancel = ImGui::Button("Cancel", ImVec2(220 * sc, 0));
        ImGui::SetItemDefaultFocus();  // (Cancel: a second A press decides nothing)
        if (cancel || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

static void sync_section(float sc) {  // Settings > Prelaunch
    RecompSavesStatus st;
    recomp_saves_status(&st);
    if (st.phase == RECOMP_SAVES_CONFLICT) {
        sync_sides(st);
        sync_answers(sc);
        return;
    }
    bool down = st.phase == RECOMP_SAVES_OFFLINE || st.phase == RECOMP_SAVES_FAILED;
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(down ? theme::warn : theme::text_dim, "%s", st.text);
    ImGui::PopTextWrapPos();
    if (down && recomp_saves_active() && ImGui::Button("Try again")) recomp_saves_retry();  // (not for an unreadable save_server.json)
}

// The main page: the server's answer is that both saves changed - which to keep, before PLAY (asked once for each
// newest save of the server's; Decide later leaves it in Settings > Prelaunch)
static bool g_sync_closed;
static void sync_popup(float s) {
    RecompSavesStatus st;
    recomp_saves_status(&st);
    static int asked_rev = -1;
    if (st.phase == RECOMP_SAVES_CONFLICT && !st.booted && st.server_rev != asked_rev &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        asked_rev = st.server_rev;
        ImGui::OpenPopup("##syncconflict");
    }
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fminf(ds.x * 0.85f, 900 * s), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(36 * s, 28 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16 * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::panel);
    bool open = ImGui::BeginPopupModal("##syncconflict", NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (!open) return;
    bool asking = ImGui::IsPopupOpen("##syncask");  // (B / Esc is that question's: Cancel)
    ImGui::SetWindowFontScale(1.15f);
    ImGui::PushFont(g_font_menu);
    ImGui::TextColored(theme::heading, "Save sync: which save?");
    ImGui::PopFont();
    sync_sides(st);
    sync_answers(s);
    ImGui::SameLine();
    bool later = ImGui::Button("Decide later");
    ImGui::SetItemDefaultFocus();  // (a stray A press decides nothing)
    if (later || st.phase != RECOMP_SAVES_CONFLICT ||
        (!asking && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))))
        ImGui::CloseCurrentPopup(), g_sync_closed = true;  // (the controller's cursor back on PLAY)
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("Decide later: PLAY uses this device's save, and nothing goes up to the server until you choose "
                        "(Settings > Prelaunch > Save sync).");
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

static void prelaunch_tab(float sc) {
    auto heading = [&](const char *t) {
        ImGui::PushFont(g_font_menu);
        ImGui::TextColored(theme::heading, "%s", t);
        ImGui::PopFont();
        ImGui::Separator();
        ImGui::Spacing();
    };
    heading("Game files");
    static double gb = -1;
    if (gb < 0) gb = rt_game_files_size(g_root.c_str()) / 1e9;
#ifdef _WIN32
    if (ImGui::Button("Show in Explorer")) reveal_folder(g_root);
#elif defined(__linux__)
    if (ImGui::Button("Open folder")) reveal_folder(g_root);
#else
    if (ImGui::Button("Show in Finder")) reveal_folder(g_root);
#endif
    ImGui::SameLine();
    static bool shot_del = getenv("LARECOMP_LAUNCHER_SHOT") && strstr(getenv("LARECOMP_LAUNCHER_SHOT"), ":askdelete");
    if (ImGui::Button("Delete game files") || shot_del) ImGui::OpenPopup("##delfiles"), shot_del = false;  // (test: :askdelete)
    if (ImGui::BeginPopupModal("##delfiles", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::PushFont(g_font_menu);
        ImGui::TextColored(theme::warn, "Are you sure?");
        ImGui::PopFont();
        ImGui::Text("This deletes OrigamiRecomp's copy of the game files (%.1f GB).", gb);
        ImGui::TextDisabled("Saves and settings are kept. Your own game files aren't touched.");
        if (rt_dev_mode()) {  // (a source checkout: the files are the project's own extracted/)
            bool abs = !g_root.empty() && (g_root[0] == '/' || (g_root.size() > 1 && g_root[1] == ':'));
            std::string where = abs ? g_root : std::string(rt_data_root()) + "/" + g_root;
            ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "Dev checkout: this is %s", where.c_str());
        }
        ImGui::Spacing();
        if (ImGui::Button("Delete", ImVec2(220 * sc, 0))) {
            bool ok = rt_remove_game_files(g_root.c_str());  // (runtime/paths.c: only what the extraction made)
            set_job(ok ? "Game files deleted." : "Could not delete the game files (not in OrigamiRecomp's data folder?).", !ok);
            g_files_deleted = true, gb = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("Cancel", ImVec2(220 * sc, 0)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    {
        bool on = g_settings.setup_all_cores;
        if (ImGui::Checkbox("Use all processor cores to set up", &on)) g_settings.setup_all_cores = on, settings_save();
        ImGui::TextDisabled("Setup finishes sooner. Turn it off if setup fails, or your PC freezes or restarts during it.");
    }
    ImGui::Spacing();
    ImGui::Spacing();
    heading("Saves");
    saves_section(sc);
    ImGui::Spacing();
    ImGui::Spacing();
    {
        RecompSavesStatus st;
        recomp_saves_status(&st);
        if (st.phase != RECOMP_SAVES_OFF) {
            heading("Save sync");
            sync_section(sc);
            ImGui::Spacing();
            ImGui::Spacing();
        }
    }
    heading("Updates");  // (runtime/update.c)
    {
        UpdateInfo u;
        char msg[300];
        int st = update_state(&u, NULL, msg, sizeof msg);
        bool on = g_settings.check_updates;
        if (ImGui::Checkbox("Check for updates when OrigamiRecomp starts", &on)) {
            g_settings.check_updates = on;
            settings_save();
            if (on) update_check_start(false);
        }
        ImGui::TextDisabled("Asks GitHub for the latest release; nothing else is sent.");
        ImGui::PushTextWrapPos(0);
        if (st == UPD_CHECKING) ImGui::Text("Checking...");
        else if (st == UPD_AVAILABLE) ImGui::TextColored(theme::accent, "%s is out: %s", tag_label(u.tag).c_str(), u.name);
        else if (st == UPD_NONE && u.tag[0]) ImGui::Text("OrigamiRecomp is up to date (the latest is %s).", tag_label(u.tag).c_str());
        else if (st == UPD_FAILED) ImGui::TextColored(theme::warn, "%s", msg);
        ImGui::PopTextWrapPos();
        if (st != UPD_CHECKING && st != UPD_DOWNLOADING && st != UPD_INSTALLING) {
            if (ImGui::Button("Check now")) update_check_start(true);
            if (st == UPD_AVAILABLE) {
                ImGui::SameLine();
                if (ImGui::Button(u.installs ? "Update now" : "Open the download page")) {
                    if (u.installs) update_install_start();
                    else SDL_OpenURL(u.page);
                }
            }
        }
    }
    ImGui::Spacing();
    ImGui::Spacing();
    heading("About");
    ImGui::PushTextWrapPos(0);
    ImGui::Text("OrigamiRecomp %s - Paper Mario: The Origami King, recompiled to run natively on this computer.",
                tag_label(LARECOMP_VERSION).c_str());
    ImGui::TextDisabled("Built from your own copy of the game (Nintendo Switch, v1.0.1); nothing of the game is included.");
    ImGui::PopTextWrapPos();
}

// Everything dimmed, a panel in front: a title, a progress bar (f: 0..1), a line under it and notes under that
static void progress_panel(ImVec2 ds, float sc, const char *title, const char *line, const char *const *notes, int nnotes,
                           float f) {
    ImDrawList *fg = ImGui::GetForegroundDrawList();
    ImVec2 o = ImGui::GetMainViewport()->Pos;
    fg->AddRectFilled(o, ImVec2(o.x + ds.x, o.y + ds.y), IM_COL32(0, 0, 0, 170));
    float tfs = g_font_menu->FontSize * 0.75f, sfs = g_font_small->FontSize * 0.85f;
    ImVec2 ts = g_font_menu->CalcTextSizeA(tfs, FLT_MAX, 0, title);
    float line_h = g_font_small->CalcTextSizeA(sfs, FLT_MAX, 0, "A").y;
    float pw = fminf(ds.x * 0.6f, 900 * sc), bar_y = 36 * sc + ts.y + 30 * sc;
    for (int i = 0; i < nnotes; i++)  // (wide enough for its text, within the window)
        pw = fmaxf(pw, g_font_small->CalcTextSizeA(sfs, FLT_MAX, 0, notes[i]).x + 96 * sc);
    pw = fminf(fmaxf(pw, ts.x + 96 * sc), ds.x - 32 * sc);
    float ph = bar_y + 24 * sc + 26 * sc + line_h + (nnotes ? 14 * sc + nnotes * line_h : 0) + 40 * sc;
    ImVec2 a(o.x + (ds.x - pw) * 0.5f, o.y + (ds.y - ph) * 0.5f), b(a.x + pw, a.y + ph);
    fg->AddRectFilled(a, b, theme::u32(theme::panel, 0.98f), 14 * sc);
    fg->AddRect(a, b, theme::u32(theme::accent, 0.55f), 14 * sc, 0, 1.5f * sc);
    fg->AddText(g_font_menu, tfs, ImVec2((a.x + b.x - ts.x) * 0.5f, a.y + 36 * sc), theme::u32(theme::heading), title);
    ImVec2 ba(a.x + 48 * sc, a.y + bar_y), bb(b.x - 48 * sc, a.y + bar_y + 24 * sc);
    fg->AddRectFilled(ba, bb, IM_COL32(255, 255, 255, 25), 12 * sc);
    if (f > 0) fg->AddRectFilled(ba, ImVec2(ba.x + (bb.x - ba.x) * fminf(f, 1), bb.y), theme::u32(theme::accent), 12 * sc);
    ImVec2 ls = g_font_small->CalcTextSizeA(sfs, FLT_MAX, 0, line);
    fg->AddText(g_font_small, sfs, ImVec2((a.x + b.x - ls.x) * 0.5f, bb.y + 26 * sc), theme::u32(theme::text), line);
    for (int i = 0; i < nnotes; i++) {
        ImVec2 ns = g_font_small->CalcTextSizeA(sfs, FLT_MAX, 0, notes[i]);
        fg->AddText(g_font_small, sfs, ImVec2((a.x + b.x - ns.x) * 0.5f, bb.y + 26 * sc + (i + 1) * line_h + 14 * sc),
                    theme::u32(theme::text_dim), notes[i]);
    }
}

extern "C" void launcher_run(const char *root) {
    g_root = root;
    g_start_screen = 1;
    find_earlier_copy();
    if (!g_earlier.empty()) rt_copy_saves(g_earlier.c_str(), true);  // (before the window reads the settings)
    ui_window_init();
    SDL_Window *win = ui_window();
    g_launcher_win = win;

    IMGUI_CHECKVERSION();
    ImGuiContext *prev_ctx = ImGui::GetCurrentContext();  // the in-game menu's, when back here after a reboot
    ImGuiContext *ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.IniFilename = NULL;
    // fonts belong to this context: back here via "Quit to Start Screen" (in-place reboot) the previous run's are gone with
    // its context, so load them again (a stale pointer here aborted in PushFont - user, 0.1 RC)
    g_font_small = g_font_menu = g_font_title = NULL;
    // Baloo 2 SemiBold (OFL, shipped: third_party/fonts/Baloo2) - rounded, game-like; it runs small, hence the sizes
    char baloo[1024];
    std::string own = rt_resource("Baloo2-SemiBold.ttf", "third_party/fonts/Baloo2/Baloo2-SemiBold.ttf", baloo, sizeof baloo) ? baloo : "";
    const char *fonts[] = {getenv("LARECOMP_LAUNCHER_FONT") ? getenv("LARECOMP_LAUNCHER_FONT") : "",  // (test)
                           own.c_str(), "/System/Library/Fonts/Avenir Next.ttc",
                           "/System/Library/Fonts/Helvetica.ttc", "C:/Windows/Fonts/segoeui.ttf"};
    static const ImWchar ranges[] = {0x20, 0xFF, 0x2039, 0x203A, 0x2192, 0x2192, 0x2713, 0x2713, 0x25B8, 0x25B8, 0};  // + ‹ › → ✓ ▸
    for (const char *p : fonts) {
        if (g_font_menu || !*p || !file_exists(p)) continue;
        bool b2 = p == own.c_str() || getenv("LARECOMP_LAUNCHER_FONT");
        g_font_small = io.Fonts->AddFontFromFileTTF(p, 30 * (b2 ? 1.75f : 1), NULL, ranges);
        g_font_menu = io.Fonts->AddFontFromFileTTF(p, 52 * (b2 ? 1.85f : 1), NULL, ranges);
        g_font_title = io.Fonts->AddFontFromFileTTF(p, 92 * (b2 ? 2.3f : 1), NULL, ranges);
    }
    if (!g_font_menu) g_font_small = g_font_menu = g_font_title = io.Fonts->AddFontDefault();
    ImGuiStyle &st = ImGui::GetStyle();
    theme::apply(st);  // (theme.h: buttons, popups, their dimming)
    st.Colors[ImGuiCol_Header] = ImVec4(0, 0, 0, 0);
    st.Colors[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.08f);
    st.Colors[ImGuiCol_HeaderActive] = ImVec4(1, 1, 1, 0.14f);
    st.Colors[ImGuiCol_NavCursor] = theme::accent;
    st.FrameRounding = st.WindowRounding = 10;
    ImGui_ImplSDL3_InitForVulkan(win);
    vk_imgui_backend_init();
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, NULL, 0);  // (controllers: launcher_pad_event)
    launcher_pad_open_all();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

    update_cleanup();               // (an update's old program files: runtime/update.c)
    // a newer release: the UPDATE item (not in screenshot tests, unless they pretend an older version)
    if (!getenv("LARECOMP_LAUNCHER_SHOT") || getenv("LARECOMP_UPDATE_FROM")) update_check_start(false);
    // an older version's game data image: the game reads the romfs/ folder itself now - 6.8 GB back (issues #11, #15)
    if (check_copied_files(g_root).empty() && file_exists(g_root + "/romfs.bin") &&
        rt_remove_game_file(g_root.c_str(), "romfs.bin"))
        fprintf(stderr, "[launcher] removed the old game data image (romfs.bin)\n");
    bool was_package = remove_package_setup();
    std::string incomplete, status = check_game_files(g_root, &incomplete);
    g_curtain_t0 = g_close_t0 = -1;
    if (status.empty()) load_background(), art_load(), rt_note_copy();
    Page page = status.empty() ? MAIN : SETUP;
    if (was_package && !status.empty())
        set_job("Game packages can't be used anymore", true, "OrigamiRecomp takes the game's extracted exefs and romfs "
                "folders now: choose the folder that holds them, then Set up. Your saves and settings stay.");
    if (status == FILES_INCOMPLETE) set_failure(FAIL_MISSING, incomplete);  // (not set up by itself: it'd fail the same)
    // the last setup on all processor cores was cut short (build_game_code's mark, kept until a setup starts again):
    // said, and not set up by itself again (a PC that restarted under full load would restart again)
    bool cut_short = file_exists(ALL_CORES_MARK);
    if (cut_short && status.empty()) remove_all_cores_mark(), cut_short = false;  // (set up since: stale)
    if (cut_short) {
        fprintf(stderr, "[launcher] the last setup, on all processor cores, didn't finish: not started again by itself\n");
        set_failure(FAIL_CUT_SHORT);
    }
    bool play = false;
    // LARECOMP_LAUNCHER_SHOT=<frame>[:<page>] (test): save build/launcher.png at that frame and exit; page: settings[:<tab>] / askdelete / setup
    long shot_at = getenv("LARECOMP_LAUNCHER_SHOT") ? atol(getenv("LARECOMP_LAUNCHER_SHOT")) : 0, frame = 0;
    if (shot_at) {
        const char *pg = strchr(getenv("LARECOMP_LAUNCHER_SHOT"), ':');
        if (pg && (!strncmp(pg + 1, "settings", 8) || !strcmp(pg + 1, "askdelete") || !strncmp(pg + 1, "askimport", 9) ||
                   !strncmp(pg + 1, "import", 6)))
            page = SETTINGS, menu_tabs_focus(true);
        if (pg && !strcmp(pg + 1, "setup")) page = SETUP;
        if (const char *p = getenv("LARECOMP_LAUNCHER_PICK")) g_src = p;  // (as if chosen)
        if (pg && !strncmp(pg + 1, "fail", 4)) page = SETUP, set_failure(atoi(pg + 5));  // (the failure messages)
        if (pg && !strncmp(pg + 1, "settings", 8) && pg[9] == ':') g_tab_request_ext = atoi(pg + 10);  // settings:<tab>
        if (pg && !strcmp(pg + 1, "delete")) page = SETUP, g_confirm_delete = true;
        if (pg && !strcmp(pg + 1, "tip")) g_settings.menu_tip_seen = false, g_tip_test = true;
        if (pg && !strcmp(pg + 1, "update")) g_update_test = true;  // (the UPDATE dialog, once the check has found one)
    }
    // PLAY chosen while the shader pre-load runs (Video > Pre-load shaders): its progress until it's done, then the game
    bool wait_shaders = false;
    bool wait_test = shot_at && strstr(getenv("LARECOMP_LAUNCHER_SHOT"), ":shaders");  // (test: that panel)

    static int runs;  // (test: =once - only the first time, so a "Quit to Start Screen" reboot lands here)
    const char *ap = getenv("LARECOMP_LAUNCHER_AUTOPLAY");
    // (test: PLAY at once - in the first frame, so it waits for a shader pre-load as PLAY does; --preload-shaders,
    // runtime/main.c: so too, the first time only - a "Quit to Start Screen" lands on the start screen as it is)
    extern bool g_cli_preload_shaders;
    bool autoplay = (ap || (g_cli_preload_shaders && !runs)) && status.empty() && !(runs && ap && !strcmp(ap, "once"));
    g_curtain_instant = autoplay;  // (straight into the game: no curtains opening and closing)
    runs++;
    // an update (game files there, the game code not built for this version) or an earlier copy found: set up by itself
    bool auto_setup = !cut_short && ((check_copied_files(g_root).empty() && !status.empty() && status != FILES_INCOMPLETE) ||
                                     !g_earlier.empty());
    if (const char *t = getenv("LARECOMP_LAUNCHER_EXTRACT")) {  // (test) <folder>, or auto: what the start screen
        g_src = strcmp(t, "auto") ? t : "";                     // starts by itself; set the game files up, log, exit
        g_busy = true;
        extract_thread(NULL);
        fprintf(stderr, "[launcher] setup: %s -> %s\n", g_job.c_str(), check_game_files(g_root).empty() ? "READY" : "NOT READY");
        exit(0);
    }
    const char *setup_env = getenv("LARECOMP_LAUNCHER_SETUP");  // (test) <folder>: Set up started on the start screen
    if (setup_env || auto_setup) {
        g_src = setup_env ? setup_env : "";
        g_busy = true;
        page = SETUP;
        pthread_t th;
        pthread_create(&th, NULL, extract_thread, NULL);
        pthread_detach(th);
    }
    if (getenv("LARECOMP_LAUNCHER_DELETE")) {  // (test) what DELETE GAME FILES does, logged; then the start screen
        double gb = rt_game_files_size(g_root.c_str()) / 1e9;
        bool ok = rt_remove_game_files(g_root.c_str());
        status = check_game_files(g_root);
        fprintf(stderr, "[launcher] delete %.1f GB: %s -> %s\n", gb, ok ? "ok" : "refused", status.c_str());
        if (!status.empty()) { bg_close(); g_bg = 0; page = SETUP; }
    }
    ls_watch_start();
    while (!play) {
        ls_step("updating the window and the game files' state");
        menu_apply_window_requests(win);  // (the Video tab's Fullscreen)
        // (on from the start, or just turned on in Settings: starts now, once) - once the game is set up: before that
        // the shipped shader list can't read the game's files, and a pre-load started then would find nothing for
        // the whole session (issue #8: Setup, then Play, at 0 shaders pre-loaded - an 8 s freeze in the castle)
        if (status.empty()) vk_preload_start();
        if (g_files_deleted) {  // (Settings > Prelaunch deleted them)
            g_files_deleted = false;
            status = check_game_files(g_root);
            if (!status.empty()) { bg_close(); vk_imgui_texture_free(g_bg), g_bg = 0; bind_capture_cancel(); settings_save(); page = SETUP; }
        }
        SDL_Event e;
        input_gamecube_update();  // (the GameCube layout for a GameCube controller here too: its Controls page)
        ls_step("in the window's events (moving or resizing the window holds them up)");
        while (SDL_PollEvent(&e)) {
            vk_log_window_event(&e, true);
            if (page == SETTINGS && bind_capture_event(&e)) continue;  // (waiting for a new binding: controls_ui.mm)
            // the keyboard's menu keys as bound (Space accepts, Left Alt goes back: menu.mm), not while typing
            if (!io.WantTextInput && menu_key_event(&e, [](ImGuiKey k, bool down, void *) { ImGui::GetIO().AddKeyEvent(k, down); }, NULL))
                continue;
            if (!launcher_pad_event(e)) ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type == SDL_EVENT_QUIT) exit(0);
            // a folder or .nup package dropped on the window while the game files aren't set up: chosen as if picked
            // (issue #4), the Game Files window opened to set them up
            if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) {
                if (status.empty()) fprintf(stderr, "[launcher] dropped on the window (the game files are set up): %s\n", e.drop.data);
                else if (use_typed_source(e.drop.data, "dropped on the window") && page != SETUP) {
                    bind_capture_cancel();
                    settings_save();
                    page = SETUP;
                }
            }
        }
        // extraction finished: re-check, load the background
        ls_step("updating the window and the game files' state");
        pthread_mutex_lock(&g_lock);
        bool busy = g_busy;
        pthread_mutex_unlock(&g_lock);
        static bool was_busy;
        if (was_busy && !busy) {
            status = check_game_files(g_root);
            if (status.empty()) { load_background(); art_load(); page = MAIN; }
        }
        was_busy = busy;

        {
            // one frame per refresh of the window's display: the swapchain presents without waiting (mailbox, for the
            // game's own pacing: device.c), so the start screen alone would draw as fast as the GPU goes
            static uint64_t next_frame;
            const SDL_DisplayMode *dm = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(win));
            uint64_t period = (uint64_t)(1e9 / (dm && dm->refresh_rate > 1 ? dm->refresh_rate : 60.0f)), now = plat_now_ns();
            bool on_time = next_frame > now && next_frame - now <= period;  // (else late, or the rate changed: start over)
            ls_step("waiting for the next frame");
            if (on_time) plat_sleep_until_ns(next_frame);
            next_frame = (on_time ? next_frame : now) + period;
            static const float clear_col[4] = {0.0f, 0.02f, 0.04f, 1};
            ls_step("waiting for a window image to draw in");
            if (!vk_frame_begin(clear_col)) { SDL_Delay(16); continue; }  // (minimized: nothing drawn)
            ls_step("drawing");
            ImGui_ImplVulkan_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            // the backend (manual mode, no gamepads of its own) clears HasGamepad every frame, and ImGui then drops the
            // controller presses launcher_pad_event fed in and turns gamepad navigation off: set it again while a
            // controller is connected
            if (SDL_HasGamepad()) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
            {   // (test) LARECOMP_LAUNCHER_KEYS=<frame>:<key>[,...]: a controller press at that start-screen frame,
                // let go the frame after (key: up, down, left, right, a, b, l1, r1); or a keyboard key as SDL events
                // (space, lalt, enter, esc: through the event loop, as typed)
                static struct { long at; ImGuiKey k; int sc; } tk[32];
                static int ntk = -1;
                static long tframe;
                static ImGuiKey held = ImGuiKey_None;
                static int held_sc;
                auto key_ev = [win](int sc, bool down) {  // (the window's: ImGui's backend drops other windows' keys)
                    SDL_Event ev = {};
                    ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                    ev.key.scancode = (SDL_Scancode)sc, ev.key.down = down, ev.key.windowID = SDL_GetWindowID(win);
                    ev.key.key = SDL_GetKeyFromScancode((SDL_Scancode)sc, SDL_KMOD_NONE, false);
                    SDL_PushEvent(&ev);
                };
                if (ntk < 0) {
                    ntk = 0;
                    for (const char *e = getenv("LARECOMP_LAUNCHER_KEYS"); e && *e && ntk < 32;) {
                        char name[16] = "";
                        long at = 0;
                        if (sscanf(e, "%ld:%15[a-z0-9]", &at, name) == 2) {
                            static const struct { const char *n; ImGuiKey k; } map[] = {
                                {"up", ImGuiKey_GamepadDpadUp}, {"down", ImGuiKey_GamepadDpadDown},
                                {"left", ImGuiKey_GamepadDpadLeft}, {"right", ImGuiKey_GamepadDpadRight},
                                {"a", ImGuiKey_GamepadFaceDown}, {"b", ImGuiKey_GamepadFaceRight},
                                {"l1", ImGuiKey_GamepadL1}, {"r1", ImGuiKey_GamepadR1}};
                            static const struct { const char *n; int sc; } kmap[] = {
                                {"space", SDL_SCANCODE_SPACE}, {"lalt", SDL_SCANCODE_LALT}, {"enter", SDL_SCANCODE_RETURN},
                                {"esc", SDL_SCANCODE_ESCAPE}};
                            for (auto &m : map) if (!strcmp(name, m.n)) tk[ntk].at = at, tk[ntk].sc = 0, tk[ntk++].k = m.k;
                            for (auto &m : kmap) if (!strcmp(name, m.n)) tk[ntk].at = at, tk[ntk].k = ImGuiKey_None, tk[ntk++].sc = m.sc;
                        }
                        e = strchr(e, ',');
                        e = e ? e + 1 : NULL;
                    }
                }
                tframe++;
                if (held != ImGuiKey_None) io.AddKeyEvent(held, false), held = ImGuiKey_None;
                if (held_sc) key_ev(held_sc, false), held_sc = 0;
                for (int i = 0; i < ntk; i++)
                    if (tk[i].at == tframe) {
                        if (tk[i].sc) key_ev(tk[i].sc, true), held_sc = tk[i].sc;
                        else io.AddKeyEvent(tk[i].k, true), held = tk[i].k;
                    }
                if (ntk > 0) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
                // (test) LARECOMP_LAUNCHER_DROP=<frame>:<path>: that path dropped on the window at that frame
                static const char *drop = getenv("LARECOMP_LAUNCHER_DROP");
                if (drop && atol(drop) == tframe && strchr(drop, ':')) {
                    static std::string dropped = strchr(drop, ':') + 1;
                    SDL_Event ev = {};
                    ev.type = SDL_EVENT_DROP_FILE, ev.drop.windowID = SDL_GetWindowID(win), ev.drop.data = dropped.c_str();
                    SDL_PushEvent(&ev);
                }
            }
            ImGui::NewFrame();

            ImVec2 ds = io.DisplaySize;
            float s = ds.y / 720.0f;  // layout scale (fonts are built for ~2x)
            ImGui::GetIO().FontGlobalScale = s * 0.5f;
            ImDrawList *bg = ImGui::GetBackgroundDrawList();
            if (!pics_draw(bg, ds))  // (no game files: a festival sky, blue over a paper-white horizon)
                bg->AddRectFilledMultiColor(ImVec2(0, 0), ds, IM_COL32(64, 150, 230, 255), IM_COL32(96, 176, 240, 255),
                                            IM_COL32(236, 244, 250, 255), IM_COL32(200, 226, 248, 255));
            {  // a shadow banner fading in from the left behind the menu, and one from the right behind the version
                const float stops[][2] = {{0.0f, 200}, {0.3f, 180}, {0.44f, 130}, {0.55f, 70}, {0.64f, 25}, {0.74f, 0}};
                for (int i = 0; i + 1 < (int)(sizeof stops / sizeof stops[0]); i++) {
                    ImU32 a = IM_COL32(8, 16, 36, (int)stops[i][1]), b = IM_COL32(8, 16, 36, (int)stops[i + 1][1]);
                    bg->AddRectFilledMultiColor(ImVec2(ds.x * stops[i][0], 0), ImVec2(ds.x * stops[i + 1][0], ds.y), a, b, b, a);
                }
                float y0 = ds.y - 190 * s, y1 = ds.y - 135 * s, y2 = ds.y - 40 * s, y3 = ds.y, x0r = ds.x * 0.5f;
                ImU32 c0 = IM_COL32(8, 16, 36, 0), c1 = IM_COL32(8, 16, 36, 235);
                bg->AddRectFilledMultiColor(ImVec2(x0r, y0), ImVec2(ds.x, y1), c0, c0, c1, c0);  // (feathered top)
                bg->AddRectFilledMultiColor(ImVec2(x0r, y1), ImVec2(ds.x, y2), c0, c1, c1, c0);
                bg->AddRectFilledMultiColor(ImVec2(x0r, y2), ImVec2(ds.x, y3), c0, c1, c0, c0);  // (feathered bottom)
            }
            // the festival's pennants across the top (and the fade from / to white paper in front of everything)
            float open = curtain_open(), side_w, valance_h;
            draw_stage(open < 1 ? ImGui::GetForegroundDrawList() : bg, ds, s, open, &side_w, &valance_h);
            bool closing = g_close_t0 >= 0;

            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ds);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
            ImGui::Begin("##launcher", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
            ImGui::SetScrollX(0);  // (the start screen never scrolls: a stray nav move mustn't shift it)
            ImGui::SetScrollY(0);
            float x0 = side_w + 70 * s;  // (room for the cursor's brackets at the words' left)
            ImGui::SetCursorPos(ImVec2(x0, 120 * s));
            ImGui::PushFont(g_font_title);
            if (page == MAIN && g_art[ART_LOGO].id) {
                // the game's title logo, RECOMPILED on a paper tag under its banner
                ImDrawList *dl = ImGui::GetWindowDrawList();
                ImVec2 o = ImGui::GetWindowPos();
                float lw = 450 * s, lh = lw * g_art[ART_LOGO].h / g_art[ART_LOGO].w;
                ImVec2 p(o.x + x0 - lw * 0.075f, o.y + valance_h - 4 * s);  // (the logo's own margin at its left)
                dl->AddImage(ART_TEX(ART_LOGO), ImVec2(p.x + 3 * s, p.y + 5 * s), ImVec2(p.x + lw + 3 * s, p.y + lh + 5 * s),
                             ImVec2(0, 0), ImVec2(1, 1), IM_COL32(8, 16, 36, 110));  // (its shadow)
                dl->AddImage(ART_TEX(ART_LOGO), p, ImVec2(p.x + lw, p.y + lh));
                ImFont *f = g_font_small;
                float ts = 19 * s, sp = ts * 0.42f;
                const char *t = "RECOMPILED";
                float tw = 0;
                for (const char *c = t; *c; c++) {
                    char ch[2] = {*c, 0};
                    tw += f->CalcTextSizeA(ts, FLT_MAX, 0, ch).x + (c[1] ? sp : 0);
                }
                float th = ts * 1.05f, pad = ts * 0.75f, cx = p.x + lw * 0.515f, ty = p.y + lh - 2 * s;
                ImVec2 a(cx - tw * 0.5f - pad, ty), b(cx + tw * 0.5f + pad, ty + th + ts * 0.3f);
                int v0 = dl->VtxBuffer.Size;
                dl->AddRectFilled(ImVec2(a.x + 2 * s, a.y + 3 * s), ImVec2(b.x + 2 * s, b.y + 3 * s), IM_COL32(8, 16, 36, 90), 4 * s);
                dl->AddRectFilled(a, b, IM_COL32(255, 249, 232, 255), 4 * s);
                dl->AddRect(ImVec2(a.x + 3 * s, a.y + 3 * s), ImVec2(b.x - 3 * s, b.y - 3 * s), IM_COL32(200, 150, 60, 255), 3 * s,
                            0, 1.4f * s);
                text_spaced(dl, f, ts, ImVec2(cx - tw * 0.5f, a.y + (b.y - a.y - th) * 0.5f - ts * 0.08f), IM_COL32(160, 26, 30, 255),
                            t, sp, 0);
                rotate_since(dl, v0, ImVec2(cx, (a.y + b.y) * 0.5f), -0.035f);
            } else if (page == MAIN) {  // (not behind the Settings / Game Files windows; no game files: the title as text)
                // PAPER MARIO in the logo's yellow to orange, THE ORIGAMI KING under it, a gold rule, RECOMPILED
                // in the star's yellow
                ImDrawList *dl = ImGui::GetWindowDrawList();
                ImFont *f = ImGui::GetFont();
                float fs = ImGui::GetFontSize() * 0.92f;
                const char *t = "PAPER MARIO";
                ImVec2 p = ImGui::GetCursorScreenPos();
                text_fx(dl, f, fs, p, IM_COL32(255, 222, 80, 255), IM_COL32(246, 118, 32, 255), t, 3 * s);
                ImVec2 tsz = f->CalcTextSizeA(fs, FLT_MAX, 0, t);
                float sub = fs * 0.36f, y = p.y + tsz.y * 0.86f;
                float wr = text_spaced(dl, f, sub, ImVec2(p.x + 4 * s, y), theme::u32(theme::heading), "THE ORIGAMI KING", sub * 0.16f,
                                       1.5f * s);
                float ry = y + sub * 1.25f;
                dl->AddRectFilledMultiColor(ImVec2(p.x + 4 * s, ry), ImVec2(p.x + 4 * s + fmaxf(wr, tsz.x * 0.62f), ry + 2 * s),
                                            theme::u32(theme::accent, 0.9f), theme::u32(theme::accent, 0.0f),
                                            theme::u32(theme::accent, 0.0f), theme::u32(theme::accent, 0.9f));
                text_spaced(dl, f, sub * 0.62f, ImVec2(p.x + 4 * s, ry + 8 * s), theme::u32(theme::accent), "RECOMPILED",
                            sub * 0.5f, 1.0f * s);
                ImGui::Dummy(ImVec2(tsz.x, ry + 8 * s + sub - p.y));
            }
            ImGui::PopFont();
            ImGui::SetCursorPos(ImVec2(x0, 285 * s));
            // typing in a text field / the on-screen keyboard (osk.h): B / Esc are for it, not "back" (from the frame
            // before too, so the Esc that ends the typing doesn't also leave the page)
            static bool typed_before;
            bool typing = typed_before || ui_text_busy();

            UpdateInfo upd;  // (runtime/update.c: a newer release, or one being installed)
            float upd_f = 0;
            int upd_s = update_state(&upd, &upd_f, NULL, 0);
            bool updating = upd_s == UPD_DOWNLOADING || upd_s == UPD_INSTALLING || upd_s == UPD_DONE;
            if (page == MAIN) {
                // (waiting for the shaders or an update: the panel in front has the input; the curtains closing on
                // PLAY: nothing more to choose)
                ImGui::BeginDisabled(wait_shaders || updating || closing);
                {  // the items close together, the block anchored where QUIT always was (the gap to the status line
                   // stays). Above QUIT: PLAY, SETTINGS, DISCORD, BUY ME A COFFEE, and UPDATE / SET UP GAME FILES when
                   // they're shown - closer together then, rather than the block up into the title
                    ImGui::PushFont(g_font_menu);
                    float h = ImGui::CalcTextSize("A").y, sp = ImGui::GetStyle().ItemSpacing.y;
                    ImGui::PopFont();
                    auto pitch = [&](float gap) { return h + 6 + gap * h + (gap >= 0 ? 2 : 1) * sp; };
                    bool upd_item = upd_s == UPD_AVAILABLE || (upd_s == UPD_FAILED && upd.tag[0]);
                    int above = 4 + upd_item + (!status.empty() || busy);
                    // (the room: four items under the title logo, half an item more under the shorter text title)
                    float room = (g_art[ART_LOGO].id ? 4 : 4.5f) * pitch(-0.18f), step = fminf(pitch(-0.18f), room / above);
                    g_menu_gap = (step - h - 6 - sp) / h;  // (pitch() solved for the gap)
                    ImGui::SetCursorPosY(285 * s + 3 * pitch(0.35f) - above * step);
                }
                bool hov = false;
                ImGui::SetCursorPosX(x0);
                static bool focused_once;
                if (!focused_once || g_sync_closed) { ImGui::SetKeyboardFocusHere(); focused_once = true, g_sync_closed = false; }
                bool pressed = menu_item("PLAY", status.empty(), &hov);
                // first PLAY ever: how to reach our menu, then the game
                if (pressed) {
                    if (!g_settings.menu_tip_seen) ImGui::OpenPopup("##menutip");
                    else play = true;
                }
                if (g_tip_test) ImGui::OpenPopup("##menutip"), g_tip_test = false;
                if (menu_tip(s)) play = true;
                if (upd_s == UPD_AVAILABLE || (upd_s == UPD_FAILED && upd.tag[0])) {  // (a newer release: issue #36)
                    ImGui::SetCursorPosX(x0);
                    std::string l = std::string("UPDATE TO ") + (upd.tag[0] == 'v' ? upd.tag + 1 : upd.tag);
                    if (menu_item(l.c_str(), true) || g_update_test) ImGui::OpenPopup("##update"), g_update_test = false;
                }
                {   // (an install that failed: the dialog again, saying so)
                    static int was = UPD_IDLE;
                    if (upd_s == UPD_FAILED && (was == UPD_DOWNLOADING || was == UPD_INSTALLING)) ImGui::OpenPopup("##update");
                    was = upd_s;
                }
                update_popup(s);
                sync_popup(s);  // (save sync: both saves changed - which to keep)
                ImGui::SetCursorPosX(x0);
                if (g_refocus == SETTINGS) ImGui::SetKeyboardFocusHere(), g_refocus = MAIN;  // (back from Settings: it
                if (menu_item("SETTINGS", true)) {                                             //  stays selected)
                    static bool opened;
                    menu_tabs_focus(!opened);  // (first time this session: Prelaunch; later: the selected tab)
                    opened = true;
                    page = SETTINGS;
                }
                if (!status.empty() || busy) {  // (once set up, the game files are kept up in Settings > Prelaunch)
                    ImGui::SetCursorPosX(x0);
                    if (g_refocus == SETUP) ImGui::SetKeyboardFocusHere(), g_refocus = MAIN;
                    if (menu_item("SET UP GAME FILES", !busy)) page = SETUP;
                }
                ImGui::SetCursorPosX(x0);
                if (*DISCORD_INVITE && menu_item("DISCORD", true)) {  // (the project's server, as the README links it: chat and news)
                    fprintf(stderr, "[launcher] opening the Discord invite\n");
                    SDL_OpenURL(DISCORD_INVITE);
                }
                ImGui::SetCursorPosX(x0);
                if (menu_item("BUY ME A COFFEE", true)) {  // (supporting the project, as the README's badge links it)
                    fprintf(stderr, "[launcher] opening Buy Me a Coffee\n");
                    SDL_OpenURL(SUPPORT_URL);
                }
                ImGui::SetCursorPosX(x0);
                if (menu_item("QUIT", true)) exit(0);
                g_menu_gap = 0.35f;
                ImGui::EndDisabled();
            } else if (page == SETTINGS) {
                // the in-game menu's tabs (runtime/ui/menu.mm), in a window like the in-game one; tabs that need a
                // loaded game say so
                float sc = ds.y / 1080.0f, w = fminf(ds.x * 0.9f, 1500 * sc), h = ds.y - 2 * 18 * sc;  // (all the height: a slim margin)
                ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetWindowPos(), ImVec2(ImGui::GetWindowPos().x + ds.x,
                                                          ImGui::GetWindowPos().y + ds.y), IM_COL32(0, 0, 0, 110));
                ImVec2 wp = ImGui::GetWindowPos();
                ImGui::SetCursorScreenPos(ImVec2(wp.x + (ds.x - w) * 0.5f, wp.y + (ds.y - h) * 0.5f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));  // (menu_window_header draws the panel)
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * sc, 24 * sc));
                ImGui::BeginChild("##settings", ImVec2(w, h), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NavFlattened);
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
                ImGui::PushFont(g_font_small);
                // the in-game menu's look: the frame, the title and a close X in the corner (B / Esc too)
                bool back = menu_window_header(sc, g_font_menu, "SETTINGS");
                bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);  // (before the pages run, like the menu)
                menu_tabs_draw(sc, g_font_small, g_font_menu, false, prelaunch_tab);
                int cap_dev;
                bind_capture_active(&cap_dev, NULL, NULL);
                if (!popup && !typing && cap_dev < 0 && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                    (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
                    back = true;
                ImGui::PopFont();
                ImGui::EndChild();
                if (back) {
                    bind_capture_cancel();
                    settings_save();
                    page = MAIN, g_refocus = SETTINGS;
                }
            } else {
                // SETUP: the game files, in a window like Settings (option rows: runtime/ui/option_rows.h) - choose the
                // folder with the game files, set up; once set up, delete. Each row's explanation on the right.
                float sc = ds.y / 1080.0f, w = fminf(ds.x * 0.9f, 1500 * sc), h = ds.y - 2 * 18 * sc;
                ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetWindowPos(), ImVec2(ImGui::GetWindowPos().x + ds.x,
                                                          ImGui::GetWindowPos().y + ds.y), IM_COL32(0, 0, 0, 110));
                ImVec2 wp = ImGui::GetWindowPos();
                ImGui::SetCursorScreenPos(ImVec2(wp.x + (ds.x - w) * 0.5f, wp.y + (ds.y - h) * 0.5f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));  // (menu_window_header draws the panel)
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * sc, 24 * sc));
                ImGui::BeginChild("##setup", ImVec2(w, h), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NavFlattened);
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
                ImGui::PushFont(g_font_small);
                // Settings' card, title and close X (B / Esc too; not while setting up: the progress panel is in front)
                bool back = menu_window_header(sc, g_font_menu, "GAME FILES") && !busy;
                ImGui::Spacing();

                pthread_mutex_lock(&g_lock);
                std::string src = g_src, job = g_job, job_hint = g_job_hint;
                bool failed = g_job_failed;
                pthread_mutex_unlock(&g_lock);
                bool ready = status.empty() && !busy;  // (set up: the window offers to delete them)
                static double files_gb = -1;
                // chosen: "Selected" with a green check (long paths ran over the label); the path is in the
                // explanation, and choosing again opens the picker again
                std::string src_v = src.empty() ? "Choose..." : "Selected";
                auto check_left_of_value = [&](const std::string &v) {
                    if (v != "Selected") return;
                    ImVec2 rb = ImGui::GetItemRectMax(), ra = ImGui::GetItemRectMin();
                    float fs = ImGui::GetFontSize(), vw = ImGui::CalcTextSize(v.c_str()).x;
                    float x = rb.x - 16 * sc - vw - fs * 0.95f, cy = (ra.y + rb.y) * 0.5f, u = fs * 0.62f;
                    ImU32 g = IM_COL32(120, 220, 120, 255);
                    ImDrawList *dl = ImGui::GetWindowDrawList();
                    dl->AddLine(ImVec2(x, cy), ImVec2(x + u * 0.35f, cy + u * 0.35f), g, fs * 0.11f);
                    dl->AddLine(ImVec2(x + u * 0.35f, cy + u * 0.35f), ImVec2(x + u, cy - u * 0.4f), g, fs * 0.11f);
                };
                bool src_pkg = !src.empty() && !is_dir(src);  // (a package chosen, not a folder)
                std::string src_d = "The folder with your own game folders (exefs/romfs) of Paper Mario: The Origami King for "
                                    "Nintendo Switch, version 1.0.1. The game isn't included with OrigamiRecomp.";
                std::string pkg_d = "Or your own game package (.nup) of Paper Mario: The Origami King for Nintendo Switch, "
                                    "version 1.0.1: the game files are unpacked from it.";
                if (!src.empty()) (src_pkg ? pkg_d : src_d) += "\n\nChosen: " + src;
                // the step that's running / its result, under the rows and in the Set up row's explanation
                const std::string &job_line = job;
                std::string ex_d = "Copies the game files OrigamiRecomp needs and recompiles the game from them. This only "
                                   "needs to be done once and may take a while. Your own files aren't changed.";
                if (src.empty() && !g_earlier.empty())
                    ex_d = "Uses the game files of your earlier copy of OrigamiRecomp, in " + g_earlier + " (that copy stays "
                           "as it is), and brings over its saves and settings.";
                else if (src.empty() && status == FILES_INCOMPLETE)
                    ex_d = "Choose your game files folder above first: some of the game's files are missing from "
                           "OrigamiRecomp's copy.";
                else if (src.empty() && check_copied_files(g_root).empty())
                    ex_d = "Recompiles the game for this version of OrigamiRecomp. Your game files and saves stay as they are.";
                if (!job.empty()) ex_d += "\n\n" + job + (job_hint.empty() ? "" : ".\n" + job_hint);

                // the controller's cursor starts on the first row (not the X), a few frames while the window lays out
                static int seen_frame = -10, focus_first;  // (not drawn last frame: the window has just opened)
                if (seen_frame != ImGui::GetFrameCount() - 1) focus_first = 4;
                seen_frame = ImGui::GetFrameCount();
                auto first_row = [&] {
                    if (focus_first > 0 && focus_first--) ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
                };
                opt_begin("##files", sc);
                static std::string src_before;  // (a new choice: the explanation shows it, "Chosen: ...")
                if (src != src_before) src_before = src, opt_desc_refresh();
                if (!ready) {
                    opt_section("Your copy of the game");
                    if (busy) opt_disable_next();
                    std::string folder_v = src_pkg ? "Choose..." : src_v, pkg_v = src_pkg ? src_v : "Choose...";
                    if (opt_action("Game files folder", folder_v.c_str(), src_d.c_str(), true)) {
                        fprintf(stderr, "[launcher] the folder picker asked for\n");
                        SDL_ShowOpenFolderDialog(picked, NULL, win, NULL, false);
                    }
                    check_left_of_value(folder_v);
                    first_row();
                    if (busy) opt_disable_next();
                    static const SDL_DialogFileFilter nup_filter[] = {{"Switch game package (.nup)", "nup"}};
                    if (opt_action("Game package (.nup)", pkg_v.c_str(), pkg_d.c_str(), true)) {
                        fprintf(stderr, "[launcher] the .nup file picker asked for\n");
                        SDL_ShowOpenFileDialog(picked, NULL, win, nup_filter, 1, NULL, false);
                    }
                    check_left_of_value(pkg_v);
                    // the path typed in instead (issue #4: a desktop where no picker opens; a Steam Deck in Game Mode,
                    // with the on-screen keyboard), cleared once it's taken
                    static char typed[1024];
                    std::string typed_d = "Or type the path of the game files folder (the one with exefs and romfs) or of "
                                          "the .nup package, then Enter. Dragging the folder or package onto this window "
                                          "works too.";
                    if (!src.empty()) typed_d += "\n\nChosen: " + src;
                    if (busy) opt_disable_next();
                    if (opt_text("Or type its path", typed, sizeof typed, "Type...", typed_d.c_str()) &&
                        use_typed_source(typed, "typed in"))
                        typed[0] = 0;
                    opt_section("Set up");
                    if (busy) opt_disable_next();
                    if (opt_toggle("Use all processor cores", &g_settings.setup_all_cores, true,
                                   "Recompiles on every core of your processor, so setup finishes sooner.\n\nTurn it off "
                                   "if setup fails, or your PC freezes or restarts during it: half the cores, slower but "
                                   "easier on the processor."))
                        settings_save();
                    if (busy || (src.empty() && g_earlier.empty() &&
                                 (!check_copied_files(g_root).empty() || status == FILES_INCOMPLETE)))
                        opt_disable_next();
                    if (opt_action("Set up game files", busy ? "Working..." : "", ex_d.c_str(), true)) {
                        pthread_mutex_lock(&g_lock);
                        g_busy = true;
                        pthread_mutex_unlock(&g_lock);
                        pthread_t t;
                        pthread_create(&t, NULL, extract_thread, NULL);
                        pthread_detach(t);
                    }
                    files_gb = -1;  // (re-measured after a setup)
                } else {
                    // DELETE: frees OrigamiRecomp's copy (runtime/paths.c removes only what the setup made, only inside
                    // the data root). Saves, settings and the user's own files stay.
                    if (files_gb < 0) files_gb = rt_game_files_size(g_root.c_str()) / 1e9;
                    char gb[32];
                    snprintf(gb, sizeof gb, "%.1f GB", files_gb);
                    opt_section("Game files");
                    if (!g_confirm_delete) {
                        if (opt_action("Delete game files", gb, "Frees the space OrigamiRecomp's copy of the game files takes. "
                                       "Saves and settings are kept, and your own game files aren't touched: you can "
                                       "set the game files up again from them.", true))
                            g_confirm_delete = true;
                        first_row();
                    } else {
                        if (opt_action("Yes, delete them", gb, "Deletes the extracted game files now.", true)) {
                            bool ok = rt_remove_game_files(g_root.c_str());
                            status = check_game_files(g_root);
                            if (ok) set_job("Game files deleted.");
                            else set_job("Couldn't delete the game files", true, "They aren't in OrigamiRecomp's data folder, "
                                         "so they were left alone.");
                            if (!status.empty()) bg_close(), vk_imgui_texture_free(g_bg), g_bg = 0;
                            g_confirm_delete = false, files_gb = -1;
                        }
                        if (opt_action("Cancel", "", "Keeps the game files.", true)) g_confirm_delete = false;
                    }
                }
                if (!job_line.empty()) {  // the current step / result
                    ImGui::Dummy(ImVec2(0, 14 * sc));
                    ImGui::PushTextWrapPos(0);
                    ImGui::TextColored(failed ? theme::bad : busy ? theme::accent : theme::good, "%s", job_line.c_str());
                    if (failed && !job_hint.empty())  // (what to do next, in the rows' own text colour)
                        ImGui::TextColored(ImVec4(0.86f, 0.85f, 0.80f, 1), "%s", job_hint.c_str());
                    ImGui::PopTextWrapPos();
                }
                opt_end();
                if (g_confirm_delete && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                                         ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
                    g_confirm_delete = false;  // (B / Esc: back out of the question first)
                else if (!busy && !typing && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                                              ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
                    back = true;
                ImGui::PopFont();
                ImGui::EndChild();
                if (back && !busy) {
                    settings_save();
                    g_confirm_delete = false;
                    page = MAIN, g_refocus = SETUP;
                }
                static bool test_busy = getenv("LARECOMP_LAUNCHER_SHOT") && strstr(getenv("LARECOMP_LAUNCHER_SHOT"), ":extracting");
                if (busy || test_busy) {  // extracting: everything dimmed, a progress bar in front (input waits)
                    float f = test_busy ? 0.42f : extract_progress();
                    // (while the game code is built: what's happening, on whose files - runtime/gamebuild.c)
                    bool recompiling = g_build_frac >= 0;
                    int kind = test_busy ? SETUP_NEW : (int)g_setup_kind;
                    const char *title = recompiling ? (kind == SETUP_NEW ? "Recompiling the game" : "Updating the game")
                                        : kind == SETUP_EARLIER ? "Bringing over your game files" : "Setting up the game files";
                    const char *notes[] = {
                        !recompiling ? "From your earlier copy of OrigamiRecomp, which stays as it is."
                        : kind == SETUP_NEW ? "This only needs to be done once and may take a while."
                                            : "Once for this version; it may take a while. Your game files and saves stay."};
                    char line[200];
                    snprintf(line, sizeof line, "%s   %d%%", test_busy ? "Setting up the game files..." : job.c_str(),
                             (int)(f * 100));
                    progress_panel(ds, sc, title, line, notes, recompiling || kind == SETUP_EARLIER ? 1 : 0, f);
                }
            }

            // status (lower left) and version (lower right) - not under the Settings / Game Files windows
            if (page == MAIN) {
            ImGui::PushFont(g_font_small);
            ImGui::SetCursorPos(ImVec2(x0, ds.y - 118 * s));
            if (status.empty()) {
                {  // a check mark
                    ImVec2 p = ImGui::GetCursorScreenPos();
                    float u = ImGui::GetTextLineHeight();
                    ImDrawList *dl = ImGui::GetWindowDrawList();
                    {
                        ImU32 g = IM_COL32(140, 230, 140, 255);
                        dl->AddLine(ImVec2(p.x + u * 0.1f, p.y + u * 0.55f), ImVec2(p.x + u * 0.35f, p.y + u * 0.8f), g, u * 0.12f);
                        dl->AddLine(ImVec2(p.x + u * 0.35f, p.y + u * 0.8f), ImVec2(p.x + u * 0.85f, p.y + u * 0.2f), g, u * 0.12f);
                    }
                    ImGui::SetCursorPosX(x0 + u * 1.3f);
                }
                ImGui::TextColored(theme::good, "Game files ready.");
                ImGui::SetCursorPosX(x0);
                ImGui::TextColored(theme::text_dim, "Nintendo Switch  \xc2\xb7  v1.0.1");
            } else {
                ImGui::TextColored(theme::warn, "!  %s", busy ? "Setting up the game files..." : status.c_str());
                ImGui::SetCursorPosX(x0);
                ImGui::TextDisabled("Set up the game files to play.");
            }
            {   // save sync, when it's on (runtime/save_sync.c)
                RecompSavesStatus st;
                recomp_saves_status(&st);
                if (st.phase != RECOMP_SAVES_OFF) {
                    bool warn = st.phase == RECOMP_SAVES_CONFLICT || st.phase == RECOMP_SAVES_FAILED;
                    ImGui::SetCursorPosX(x0);
                    ImGui::TextColored(warn ? theme::warn : theme::text_dim, "Save sync: %s", sync_word(st));
                }
            }
            if (const char *f = getenv("LARECOMP_LAUNCHER_FONT")) {  // (test) which typeface this window shows
                const char *b = strrchr(f, '/');
                ImGui::GetWindowDrawList()->AddText(ImVec2(ImGui::GetWindowPos().x + 20 * s, ImGui::GetWindowPos().y + 16 * s),
                                                    IM_COL32(255, 255, 255, 255), b ? b + 1 : f);
            }
            {  // OrigamiRecomp and the build (lower right), on the shadow banner from the right
                ImDrawList *dl = ImGui::GetWindowDrawList();
                ImFont *font = ImGui::GetFont();
                float fs = ImGui::GetFontSize(), right = ImGui::GetWindowPos().x + ds.x - side_w - 50 * s;
                auto text = [&](ImVec2 p, float size, ImU32 col, const char *t) {
                    for (float d : {2.5f, 1.5f, 0.8f}) dl->AddText(font, size, ImVec2(p.x + d * s, p.y + d * s), IM_COL32(60, 10, 6, 160), t);
                    dl->AddText(font, size, p, col, t);
                };
                std::string ver = tag_label(LARECOMP_VERSION);
                float vs = fs * 1.4f, y = ImGui::GetWindowPos().y + ds.y - 134 * s;
                ImVec2 vsz = font->CalcTextSizeA(vs, FLT_MAX, 0, ver.c_str());
                text(ImVec2(right - vsz.x, y), vs, IM_COL32(255, 255, 255, 255), ver.c_str());
                const char *name = "OrigamiRecomp";
                ImVec2 nsz = font->CalcTextSizeA(fs, FLT_MAX, 0, name);
                text(ImVec2(right - nsz.x, y + vsz.y + 2 * s), fs, theme::u32(theme::accent), name);
            }
            ImGui::PopFont();
            }
            ImGui::End();
            ImGui::PopStyleColor();
            osk_draw(g_font_menu, s * 0.7f);  // (a text field activated with the controller)
            typed_before = ui_text_busy();

            {   // PLAY while the shader pre-load runs: wait for it (B / back: play now, the game takes what's ready)
                int done = 0, total = 0;
                bool loading = vk_preload_progress(&done, &total);
                if (autoplay) play = true, autoplay = false;
                if (play && loading) play = false, wait_shaders = true;
                if (wait_shaders && !loading) play = true, wait_shaders = false;
                if (wait_shaders && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                                     ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
                    play = true, wait_shaders = false;
                if (wait_shaders || wait_test) {
                    if (wait_test) done = 1234, total = 2900;
                    char line[160];
                    int sdone, stotal;
                    vk_preload_seed_progress(&sdone, &stotal);
                    if (total) snprintf(line, sizeof line, "%d of %d   %d%%", done, total, (int)(100.0 * done / total));
                    else if (stotal) snprintf(line, sizeof line, "Finding the game's shaders: %d of %d", sdone, stotal);
                    else snprintf(line, sizeof line, "Reading the shader record...");
                    char now_line[96];  // (back as bound on the keyboard: Left Alt by default, menu.mm menu_key_event)
                    snprintf(now_line, sizeof now_line, "B / %s: play now - the rest loads while you play.",
                             bind_key_label(g_bind_key[BIND_MENU_BACK]));
                    const char *notes[] = {"The game's shaders, so nothing pops in or hitches the first time you see it.",
                                           now_line};
                    progress_panel(ds, ds.y / 1080.0f, "Loading shaders", line, notes, 2, total ? (float)done / total : 0);
                }
            }

            {   // an update being installed (runtime/update.c): its progress in front
                if (updating) {
                    char line[160], title[80];
                    snprintf(title, sizeof title, "Updating to %s", upd.tag[0] == 'v' ? upd.tag + 1 : upd.tag);
                    if (upd_s == UPD_DOWNLOADING && upd.size)
                        snprintf(line, sizeof line, "Downloading: %.0f of %.0f MB", upd_f * upd.size / 1e6, upd.size / 1e6);
                    else snprintf(line, sizeof line, upd_s == UPD_DOWNLOADING ? "Downloading..." :
                                                     upd_s == UPD_INSTALLING ? "Installing..." : "Restarting...");
                    const char *notes[] = {"Your game files, saves and settings stay."};
                    progress_panel(ds, ds.y / 1080.0f, title, line, notes, 1, upd_s == UPD_DOWNLOADING ? upd_f : 1);
                }
            }

            ImGui::Render();
            ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)vk_frame_cmd());
            bool shot = shot_at && ++frame == shot_at;
            ls_step("presenting the frame");
            vk_frame_end(shot ? getenv("LARECOMP_SHOT_PATH") ? getenv("LARECOMP_SHOT_PATH") : "build/launcher.png" : NULL);
            ls_step("drawing");
            if (shot) exit(0);
            // PLAY: the curtains close first, then the game (the frames until then keep drawing them)
            static const char *close_test = getenv("LARECOMP_LAUNCHER_CLOSE");  // (test: PLAY at that frame, with
            if (close_test && frame == atol(close_test)) play = true;              //  LARECOMP_LAUNCHER_SHOT's count)
            double now_s = SDL_GetTicksNS() / 1e9;
            if (play && !g_curtain_instant && g_close_t0 < 0) g_close_t0 = now_s, play = false;
            else if (g_close_t0 >= 0 && now_s - g_close_t0 >= CURTAIN_CLOSE_S + 0.05) play = true;
            static int restart_in = 3;  // (installed: "Restarting..." on screen, then the new version)
            if (upd_s == UPD_DONE && --restart_in <= 0) {
                settings_save();
                update_restart();
            }
        }
    }
    // play: hand the window to the game
    g_ls_step.store(nullptr);
    settings_save();
    bg_close();
    art_free();
    vk_imgui_texture_free(g_bg);
    vk_imgui_backend_shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(prev_ctx);
    g_bg = 0;
    g_start_screen = 0;
}
