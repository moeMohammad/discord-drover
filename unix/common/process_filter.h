#ifndef DROVER_PROCESS_FILTER_H
#define DROVER_PROCESS_FILTER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns true if the current process executable is any Discord client,
 * Phoenix client, helper, media engine, or updater process (or DROVER_FORCE_ACTIVE=1). */
bool drover_is_discord_process_path(const char *exe_path);

/* Returns true if an exec/posix_spawn target should KEEP Drover preload env vars
 * (Discord binaries, Phoenix binaries, helpers, updaters, and /bin/sh wrapper scripts). */
bool drover_should_propagate_to_child(const char *target_path);

#ifdef __cplusplus
}
#endif

#endif /* DROVER_PROCESS_FILTER_H */
