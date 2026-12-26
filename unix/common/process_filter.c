#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "process_filter.h"
#include "drover_config.h"

#include <ctype.h>
#include <string.h>
#include <strings.h>

static const char *basename_of(const char *path) {
    if (!path) {
        return "";
    }
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) {
        return false;
    }
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] != '\0' &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

bool drover_is_discord_process_path(const char *exe_path) {
    const char *force = drover_raw_getenv("DROVER_FORCE_ACTIVE");
    if (force && (strcmp(force, "1") == 0 || strcasecmp(force, "true") == 0)) {
        return true;
    }
    if (!exe_path || exe_path[0] == '\0') {
        return false;
    }

    const char *base = basename_of(exe_path);

    /* Exact matches across Linux & macOS original Electron + Phoenix + helpers + updaters */
    if (strcasecmp(base, "Discord") == 0 ||
        strcasecmp(base, "DiscordPTB") == 0 ||
        strcasecmp(base, "Discord PTB") == 0 ||
        strcasecmp(base, "DiscordCanary") == 0 ||
        strcasecmp(base, "Discord Canary") == 0 ||
        strcasecmp(base, "DiscordDevelopment") == 0 ||
        strcasecmp(base, "Discord Development") == 0 ||
        strcasecmp(base, "discord-phoenix") == 0 ||
        strcasecmp(base, "discord_media") == 0 ||
        strcasecmp(base, "discord-phoenix-cef-helper") == 0 ||
        strcasecmp(base, "discord-desktop-crash-handler") == 0 ||
        strcasecmp(base, "discord-openh264-helper") == 0 ||
        strcasecmp(base, "updater_bootstrap") == 0 ||
        strcasecmp(base, "updater_launcher") == 0 ||
        strcasecmp(base, "gpu_encoder_helper") == 0 ||
        strcasecmp(base, "video-codec-probe") == 0 ||
        strncasecmp(base, "Discord Helper", 14) == 0 ||
        strncasecmp(base, "DiscordPTB Helper", 17) == 0 ||
        strncasecmp(base, "Discord PTB Helper", 18) == 0 ||
        strncasecmp(base, "DiscordCanary Helper", 20) == 0 ||
        strncasecmp(base, "Discord Canary Helper", 21) == 0 ||
        strncasecmp(base, "DiscordDevelopment Helper", 25) == 0 ||
        strncasecmp(base, "Discord Development Helper", 26) == 0 ||
        strncasecmp(base, "discord-phoenix", 15) == 0) {
        return true;
    }

    /* Fallback: binary residing inside a Discord/Phoenix host directory */
    if (contains_ci(exe_path, "/discord/") ||
        contains_ci(exe_path, "/discordptb/") ||
        contains_ci(exe_path, "/discordcanary/") ||
        contains_ci(exe_path, "/discorddevelopment/") ||
        contains_ci(exe_path, "/discord-drover/") ||
        contains_ci(exe_path, "/Discord.app/") ||
        contains_ci(exe_path, "/DiscordPTB.app/") ||
        contains_ci(exe_path, "/Discord PTB.app/") ||
        contains_ci(exe_path, "/DiscordCanary.app/") ||
        contains_ci(exe_path, "/Discord Canary.app/") ||
        contains_ci(exe_path, "/DiscordDevelopment.app/") ||
        contains_ci(exe_path, "/Discord Development.app/")) {
        /* Exclude common system shells even if invoked with weird paths */
        if (strcasecmp(base, "sh") == 0 || strcasecmp(base, "bash") == 0 ||
            strcasecmp(base, "dash") == 0 || strcasecmp(base, "zsh") == 0) {
            return false;
        }
        return true;
    }

    return false;
}

bool drover_should_propagate_to_child(const char *target_path) {
    if (!target_path || target_path[0] == '\0') {
        return false;
    }
    if (drover_is_discord_process_path(target_path)) {
        return true;
    }

    /* Keep preload across POSIX shell wrappers (e.g. /usr/bin/discord and phoenix-<ver>/Discord
     * are #!/bin/sh scripts that exec the real binary). The shell itself stays dormant because
     * drover_is_discord_process_path("/bin/sh") is false. */
    const char *base = basename_of(target_path);
    if (strcmp(base, "sh") == 0 || strcmp(base, "dash") == 0 || strcmp(base, "bash") == 0) {
        return true;
    }

    /* Preserve across Linux /proc/self/exe re-exec (Chromium zygote / helpers) */
    if (strcmp(target_path, "/proc/self/exe") == 0) {
        return true;
    }

    return false;
}
