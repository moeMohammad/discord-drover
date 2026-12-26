# Linux Guide

Linux support uses an `LD_PRELOAD` shared library (`libdrover.so`), a user-local CLI launcher (`discord-drover`), and XDG `.desktop` overrides — requiring **no root permissions** and **no modification** of `/usr/bin/discord` or `~/.config/discord/`.

## Installed Files

| File | Purpose |
|---|---|
| `~/.local/lib/discord-drover/libdrover.so` | Preloaded hook library (installed atomically via `mv -f` so running Discord never hits `SIGBUS`). |
| `~/.local/bin/discord-drover` | Launcher CLI supporting `--client`, `--channel`, `--proxy`, `--status`, `--dry-run`, `--debug` (plus convenience wrappers `discord-drover-original` and `discord-drover-phoenix`). |
| `~/.config/discord-drover/drover.ini` | User proxy configuration (default: Direct mode). Preserved on reinstall. |
| `~/.config/discord-drover/drover-packet.bin` | Optional UDP prelude payload (hot-reloaded on every voice connection). |
| `~/.local/share/applications/discord.desktop` | XDG override (plus PTB/Canary if installed) so desktop menus & `discord://` links launch via Drover. |
| `~/.local/share/applications/discord-drover-original.desktop` | Dedicated launcher for Original Electron (`app-*`) via Drover. |
| `~/.local/share/applications/discord-drover-phoenix.desktop` | Dedicated launcher for Discord Phoenix (`phoenix-*`) via Drover. |

## How Original & Phoenix Clients Work on Linux

Modern Linux Discord installations (such as Fedora/RPM/DEB bootstrap packages) place versioned hosts inside `~/.config/discord/`:
- **Original Electron:** `~/.config/discord/app-<ver>/Discord` (loads `modules/discord_voice-*/discord_voice/discord_voice.node` and `updater.node`).
- **Discord Phoenix:** `~/.config/discord/phoenix-<ver>/Discord` (a `#!/bin/sh` wrapper that `exec`s `bin/discord-phoenix`, which loads `lib/discord-phoenix/libdiscord_media_core.so` and spawns `lib/discord-phoenix/discord_media` and `discord-phoenix-cef-helper`).
- **Active client pointers:** `~/.config/discord/launcher_settings.toml` (`distribution = "app"` or `"phoenix"`), `install-state/{app,phoenix}.toml` (`next = "<ver>"`), and the `~/.config/discord/Discord` symlink.

Legacy static installs (`/opt/discord/Discord`, `/usr/share/discord/Discord`, `/usr/lib/discord/Discord`, `~/Discord/Discord`) are also auto-detected.

### Launching Either Client

```bash
discord-drover                     # Auto (follows Discord's active client setting)
discord-drover --client=original   # Force classic Electron (app-*)
discord-drover --client=phoenix    # Force Discord Phoenix (phoenix-*)
discord-drover --channel=ptb       # PTB / canary / development
discord-drover --status            # Inspect detected clients, config, and library
```

## Why Updates Never Break Drover on Linux

1. `install_linux.sh` never edits files inside `/usr/bin/discord`, `/opt/discord`, or `~/.config/discord/{app,phoenix}-*`.
2. `~/.local/share/applications/discord.desktop` takes precedence over `/usr/share/applications/discord.desktop` under the XDG specification, so system package upgrades (`dnf`/`apt`/`pacman`) cannot overwrite it.
3. On every launch, `discord-drover` reads `launcher_settings.toml` and `install-state/{app,phoenix}.toml` dynamically, picking up new `app-*` and `phoenix-*` versions automatically.
4. `LD_PRELOAD` is preserved across Discord's in-app restarts and `#!/bin/sh` wrappers (such as `phoenix-*/Discord`).

## Implementation Nuances (`unix/linux/hooks_linux.c`)

- **Socket type flags:** Linux callers (`libuv`, `tokio`, `WebRTC`) pass `SOCK_NONBLOCK | SOCK_CLOEXEC` OR'd into `socket(domain, type, protocol)`. `socket_manager.c` strips those flags before classifying `SOCK_STREAM` vs `SOCK_DGRAM`.
- **Electron's exported `close` symbol:** Electron's `Discord` binary exports a global `close` symbol. `hooks_linux.c` resolves real libc functions via `dlsym(RTLD_NEXT, ...)` and also guards against recycled FDs in `drover_sm_add()` if a close bypassed our interposer.
- **Shell wrappers:** `phoenix-*/Discord` and `/usr/bin/discord` are `#!/bin/sh` scripts. `process_filter.c` keeps `libdrover.so` dormant inside `/bin/sh` itself while still propagating `LD_PRELOAD` through `sh` into the `exec`'d Discord binary.
- **External apps:** Clicking links in Discord spawns `xdg-open` / browsers; `hooks_linux.c` strips `libdrover.so` from `LD_PRELOAD` for non-Discord children.
- **Flatpak note:** Flatpak sandboxes (`com.discordapp.Discord`) isolate filesystem paths from `~/.local/lib`. Prefer native package/tarball Discord installs for `LD_PRELOAD` injection.

## Troubleshooting

Run with verbose logging to verify hooks are active:

```bash
discord-drover --debug --client=phoenix
# or write logs to a file:
DROVER_LOG_FILE=/tmp/drover.log discord-drover
```

You should see `active in ...` for `Discord` / `discord-phoenix` / `discord_media`, and `UDP discovery fd=...: prelude complete` when joining a voice channel.
