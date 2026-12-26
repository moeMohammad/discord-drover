# AGENTS.md — Discord Drover (Cross-Platform Fork)

This repository is a cross-platform fork of `hdrover/discord-drover` supporting **Windows**, **Linux**, and **macOS** across **both** the classic Electron client (`app-*`) and the native Rust **Discord Phoenix** client (`phoenix-*`).

## Mandatory Workflow After Every Change

> **CRITICAL:** Whenever you make ANY change to code, hooks, launchers, packaging, or install scripts, you **MUST** rebuild, test, and **reinstall Drover** before finishing:
>
> ```bash
> make test && make reinstall
> ```
>
> (Equivalent: `./install.sh --reinstall`.)
>
> - Reinstalling updates the active installed library (`~/.local/lib/discord-drover/libdrover.so` on Linux, `~/Library/Application Support/discord-drover/runtime/libdrover.dylib` + `~/Applications/Discord Drover.app` + shadow cache on macOS) while **preserving** the user's `drover.ini` and `drover-packet.bin`.
> - If you modified shared code in `unix/common/` or cross-platform scripts (`install.sh`, `Makefile`), commit/push and run `git pull && make test && make reinstall` on **both** Linux and macOS machines.
> - Remind the user to restart Discord if Discord is currently running, since already-running processes keep the previous shared library mapped until restarted.

## Project Navigation Map

Read the relevant guide before modifying a subsystem:

- **[docs/architecture.md](docs/architecture.md)** — Repository layout, shared C11 core (`unix/common/`), UDP voice discovery bypass, TCP proxy/SOCKS5 translator, and process/child-env filtering.
- **[docs/linux.md](docs/linux.md)** — Linux `LD_PRELOAD` hooks (`unix/linux/`), Electron (`app-*`) & Phoenix (`phoenix-*`) launch flow, XDG `.desktop` overrides, and Linux-specific nuances.
- **[docs/macos.md](docs/macos.md)** — macOS `DYLD_INTERPOSE` hooks (`unix/macos/`), update-proof APFS shadow-sync architecture, entitlement sanitization, codesigning, and Krisp/Keychain notes.
- **[docs/configuration.md](docs/configuration.md)** — `drover.ini`, Direct / HTTP / HTTP Auth / SOCKS5 modes, dynamic `drover-packet.bin` reloading, CLI flags, and environment variables.
- **[docs/development.md](docs/development.md)** — Build targets, unit & live integration tests (`unix/tests/`), debugging with `DROVER_LOG=1`, mandatory reinstall checklist, and syncing with `upstream`.

## Key Source Directories

| Path | Role |
|---|---|
| `unix/common/` | Portable C11 core shared by Linux (`libdrover.so`) and macOS (`libdrover.dylib`): config/proxy parser, thread-safe/fork-safe socket manager, UDP bypass, HTTP↔SOCKS5 translator, process filter, child env sanitizer, logger. |
| `unix/linux/` | Linux `LD_PRELOAD` interposition (`hooks_linux.c`), CLI launcher (`launcher.sh`), installer (`install_linux.sh`). |
| `unix/macos/` | macOS `DYLD_INTERPOSE` + `SCDynamicStoreCopyProxies` hooks (`hooks_macos.c`), universal Mach-O app stub (`launcher_stub.c`), shadow-sync engine & CLI (`drover_macos.py`), installer (`install_macos.sh`). |
| `unix/tests/` | C unit tests (`test_core.c`) and live socket/proxy/dlopen integration tests (`test_udp_integration.py`, `test_proxy_integration.py`). |
| `install.sh`, `uninstall.sh`, `Makefile` | Unified cross-platform build, test, install, reinstall, and uninstall entrypoints. |
| `*.pas`, `*.dpr`, `installer/`, `launcher/` | Upstream Windows Delphi implementation — keep intact so `git fetch upstream` merges cleanly. |
| `dist/` | Bundled `drover.ini` example and default `drover-packet.bin` payload. |

## Core Invariants (Do Not Break)

1. **Never mutate stock macOS Discord bundles in place.** `/Applications/Discord*.app` and `~/Library/Application Support/discord/{app,phoenix}-*/Discord.app` must remain untouched and validly signed so Discord's delta updater never breaks on updates.
2. **Always support both Original (Electron `app-*`) and Phoenix (`phoenix-*`).** Verify both targets when changing detection, launching, or hooks.
3. **Keep `drover.ini` and `drover-packet.bin` untouched on reinstall** unless `--proxy` or `--purge` is explicitly passed.
4. **Never leak preload hooks into external apps.** External child processes spawned by Discord (browsers, `xdg-open`, `open`) must have `libdrover` stripped from `LD_PRELOAD` / `DYLD_INSERT_LIBRARIES`, while Discord helpers and `/bin/sh` wrappers keep it.
5. **Preserve fork safety and non-blocking socket semantics.** All shared state in `unix/common/` must remain `pthread_atfork`-safe and handle `EAGAIN`/`EINTR` cleanly.
