// Save sync (runtime/save_sync.c): the save goes up to the player's own save server and comes back from it on their
// other devices (the shared recomp-saves engine in runtime/sync, whose calls recomp_saves_c.h has). On only when
// user/save_server.json exists, never in test runs.
#pragma once
#include "sync/recomp_saves_c.h"

#ifdef __cplusplus
extern "C" {
#endif

// at startup, once the data root is known (not for --prepare)
void save_sync_start(void);

#ifdef __cplusplus
}
#endif
