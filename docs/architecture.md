# Architecture

Discord Drover routes Discord's TCP traffic (API, gateway, CDN, updater) through an optional HTTP or SOCKS5 proxy and manipulates the initial outgoing UDP Voice IP Discovery exchange so voice chat works on networks that block or throttle Discord VoIP.

This fork keeps the upstream Windows Delphi implementation intact and adds a portable **C11 + POSIX** implementation for **Linux** and **macOS** that supports both the **Original Electron** (`app-*`) and **Discord Phoenix** (`phoenix-*`) clients.

## Repository Layout

```text
discord-drover/
├── AGENTS.md / CLAUDE.md       # Agent navigation & mandatory reinstall rules
├── Makefile                    # Unified build / test / install / reinstall / uninstall
├── install.sh / uninstall.sh   # One-command Linux & macOS installer/uninstaller
├── docs/                       # Platform & subsystem guides
├── dist/                       # Upstream example drover.ini and drover-packet.bin
├── unix/
│   ├── common/                 # Portable C11 core shared by Linux & macOS
│   │   ├── drover_config.{h,c} # INI loader, proxy URL parser, base64, percent-encoding
│   │   ├── socket_manager.{h,c}# Thread-safe, fork-safe FD table + atomic hot-path bitsets
│   │   ├── udp_bypass.{h,c}    # 74-byte 0x00010046 detector + dynamic drover-packet.bin + prelude
│   │   ├── proxy_translator.{h,c}# HTTP CONNECT Basic auth injection + HTTP CONNECT <-> SOCKS5
│   │   ├── process_filter.{h,c}# Discord/Phoenix/helper vs external app classification
│   │   ├── env_helper.{h,c}    # Child envp preload propagation / stripping
│   │   └── drover_log.{h,c}    # Lock-free, fork-safe debug logger (DROVER_LOG=1)
│   ├── linux/                  # ELF LD_PRELOAD hooks, CLI launcher, XDG installer
│   ├── macos/                  # Mach-O DYLD_INTERPOSE hooks, shadow-sync engine, .app stub, installer
│   └── tests/                  # C unit tests + live UDP/TCP/dlopen integration tests
└── *.pas / *.dpr / installer/ / launcher/  # Upstream Windows Delphi code (untouched)
```

## Platform Comparison

| Aspect | Windows (Upstream) | Linux (`unix/linux/`) | macOS (`unix/macos/`) |
|---|---|---|---|
| Hook mechanism | `version.dll` sideload + `DDetours` + launcher shim | `LD_PRELOAD` (`libdrover.so`) with `dlsym(RTLD_NEXT, ...)` | `DYLD_INSERT_LIBRARIES` (`libdrover.dylib`) with Mach-O `__DATA,__interpose` |
| Electron (`app-*`) | Sideloaded `version.dll` + `--proxy-server` | `LD_PRELOAD` + `--proxy-server` + env spoof | APFS shadow bundle + `DYLD_INSERT_LIBRARIES` + `--proxy-server` + env & `SCDynamicStore` spoof |
| Phoenix (`phoenix-*`) | Root launcher shim injects `version.dll` into `Discord` & `discord_media` | `LD_PRELOAD` inherited by `discord-phoenix`, `discord_media`, `libdiscord_media_core.so`, and CEF | APFS shadow bundle + `DYLD_INSERT_LIBRARIES` inherited by `Discord`, `libdiscord_media_core.dylib`, `Discord Helper (Media Engine).app`, and CEF |
| Update survival | Root `MoveFileExW` redirect + backup shim | User XDG `.desktop` override + dynamic resolution of `install-state/{app,phoenix}.toml` | Stock apps untouched; `Discord Drover.app` auto-syncs any new official host version in <1s via APFS CoW clones |

## Shared Core (`unix/common/`)

### 1. UDP Voice Discovery Bypass (`udp_bypass.c`)
Discord's voice engine (both `discord_voice.node` in Electron and `libdiscord_media_core` / `discord_media` in Phoenix) initiates each UDP voice connection with a **74-byte** IP Discovery packet whose first 4 bytes are `0x00 0x01 0x00 0x46`.

When any hooked send call (`sendto`, `sendmsg`, Linux `sendmmsg`, or connected-UDP `send`) sends a 74-byte packet with that header, Drover runs the prelude **once per UDP socket**:
1. Re-resolves and re-reads `drover-packet.bin` from disk (so edits take effect on the next voice connection without restarting Discord). If present and non-empty, sends its bytes to the same peer.
2. Sends a 1-byte `0x00` datagram.
3. Sends a 1-byte `0x01` datagram.
4. Sleeps 50 ms (`nanosleep`, retrying on `EINTR`).
5. Restores `errno` and forwards the original 74-byte IP Discovery packet.

If a socket was created before hooks initialized or bypassed `socket()`, `drover_sm_try_mark_udp_discovery()` lazily verifies `SO_TYPE == SOCK_DGRAM` (excluding `AF_UNIX`) via `getsockopt` so discovery packets are never missed.

### 2. TCP Proxy Interception (`proxy_translator.c`)
When `proxy` is configured in `drover.ini`:
- **Environment & system proxy spoofing:** `getenv` (and `secure_getenv` on Linux, plus `SCDynamicStoreCopyProxies` on macOS) returns `http://[enc(user):enc(pass)@]host:port` for `http_proxy` / `https_proxy` and hides `no_proxy` / `all_proxy`.
- **Chromium/Electron flag:** Launchers inject `--proxy-server=<scheme>://host:port` before any `--` argument for Electron targets.
- **HTTP Basic Auth injection:** If an HTTP proxy has credentials and the client's first `CONNECT host:port HTTP/1.1` send lacks a `Proxy-Authorization:` header, Drover inserts `Proxy-Authorization: Basic <base64>` and sends the full request.
- **HTTP CONNECT ↔ SOCKS5 translation:** Clients that only speak HTTP `CONNECT` (such as Rust `reqwest`/`hyper` in Discord's updater when compiled without SOCKS support, or macOS `CFNetwork`) emit `CONNECT host:port HTTP/1.1` to the SOCKS5 port. Drover translates the first send into a SOCKS5 handshake (`0x05 0x01 0x00`, plus RFC 1929 auth if credentials are supplied, followed by domain `CONNECT`), then translates the SOCKS5 reply on `recv`/`recvmsg`/`read`/`readv` into `HTTP/1.1 200 Connection Established\r\n\r\n` (or `502 Bad Gateway`). It keeps the final SOCKS5 reply byte peeked in the kernel buffer until all synthetic HTTP bytes are consumed, preserving `epoll`/`kqueue`/`poll` readiness semantics on non-blocking sockets.

### 3. Hot-Path Performance & Fork Safety (`socket_manager.c`)
- Atomic 64 KiB FD bitsets (`g_tracked_bits`, `g_tcp_bits`, `g_fake_proxy_bits`) make non-socket `read`/`write`/`close` calls skip locking in ~2 instructions.
- `pthread_atfork()` handlers guarantee mutexes never deadlock across Electron/Chromium/Rust `fork()` calls.
- `socket_manager` overwrites stale entries on FD reuse and runs TTL garbage collection (30 s TCP, 10 min UDP).

### 4. Process Filtering & Child Env Hygiene (`process_filter.c`, `env_helper.c`)
- On library load, Drover checks the process executable path. Non-Discord processes stay completely dormant.
- On `execve`, `posix_spawn`, and `posix_spawnp`:
  - Discord/Phoenix binaries, helpers, `/proc/self/exe`, and `/bin/sh` wrapper scripts keep `libdrover` in `LD_PRELOAD` / `DYLD_INSERT_LIBRARIES`.
  - External programs spawned by Discord (browsers, `xdg-open`, `open`, etc.) have `libdrover` stripped from the child environment.
