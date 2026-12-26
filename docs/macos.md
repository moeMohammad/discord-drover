# macOS Guide

macOS support uses a Mach-O `DYLD_INTERPOSE` universal library (`libdrover.dylib`) paired with an **update-proof APFS Shadow-Sync Launcher** (`~/Applications/Discord Drover.app` + `~/.local/bin/discord-drover`).

## Why Naive macOS Drover Setups Break on Updates (and How This Fork Solves It)

Modern macOS Discord uses a **thin universal launcher** at `/Applications/Discord.app` that dispatches to versioned, notarized, Hardened-Runtime `.app` bundles inside `~/Library/Application Support/discord/`:
- `app-<ver>/Discord.app` (Original Electron)
- `phoenix-<ver>/Discord.app` (Discord Phoenix)
- Controlled by `launcher_settings.toml` (`distribution = "phoenix"` or `"app"`) and `install-state/{app,phoenix}.toml` (`next = "<ver>"`).

Modifying `/Applications/Discord.app` or `~/Library/Application Support/discord/{app,phoenix}-*/Discord.app` in place breaks because:
1. **Delta updates fail:** Discord applies binary diffs (`Bidiff`/`Exediff`) against the installed versioned host bundle; modified Mach-O binaries fail verification.
2. **Updates silently undo patches:** Every update downloads a brand-new `phoenix-<newver>/Discord.app` (or `app-<newver>/Discord.app`) with Hardened Runtime enabled and garbage-collects the old version, causing `dyld` to silently strip `DYLD_INSERT_LIBRARIES`.
3. **Broken signatures / restricted entitlements crash AMFI:** Ad-hoc re-signing while retaining Apple Team-bound entitlements (`com.apple.application-identifier`, `keychain-access-groups`, `com.apple.developer.associated-domains`) causes macOS AMFI to immediately `SIGKILL` the app (`EXC_CRASH - Code Signature Invalid`).

### Our Solution: APFS Copy-on-Write Shadow-Sync Architecture

1. **Stock Discord stays 100% untouched.** `/Applications/Discord*.app` and every `~/Library/Application Support/discord/{app,phoenix}-*/Discord.app` remain pristine and validly signed by Discord (`53Q6R32WPB`). Delta updates always succeed.
2. **Dynamic resolution at every launch.** Opening `~/Applications/Discord Drover.app` (or running `discord-drover`) reads `launcher_settings.toml` and `install-state/{app,phoenix}.toml` to locate the currently active official host bundle (or legacy `/Applications/Discord.app` on older installs).
3. **Instant APFS clone & sanitized re-sign.** `drover_macos.py` checks a fingerprint stamp in `~/Library/Application Support/discord-drover/cache/<channel>/<kind>-<ver>/`:
   - **No update (normal launch):** Stamp matches → launches immediately in ~20 ms.
   - **After any Discord update, client switch (`app` ↔ `phoenix`), or `make reinstall`:** Uses APFS copy-on-write (`cp -cR`, zero extra disk space, <1 s) to clone the fresh official bundle into a staging directory, symlinks sibling assets (`modules/`, `discord-packaging.json`), sanitizes entitlements bottom-up across all Mach-O binaries, frameworks, and helpers (stripping only Apple Team-bound entitlements while keeping JIT, microphone, camera, and network entitlements and adding `disable-library-validation` + `allow-dyld-environment-variables`), atomically swaps the cache dir, and garbage-collects obsolete cached versions.
4. **Seamless update-restart handoff.** `Discord Drover.app` bundles `Contents/Resources/launcher.conf`, embeds Discord's `discord-launcher-capability-version=2;` marker in its universal Mach-O stub, uses a dedicated `com.drover.*` `CFBundleIdentifier` (avoiding macOS TCC collisions with stock `com.hnc.Discord`), exports `DISCORD_LAUNCHER_BUNDLE_PATH=~/Applications/Discord Drover.app` + `DROVER_LAUNCHER_BIN`, and intercepts relaunches of `/Applications/Discord.app/Contents/MacOS/Discord` in `hooks_macos.c`. Clicking **Update & Restart** inside Electron re-enters `Discord Drover.app`, syncs the brand-new version automatically, and relaunches with Drover active. (Because Phoenix's shadow bundle is kept isolated outside `~/Library/Application Support/discord/`, Phoenix treats the shadow copy as standalone and leaves updates off while running in shadow mode; launching Electron or stock `/Applications/Discord.app` once pulls new Phoenix releases, which `Discord Drover.app` auto-syncs on next launch.)

## Installed Files

| Path | Purpose |
|---|---|
| `~/Applications/Discord Drover.app` | Native universal (`arm64` + `x86_64`) auto launcher app bundle (follows Discord's active client setting). |
| `~/Applications/Discord Original Drover.app` | Dedicated launcher app for Original Electron (`app-*`) via Drover. |
| `~/Applications/Discord Phoenix Drover.app` | Dedicated launcher app for Discord Phoenix (`phoenix-*`) via Drover. |
| `~/.local/bin/discord-drover` | CLI wrapper for `drover_macos.py` (plus `discord-drover-original` and `discord-drover-phoenix`). |
| `~/Library/Application Support/discord-drover/runtime/libdrover.dylib` | Universal `DYLD_INTERPOSE` + `SCDynamicStoreCopyProxies` hook library. |
| `~/Library/Application Support/discord-drover/runtime/drover_macos.py` | Shadow-sync engine and launcher. |
| `~/Library/Application Support/discord-drover/drover.ini` | Proxy configuration (default: Direct mode). Preserved on reinstall. |
| `~/Library/Application Support/discord-drover/drover-packet.bin` | Optional UDP prelude payload (hot-reloaded on every voice connection). |
| `~/Library/Application Support/discord-drover/cache/` | Auto-managed APFS CoW shadow bundles (safe to delete anytime; auto-rebuilt on next launch). |

## Launching Original vs Phoenix

```bash
open -a "Discord Drover"           # Launch active client (auto)
discord-drover                     # Same from terminal
discord-drover --client original   # Force classic Electron (app-*)
discord-drover --client phoenix    # Force Discord Phoenix (phoenix-*)
discord-drover status              # Show detected clients, cache, and config
discord-drover sync --force        # Manually force-rebuild shadow cache
```

## macOS Platform Notes (SIP, Keychain, TCC, Krisp)

- **SIP stays enabled:** No need to disable System Integrity Protection.
- **macOS App Data Protection (Sequoia / Tahoe+):** Newer macOS versions restrict apps from reading `~/Library/Application Support/discord` (`kTCCServiceSystemPolicyAppDataDetailed`) without permission, and silently deny ad-hoc signed `.app` bundles without showing a prompt. If opening `Discord Drover.app` from Spotlight/Finder reports a permission block, add `~/Applications/Discord Drover.app` under **System Settings → Privacy & Security → Full Disk Access** (or launch via Terminal with `discord-drover`).
- **Code signing identity:** Defaults to ad-hoc signing (`-`) so it works on any Mac with Xcode Command Line Tools (`xcode-select --install`). You can optionally set `DROVER_CODESIGN_IDENTITY="Apple Development: ..."` (or a local self-signed code-signing certificate in Keychain Access) before running `./install.sh --reinstall` to keep macOS TCC permissions (Full Disk Access, Microphone, Camera, Screen Recording) stable across reinstalls and Discord updates.
- **Keychain access groups:** Because Apple restricts `53Q6R32WPB.*` Keychain access groups to Discord's own Team ID, Phoenix automatically falls back to its local fallback session store and Electron prompts once for `Discord Safe Storage` if needed.
- **Krisp noise suppression in Phoenix:** Phoenix runs a `krisp::host_check` that verifies Discord's official `53Q6R32WPB` code signature. Standard voice and WebRTC audio work normally, though Krisp AI noise suppression may decline to load in re-signed shadow builds.

## Troubleshooting

```bash
# Inspect detected bundles and config
discord-drover status

# Launch with live hook logging
discord-drover --debug --client phoenix

# Force a clean shadow cache rebuild (stock Discord is untouched)
discord-drover sync --force
```
