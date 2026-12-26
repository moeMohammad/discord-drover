# CLAUDE.md — Discord Drover (Cross-Platform Fork)

Read [AGENTS.md](AGENTS.md) and the guides under [docs/](docs/architecture.md) for full project navigation and architecture details.

## Mandatory Reinstall Rule

**After making ANY change to this project, you MUST run tests and reinstall Drover before wrapping up:**

```bash
make test && make reinstall
```

(Or `./install.sh --reinstall`.)

- On **Linux**, this rebuilds `libdrover.so` atomically into `~/.local/lib/discord-drover/libdrover.so`, updates `~/.local/bin/discord-drover`, refreshes XDG desktop overrides, and preserves `~/.config/discord-drover/drover.ini`.
- On **macOS**, this rebuilds universal (`arm64` + `x86_64`) `libdrover.dylib` and `DiscordDrover`, updates `~/Applications/Discord Drover.app` and `~/.local/bin/discord-drover`, refreshes the APFS shadow bundle cache, and preserves `~/Library/Application Support/discord-drover/drover.ini`.
- When modifying shared code in `unix/common/` or top-level scripts, sync and run `make test && make reinstall` on **both** Linux and macOS machines.
- If Discord is currently running, note that it must be restarted to load the newly installed library.

## Quick Documentation Index

- [docs/architecture.md](docs/architecture.md) — Shared C11 core, UDP bypass, TCP/SOCKS5 translator, repository structure.
- [docs/linux.md](docs/linux.md) — Linux `LD_PRELOAD` hooks, Electron & Phoenix support, desktop integration.
- [docs/macos.md](docs/macos.md) — macOS `DYLD_INTERPOSE`, update-proof APFS shadow-sync launcher, codesigning & entitlements.
- [docs/configuration.md](docs/configuration.md) — `drover.ini`, Direct/HTTP/SOCKS5 proxy modes, `drover-packet.bin`, CLI & env vars.
- [docs/development.md](docs/development.md) — Build, test, debug (`DROVER_LOG=1`), reinstall workflow, and upstream syncing.

## Key Constraints

- **macOS update safety:** Never patch `/Applications/Discord*.app` or `~/Library/Application Support/discord/{app,phoenix}-*/Discord.app` in place; all re-signing happens strictly inside `~/Library/Application Support/discord-drover/cache/`.
- **Both clients:** Maintain first-class support for both Original Electron (`app-*`) and Discord Phoenix (`phoenix-*`) on Linux and macOS.
- **Upstream Windows files:** Leave the Delphi `*.pas`/`*.dpr`/`installer/`/`launcher/` sources untouched unless explicitly working on Windows.
