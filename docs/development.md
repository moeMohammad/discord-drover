# Development & Reinstall Guide

## Prerequisites

- **Linux:** `gcc` or `clang`, `make`, `python3` (stdlib only).
- **macOS:** Xcode Command Line Tools (`xcode-select --install`, providing `clang`, `codesign`, `make`), `python3` (stdlib only).
- **Windows:** Embarcadero Delphi / Free Pascal (upstream project files at repo root).

## Standard Development Loop (Mandatory Reinstall!)

Whenever you edit any file in `unix/`, `Makefile`, `install.sh`, or `dist/`:

```bash
# 1. Build for the current platform
make build

# 2. Run C unit tests + live UDP/TCP/dlopen integration tests
make test

# 3. MANDATORY: Reinstall Drover so the installed binary/launcher/app stays in sync
make reinstall
```

Or in one line:

```bash
make test && make reinstall
```

### What `make reinstall` Does

- **Linux:** Rebuilds `build/linux/libdrover.so`, atomically replaces `~/.local/lib/discord-drover/libdrover.so` and `~/.local/bin/discord-drover`, refreshes `~/.local/share/applications/discord*.desktop`, and keeps `~/.config/discord-drover/drover.ini` intact.
- **macOS:** Rebuilds universal `build/macos/libdrover.dylib` and `build/macos/DiscordDrover`, updates `~/Library/Application Support/discord-drover/runtime/` and `~/Applications/Discord Drover.app`, refreshes the APFS shadow bundle cache (matching the new dylib SHA-256), and keeps `~/Library/Application Support/discord-drover/drover.ini` intact.

> Always remind the user to restart Discord if it is running so the new library is loaded.

## Cross-Machine Sync (Linux + macOS)

This fork lives at the same path inside `coding/discord-drover` on both development machines:
- Linux: `/home/mohammad/coding/discord-drover`
- macOS: `/Users/mohammad/coding/discord-drover`

After pushing changes from one machine, sync and reinstall on the other:

```bash
git pull --ff-only && make test && make reinstall
```

## Running Tests Individually

```bash
make test-unit          # Runs unix/tests/test_core.c (parser, SocketManager, UDP header, env filter, HTTP auth)
make test-integration   # Runs test_udp_integration.py & test_proxy_integration.py against the real compiled library
make status             # Shows detected Original + Phoenix clients and installed files
```

### What the Integration Tests Verify
- `unix/tests/test_udp_integration.py`:
  - Compiles a native probe + `dlopen()`-ed shared module (mimicking `discord_voice.node` and `libdiscord_media_core`).
  - Preloads the real `libdrover.so` / `libdrover.dylib`.
  - Verifies exact 17-packet UDP sequence across `sendto`, `sendmsg` (split `iovec`), connected `send`, dynamic `drover-packet.bin` reload without restart, single-prelude-per-socket deduplication, `dlopen()` module interception, and the 50 ms delay.
- `unix/tests/test_proxy_integration.py`:
  - Spins up local mock SOCKS5 and HTTP Basic Auth servers.
  - Verifies `getenv` spoofing (`http_proxy`/`HTTPS_PROXY`/`NO_PROXY`), HTTP `CONNECT` → SOCKS5 translation on both blocking and non-blocking sockets with partial `recv()` chunks, HTTP `Proxy-Authorization` header injection, and stripping preload env vars when spawning external child binaries.

## Debugging Live Discord Sessions

```bash
# Linux
DROVER_LOG_FILE=/tmp/drover.log discord-drover --client=phoenix
tail -f /tmp/drover.log

# macOS
DROVER_LOG_FILE=/tmp/drover.log discord-drover --client phoenix
tail -f /tmp/drover.log
```

Look for:
- `active in ...` confirming hooks attached to `Discord` / `discord-phoenix` / `discord_media` / `Discord Helper (Media Engine)`.
- `UDP discovery fd=...: prelude complete` when joining voice.
- `TCP fd=...: translated HTTP CONNECT ... -> SOCKS5` or `injected HTTP Proxy-Authorization header` when using a proxy.

## Syncing With Upstream (`hdrover/discord-drover`)

Because all Windows Delphi files remain untouched and Unix/macOS code lives cleanly under `unix/`, `docs/`, `Makefile`, `install.sh`, and `uninstall.sh`:

```bash
git fetch upstream
git merge upstream/master
make test && make reinstall
```
