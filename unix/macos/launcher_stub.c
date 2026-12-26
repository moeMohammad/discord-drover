#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Native universal Mach-O CFBundleExecutable for Discord Drover.app.
 * Resolves the bundled drover_macos.py (or runtime copy) and execs it so
 * LaunchServices, Dock, Spotlight, and Discord's update-restart flow interact
 * with a genuine Mach-O app bundle rather than a shell script. */

/* Marker scanned by Discord's macOS updater (`select_launcher`) to verify the
 * launcher supports modern versioned hosts (Original Electron & Phoenix). */
static const char DROVER_LAUNCHER_CAPABILITY[] __attribute__((used)) =
    "discord-launcher-capability-version=2;";

static void parent_dir(const char *path, char *out, size_t out_size) {
    snprintf(out, out_size, "%s", path);
    size_t len = strlen(out);
    while (len > 1 && out[len - 1] == '/') {
        out[--len] = '\0';
    }
    char *slash = strrchr(out, '/');
    if (!slash) {
        snprintf(out, out_size, ".");
    } else if (slash == out) {
        out[1] = '\0';
    } else {
        *slash = '\0';
    }
}

static const char *find_python3(void) {
    static const char *candidates[] = {
        "/opt/homebrew/bin/python3",
        "/usr/local/bin/python3",
        "/usr/bin/python3",
        NULL
    };
    for (int i = 0; candidates[i] != NULL; ++i) {
        if (access(candidates[i], X_OK) == 0) {
            return candidates[i];
        }
    }
    return "python3";
}

int main(int argc, char *argv[]) {
    char exe_buf[4096];
    uint32_t size = (uint32_t)sizeof(exe_buf);
    if (_NSGetExecutablePath(exe_buf, &size) != 0) {
        fprintf(stderr, "discord-drover: failed to resolve executable path\n");
        return 1;
    }

    char resolved[4096];
    const char *exe_real = realpath(exe_buf, resolved) ? resolved : exe_buf;

    /* exe_real is <Bundle>.app/Contents/MacOS/DiscordDrover */
    char macos_dir[4096];
    char contents_dir[4096];
    char bundle_dir[4096];
    parent_dir(exe_real, macos_dir, sizeof(macos_dir));          /* .../Contents/MacOS */
    parent_dir(macos_dir, contents_dir, sizeof(contents_dir));   /* .../Contents */
    parent_dir(contents_dir, bundle_dir, sizeof(bundle_dir));    /* .../Discord Drover.app */

    setenv("DROVER_LAUNCHER_BUNDLE", bundle_dir, 1);
    setenv("DROVER_LAUNCHER_BIN", exe_real, 1);

    /* Ensure DYLD_INSERT_LIBRARIES is not prematurely set on python3 itself */
    unsetenv("DYLD_INSERT_LIBRARIES");

    char script_path[4096];
    snprintf(script_path, sizeof(script_path), "%s/Resources/drover_macos.py", contents_dir);
    if (access(script_path, R_OK) != 0) {
        const char *home = getenv("HOME");
        if (home) {
            snprintf(script_path, sizeof(script_path),
                     "%s/Library/Application Support/discord-drover/runtime/drover_macos.py", home);
        }
    }

    /* Read optional channel file bundled in Contents/Resources/channel.txt */
    char channel[64] = "stable";
    char chan_path[4096];
    snprintf(chan_path, sizeof(chan_path), "%s/Resources/channel.txt", contents_dir);
    FILE *cf = fopen(chan_path, "r");
    if (cf) {
        if (fgets(channel, sizeof(channel), cf)) {
            size_t len = strlen(channel);
            while (len > 0 && (channel[len - 1] == '\n' || channel[len - 1] == '\r' ||
                               channel[len - 1] == ' ')) {
                channel[--len] = '\0';
            }
        }
        fclose(cf);
    }

    /* Read optional client preference in Contents/Resources/client.txt (auto/original/phoenix) */
    char client[64] = "auto";
    char client_path[4096];
    snprintf(client_path, sizeof(client_path), "%s/Resources/client.txt", contents_dir);
    FILE *clf = fopen(client_path, "r");
    if (clf) {
        if (fgets(client, sizeof(client), clf)) {
            size_t len = strlen(client);
            while (len > 0 && (client[len - 1] == '\n' || client[len - 1] == '\r' ||
                               client[len - 1] == ' ')) {
                client[--len] = '\0';
            }
        }
        fclose(clf);
    }

    int has_client_arg = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--client") == 0 || strncmp(argv[i], "--client=", 9) == 0) {
            has_client_arg = 1;
            break;
        }
    }

    /* Build argv: python3 <drover_macos.py> launch --channel <channel> [--client <client>] [forwarded args...] */
    char **new_argv = (char **)calloc((size_t)argc + 10, sizeof(char *));
    if (!new_argv) {
        return 1;
    }

    const char *py = find_python3();
    int out = 0;
    new_argv[out++] = (char *)py;
    new_argv[out++] = script_path;
    new_argv[out++] = "launch";
    new_argv[out++] = "--channel";
    new_argv[out++] = channel;
    if (!has_client_arg && client[0] != '\0' && strcmp(client, "auto") != 0) {
        new_argv[out++] = "--client";
        new_argv[out++] = client;
    }

    for (int i = 1; i < argc; ++i) {
        /* Filter macOS LaunchServices -psn_* argument */
        if (strncmp(argv[i], "-psn_", 5) == 0) {
            continue;
        }
        new_argv[out++] = argv[i];
    }
    new_argv[out] = NULL;

    execvp(py, new_argv);
    perror("discord-drover: execvp python3 failed");
    return 127;
}
