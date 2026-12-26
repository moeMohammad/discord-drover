#ifndef DROVER_ENV_HELPER_H
#define DROVER_ENV_HELPER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Build a filtered copy of envp for child processes.
 * - If propagate == true: ensures preload_var (e.g. "LD_PRELOAD" or "DYLD_INSERT_LIBRARIES")
 *   contains lib_path, and preserves DROVER_CONFIG/DROVER_PACKET if present.
 * - If propagate == false: strips lib_path from preload_var (leaving any other preload entries
 *   intact, or removing preload_var if empty) and drops DROVER_FORCE_ACTIVE so external apps
 *   spawned by Discord (browsers, xdg-open, open) do not load libdrover.
 * Caller frees the returned array with drover_env_free(). Returns NULL on OOM (caller should
 * fall back to original envp). */
char **drover_env_prepare_child(char *const envp[], const char *preload_var,
                                const char *lib_path, bool propagate);

void drover_env_free(char **envp);

#ifdef __cplusplus
}
#endif

#endif /* DROVER_ENV_HELPER_H */
