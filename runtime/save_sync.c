// Save sync (save_sync.h): the game's save, user/save/save_0 (cf.bin, dataNN.bin), synced through the shared
// recomp-saves engine (runtime/sync, C++17: copied from the recomp-saves project unchanged) as the server's game
// "origami", set "saves". The engine asks the server before PLAY and downloads a newer save, uploads each save the game
// commits, and asks the player which save to keep when both changed. The hooks: runtime/main.c (here, before each
// boot, after each teardown), services/fs.c (the game's Commit), nvn/vulkan/device.c (quitting), and the "Save sync"
// parts of the start screen (ui/launcher.mm) and the in-game menu's Quit tab (ui/menu.mm). Each step is an "[sync]"
// line in the session log.
#include <stdlib.h>
#include <string.h>

#include "paths.h"
#include "rt.h"
#include "save_sync.h"

#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"
#endif

static void sync_log(const char *line) { LOG("[sync] %s\n", line); }

static const char *sync_note(void) {  // where the player is, sent with each upload: the area (runtime/hle/game.c)
    extern const char *game_level_name(void);
    const char *a = game_level_name();
    return a && strcmp(a, "-") ? a : NULL;
}

// Test runs (scripted, hidden, start-screen shots, a scratch save folder) never sync - LARECOMP_SYNC_TEST=1 lets one
// that tests the sync itself, against a server of its own
static bool test_run(void) {
    static const char *const marks[] = {"LARECOMP_INPUT", "LARECOMP_HOST_INPUT", "LARECOMP_BIND_TEST", "LARECOMP_HIDDEN",
                                        "LARECOMP_NO_LAUNCHER", "LARECOMP_LAUNCHER_SHOT", "LARECOMP_LAUNCHER_AUTOPLAY",
                                        "LARECOMP_LAUNCHER_KEYS", "LARECOMP_WINDOW_SHOT", "LARECOMP_REBOOT_AT"};
    for (size_t i = 0; i < sizeof marks / sizeof *marks; i++)
        if (getenv(marks[i])) return true;
    const char *v = getenv("LARECOMP_NO_USER_INPUT");
    return v && atoi(v) != 0;
}

void save_sync_start(void) {
    if (getenv("LARECOMP_SAVE_DIR")) return;  // (a test's own save folder: never synced)
    const char *t = getenv("LARECOMP_SYNC_TEST");
    if (test_run() && !(t && atoi(t))) return;
    char user[1100], save[1200], version[64];
    snprintf(user, sizeof user, "%s" SEP "user", rt_data_root());
    snprintf(save, sizeof save, "%s" SEP "save" SEP "save_0", user);  // (services/fs.c: the game's save mount)
    extern const char *rt_version(void);  // runtime/ui/launcher.mm
    snprintf(version, sizeof version, "OrigamiRecomp %s", rt_version());
    static const char *const skip[] = {"*.pending", NULL};  // (a save being written: services/fs.c, renamed at the Commit)
    RecompSavesSetup s = {.game = "origami", .set = "saves", .user_dir = user, .save_dir = save, .skip = skip,
                          .port_version = version, .log = sync_log, .note = sync_note};
    recomp_saves_start(&s);
}
