# Discord Drover (Windows, Linux & macOS — Original & Phoenix)

Discord Drover forces the official Discord desktop client (**both** classic Electron `app-*` and native Rust **Discord Phoenix** `phoenix-*`) to route TCP traffic (chat, gateway, updates) through an optional HTTP or SOCKS5 proxy, and modifies outgoing UDP Voice IP Discovery traffic to bypass local voice chat restrictions (e.g. UAE) without requiring a global VPN.

This fork of [hdrover/discord-drover](https://github.com/hdrover/discord-drover) preserves the full Windows implementation and adds native **Linux** and **macOS** support with update-safe installation.

## Features

- **Cross-platform:** Windows, Linux (`LD_PRELOAD`), and macOS (`DYLD_INTERPOSE` + update-proof APFS shadow-sync launcher).
- **Both Discord clients:** Supports classic Electron (`app-*`) **and** native **Discord Phoenix** (`phoenix-*`) across Stable, PTB, Canary, and Development channels.
- **Update-safe on macOS & Linux:** Never patches `/Applications/Discord.app`, `~/Library/Application Support/discord/{app,phoenix}-*`, or `/usr/bin/discord` in place. Discord delta updates work cleanly and Drover automatically picks up new versions on launch.
- **Direct mode (no proxy):** Leaves TCP direct and performs only UDP voice manipulation (default on Linux/macOS).
- **Proxy modes:** HTTP, HTTP with Basic authentication, and SOCKS5 (with transparent HTTP `CONNECT` → SOCKS5 translation for clients/updaters that lack native SOCKS5 support).
- **Dynamic `drover-packet.bin`:** Re-read on every new voice connection without restarting Discord.

---

## Quick Install (Linux & macOS)

### Option 1: From a Local Clone (Recommended)

```bash
git clone https://github.com/moeMohammad/discord-drover.git
cd discord-drover
./install.sh
```

To configure a proxy during install (omit for Direct mode):

```bash
./install.sh --proxy http://127.0.0.1:1080
# or
./install.sh --proxy socks5://127.0.0.1:1080
```

### Option 2: One-Line Curl Install

```bash
curl -fsSL https://raw.githubusercontent.com/moeMohammad/discord-drover/master/install.sh | bash
```

### Updating / Reinstalling & Uninstalling

```bash
make test && make reinstall   # Rebuild, test, and reinstall (preserves drover.ini)
./uninstall.sh                # Remove installed files (keeps drover.ini; add --purge to remove config too)
```

---

## Usage

### Linux
- Launch **Discord** normally from your desktop application menu (or choose **Discord Original (Drover)** / **Discord Phoenix (Drover)**), or use the CLI:
  ```bash
  discord-drover                     # Launch active client (auto-detects Original or Phoenix)
  discord-drover-original            # Launch Original Electron client (app-*)
  discord-drover-phoenix             # Launch Discord Phoenix client (phoenix-*)
  discord-drover --status            # Check status and detected clients
  ```
- Config file: `~/.config/discord-drover/drover.ini`

### macOS
- Open **`~/Applications/Discord Drover.app`** (auto), **`Discord Original Drover.app`** (Original Electron), or **`Discord Phoenix Drover.app`** (Phoenix) from Spotlight, Finder, or your Dock — stock `/Applications/Discord.app` stays completely untouched so Discord updates never break the app.
- Or use the CLI:
  ```bash
  discord-drover                     # Launch active client (auto-syncs any new Discord update)
  discord-drover-original            # Launch Original Electron client (app-*)
  discord-drover-phoenix             # Launch Discord Phoenix client (phoenix-*)
  discord-drover status              # Check status, cache, and detected clients
  ```
- Config file: `~/Library/Application Support/discord-drover/drover.ini`

### Windows
Use `drover.exe` from the [upstream releases](https://github.com/hdrover/discord-drover/releases/latest) or build the Delphi projects at the repository root (`drover.dproj`, `launcher/launcher.dproj`, `installer/drover.dproj`).

1. Exit Discord completely.
2. Run `drover.exe`, choose Direct / HTTP / SOCKS5 mode, and click **Install**.
3. For manual installation: copy `version.dll`, `drover.ini`, and `drover-launcher.bin` into `%LOCALAPPDATA%\Discord\`, rename `Discord.exe` to `Discord_orig.exe`, copy `drover-launcher.bin` to `Discord.exe`, and copy `version.dll` into any `app-*` subfolders.

---

## Configuration (`drover.ini`)

```ini
[drover]
; Proxy can use http or socks5 protocols (supports http://user:pass@host:port)
; Leave empty for Direct mode (UDP voice bypass only)
proxy = http://127.0.0.1:1080
```

If `drover-packet.bin` is present alongside `drover.ini`, its contents are sent before the built-in UDP prelude (`0x00`, `0x01`, `50 ms` pause) on every new outgoing voice connection. It is re-read dynamically on each voice connection without restarting Discord.

---

## Documentation

- [Architecture Overview](docs/architecture.md)
- [Linux Internals & Troubleshooting](docs/linux.md)
- [macOS Internals & Update-Safe Shadow Sync](docs/macos.md)
- [Configuration & CLI Reference](docs/configuration.md)
- [Development, Testing & Reinstall Workflow](docs/development.md)
- [AGENTS.md](AGENTS.md) / [CLAUDE.md](CLAUDE.md) — Instructions for coding agents (includes the mandatory reinstall rule)
