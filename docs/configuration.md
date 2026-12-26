# Configuration Reference

Discord Drover uses the same `drover.ini` and `drover-packet.bin` format across Windows, Linux, and macOS.

## Configuration File Locations

| Platform | Primary Location | Fallback Locations |
|---|---|---|
| **Linux** | `~/.config/discord-drover/drover.ini` (respects `$XDG_CONFIG_HOME`) | `~/.config/discord/drover.ini`, library dir |
| **macOS** | `~/Library/Application Support/discord-drover/drover.ini` | `~/Library/Application Support/discord/drover.ini`, runtime dir |
| **Windows** | `%LOCALAPPDATA%\Discord\drover.ini` | `app-*\drover.ini` |

You can override the config path at any time with `--config <path>` or `DROVER_CONFIG=/path/to/drover.ini`.

## `drover.ini` Modes

### Direct Mode (Default — UDP Voice Bypass Only)
Ideal for regions (e.g. UAE) where Discord chat/updates work directly and only voice UDP is restricted:

```ini
[drover]
proxy =
```

### HTTP Proxy
```ini
[drover]
proxy = http://127.0.0.1:1080
```

### HTTP Proxy with Basic Authentication
```ini
[drover]
proxy = http://username:password@127.0.0.1:1080
```

Credentials are percent-encoded for environment variables (`http_proxy`/`https_proxy`) and injected via `Proxy-Authorization: Basic ...` on HTTP `CONNECT` handshakes when omitted by Chromium/Electron or native clients.

### SOCKS5 Proxy
```ini
[drover]
proxy = socks5://127.0.0.1:1080
```

Chromium/Electron receives `--proxy-server=socks5://127.0.0.1:1080` directly, while HTTP-only components (such as Discord's updater and Rust/CFNetwork clients) have their `CONNECT` tunnels transparently translated to SOCKS5. IPv6 bracketed hosts (e.g. `socks5://[::1]:1080`) are also supported.

You can set the proxy directly during installation or reinstallation:

```bash
./install.sh --proxy direct
./install.sh --proxy http://127.0.0.1:1080
./install.sh --proxy socks5://127.0.0.1:1080
```

## Optional `drover-packet.bin`

Place `drover-packet.bin` next to `drover.ini` (installed automatically from `dist/drover-packet.bin` unless `--no-packet` is passed).

- Sent immediately before the built-in `0x00` + `0x01` + `50 ms` prelude on each new UDP voice discovery socket.
- **Hot-reloaded on every new voice connection:** edit or replace `drover-packet.bin` while Discord is running, then reconnect to a voice channel — no Discord restart required.
- Delete `drover-packet.bin` if you only want the built-in `0x00` + `0x01` prelude.

## CLI Options (`discord-drover`)

| Flag | Description |
|---|---|
| `--client <auto\|original\|phoenix>` | Select client (`auto` follows Discord's `launcher_settings.toml` / active host). |
| `--channel <stable\|ptb\|canary\|development>` | Target Discord release channel (default: `stable`). |
| `--config <path>` | Override `drover.ini` path. |
| `--packet <path>` | Override `drover-packet.bin` path. |
| `--proxy <url\|direct>` | Temporary proxy override for a single launch without editing `drover.ini`. |
| `--debug` | Enable verbose Drover hook logs (`DROVER_LOG=1`). |
| `--dry-run` | Print resolved executable, args, and environment without starting Discord. |
| `--status` / `status` | Show installed library, config, mode, and detected Original + Phoenix clients. |
| `sync [--force]` *(macOS)* | Pre-sync or force-rebuild the macOS APFS shadow bundle cache. |

## Environment Variables

| Variable | Effect |
|---|---|
| `DROVER_CONFIG` | Explicit path to `drover.ini`. |
| `DROVER_PACKET` | Explicit path to `drover-packet.bin`. |
| `DROVER_LOG=1` | Print hook diagnostics to `stderr`. |
| `DROVER_LOG_FILE=/path/to/file` | Append hook diagnostics to a file (useful for GUI launches). |
| `DROVER_FORCE_ACTIVE=1` | Activate hooks even in non-Discord test binaries (stripped before external children). |
| `DROVER_CODESIGN_IDENTITY` *(macOS)* | Signing identity for shadow bundles and `libdrover.dylib` (default: `-` ad-hoc). |
| `DROVER_HARDENED_RUNTIME=1` *(macOS)* | Pass `-o runtime` when signing with a full Developer certificate. |
| `DROVER_DATA_DIR` *(macOS)* | Override `~/Library/Application Support/discord-drover`. |
