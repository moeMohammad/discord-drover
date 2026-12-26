#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

DATA_DIR="${DROVER_DATA_DIR:-$HOME/Library/Application Support/discord-drover}"
RUNTIME_DIR="$DATA_DIR/runtime"
CACHE_DIR="$DATA_DIR/cache"
BIN_DIR="$HOME/.local/bin"
APPS_DIR="$HOME/Applications"

MODE="install"
PROXY_ARG=""
SET_PROXY=0
PURGE=0
INSTALL_PACKET=1
SKIP_SYNC=0

usage() {
    cat <<'EOF'
Usage: install_macos.sh [options]

Options:
  --reinstall            Rebuild universal binaries, update app/CLI, refresh shadow cache (preserves drover.ini)
  --uninstall            Remove Discord Drover.app, CLI, runtime, and shadow cache (keeps drover.ini unless --purge)
  --purge                With --uninstall, also delete ~/Library/Application Support/discord-drover
  --proxy <url|direct>   Write proxy setting into ~/Library/Application Support/discord-drover/drover.ini
  --no-packet            Do not install the bundled dist/drover-packet.bin if absent
  --no-sync              Skip pre-syncing the shadow bundle cache during install
  -h, --help             Show this help
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --reinstall)
            MODE="reinstall"; shift ;;
        --uninstall)
            MODE="uninstall"; shift ;;
        --purge)
            PURGE=1; shift ;;
        --proxy)
            PROXY_ARG="$2"; SET_PROXY=1; shift 2 ;;
        --proxy=*)
            PROXY_ARG="${1#*=}"; SET_PROXY=1; shift ;;
        --no-packet)
            INSTALL_PACKET=0; shift ;;
        --no-sync)
            SKIP_SYNC=1; shift ;;
        -h|--help)
            usage; exit 0 ;;
        *)
            echo "install_macos.sh: unknown option '$1'" >&2
            usage; exit 1 ;;
    esac
done

uninstall_macos() {
    echo "Uninstalling Discord Drover (macOS)..."
    rm -rf "$APPS_DIR/Discord Drover.app" \
           "$APPS_DIR/Discord Original Drover.app" \
           "$APPS_DIR/Discord Phoenix Drover.app" \
           "$APPS_DIR/Discord PTB Drover.app" \
           "$APPS_DIR/Discord Canary Drover.app" \
           "$APPS_DIR/Discord Development Drover.app"
    rm -f "$BIN_DIR/discord-drover" \
          "$BIN_DIR/discord-drover-original" \
          "$BIN_DIR/discord-drover-phoenix"
    rm -rf "$RUNTIME_DIR" "$CACHE_DIR"

    if [ "$PURGE" -eq 1 ]; then
        rm -rf "$DATA_DIR"
        echo "  Purged $DATA_DIR"
    else
        echo "  Kept config in $DATA_DIR (pass --purge to remove)"
    fi
    echo "Stock /Applications/Discord*.app was never modified and remains intact."
    echo "Uninstall complete."
}

if [ "$MODE" = "uninstall" ]; then
    uninstall_macos
    exit 0
fi

if ! command -v clang >/dev/null 2>&1; then
    echo "Error: clang not found. Install Xcode Command Line Tools with: xcode-select --install" >&2
    exit 1
fi

BUILD_DIR="$REPO_ROOT/build/macos"
mkdir -p "$BUILD_DIR"

COMMON_SRCS=(
    "$REPO_ROOT/unix/common/drover_log.c"
    "$REPO_ROOT/unix/common/drover_config.c"
    "$REPO_ROOT/unix/common/socket_manager.c"
    "$REPO_ROOT/unix/common/udp_bypass.c"
    "$REPO_ROOT/unix/common/proxy_translator.c"
    "$REPO_ROOT/unix/common/process_filter.c"
    "$REPO_ROOT/unix/common/env_helper.c"
)

# Build universal arm64 + x86_64 binaries when supported, falling back to host arch
HOST_ARCH="$(uname -m)"
ARCH_FLAGS=(-arch "$HOST_ARCH")
TMP_PROBE="$(mktemp -t drover-arch)"
printf 'int main(void){return 0;}\n' > "${TMP_PROBE}.c"
if clang -arch arm64 -arch x86_64 "${TMP_PROBE}.c" -o "${TMP_PROBE}" 2>/dev/null; then
    ARCH_FLAGS=(-arch arm64 -arch x86_64)
fi
rm -f "${TMP_PROBE}" "${TMP_PROBE}.c"

echo "Building libdrover.dylib (${ARCH_FLAGS[*]})..."
clang -std=c11 -O2 -Wall -Wextra -dynamiclib \
    "${ARCH_FLAGS[@]}" \
    -mmacosx-version-min=13.0 \
    -I"$REPO_ROOT/unix/common" \
    "${COMMON_SRCS[@]}" \
    "$REPO_ROOT/unix/macos/hooks_macos.c" \
    -install_name "@rpath/libdrover.dylib" \
    -framework CoreFoundation \
    -framework SystemConfiguration \
    -o "$BUILD_DIR/libdrover.dylib"

codesign --force --sign "${DROVER_CODESIGN_IDENTITY:--}" "$BUILD_DIR/libdrover.dylib"

echo "Building DiscordDrover native launcher stub (${ARCH_FLAGS[*]})..."
clang -std=c11 -O2 -Wall -Wextra \
    "${ARCH_FLAGS[@]}" \
    -mmacosx-version-min=13.0 \
    "$REPO_ROOT/unix/macos/launcher_stub.c" \
    -o "$BUILD_DIR/DiscordDrover"

mkdir -p "$RUNTIME_DIR" "$BIN_DIR" "$APPS_DIR"

# Install runtime files atomically
install -m 0755 "$BUILD_DIR/libdrover.dylib" "$RUNTIME_DIR/libdrover.dylib.tmp"
mv -f "$RUNTIME_DIR/libdrover.dylib.tmp" "$RUNTIME_DIR/libdrover.dylib"

install -m 0755 "$REPO_ROOT/unix/macos/drover_macos.py" "$RUNTIME_DIR/drover_macos.py.tmp"
mv -f "$RUNTIME_DIR/drover_macos.py.tmp" "$RUNTIME_DIR/drover_macos.py"

install -m 0755 "$BUILD_DIR/DiscordDrover" "$RUNTIME_DIR/DiscordDrover.tmp"
mv -f "$RUNTIME_DIR/DiscordDrover.tmp" "$RUNTIME_DIR/DiscordDrover"

# CLI wrappers in ~/.local/bin
cat > "$BIN_DIR/discord-drover.tmp" <<EOF
#!/usr/bin/env bash
exec python3 "$RUNTIME_DIR/drover_macos.py" "\$@"
EOF
chmod 0755 "$BIN_DIR/discord-drover.tmp"
mv -f "$BIN_DIR/discord-drover.tmp" "$BIN_DIR/discord-drover"

cat > "$BIN_DIR/discord-drover-original.tmp" <<EOF
#!/usr/bin/env bash
exec python3 "$RUNTIME_DIR/drover_macos.py" launch --client original "\$@"
EOF
chmod 0755 "$BIN_DIR/discord-drover-original.tmp"
mv -f "$BIN_DIR/discord-drover-original.tmp" "$BIN_DIR/discord-drover-original"

cat > "$BIN_DIR/discord-drover-phoenix.tmp" <<EOF
#!/usr/bin/env bash
exec python3 "$RUNTIME_DIR/drover_macos.py" launch --client phoenix "\$@"
EOF
chmod 0755 "$BIN_DIR/discord-drover-phoenix.tmp"
mv -f "$BIN_DIR/discord-drover-phoenix.tmp" "$BIN_DIR/discord-drover-phoenix"

# Create or preserve drover.ini
INI_PATH="$DATA_DIR/drover.ini"
if [ "$SET_PROXY" -eq 1 ]; then
    {
        echo "[drover]"
        echo "; Leave proxy empty for Direct mode (UDP voice bypass only)"
        if [ "$PROXY_ARG" = "direct" ] || [ -z "$PROXY_ARG" ]; then
            echo "proxy ="
        else
            echo "proxy = $PROXY_ARG"
        fi
    } > "$INI_PATH"
    echo "Updated $INI_PATH"
elif [ ! -f "$INI_PATH" ]; then
    {
        echo "[drover]"
        echo "; Proxy can use http or socks5 protocols (e.g. http://127.0.0.1:1080 or socks5://127.0.0.1:1080)"
        echo "; Leave empty for Direct mode (UDP voice bypass only, no proxy)"
        echo "proxy ="
    } > "$INI_PATH"
    echo "Created default Direct-mode config at $INI_PATH"
else
    echo "Preserved existing config at $INI_PATH"
fi

if [ "$INSTALL_PACKET" -eq 1 ] && [ -f "$REPO_ROOT/dist/drover-packet.bin" ] && [ ! -f "$DATA_DIR/drover-packet.bin" ]; then
    install -m 0644 "$REPO_ROOT/dist/drover-packet.bin" "$DATA_DIR/drover-packet.bin"
    echo "Installed default packet payload to $DATA_DIR/drover-packet.bin"
fi

create_launcher_app() {
    local channel="$1" app_title="$2" bundle_id="$3" stock_app="$4" client_mode="${5:-auto}"
    local dst_app="$APPS_DIR/$app_title.app"
    local tmp_app="$APPS_DIR/.${app_title}.app.staging.$$"

    rm -rf "$tmp_app"
    mkdir -p "$tmp_app/Contents/MacOS" "$tmp_app/Contents/Resources"

    install -m 0755 "$RUNTIME_DIR/DiscordDrover" "$tmp_app/Contents/MacOS/DiscordDrover"
    install -m 0755 "$RUNTIME_DIR/drover_macos.py" "$tmp_app/Contents/Resources/drover_macos.py"
    printf '%s\n' "$channel" > "$tmp_app/Contents/Resources/channel.txt"
    printf '%s\n' "$client_mode" > "$tmp_app/Contents/Resources/client.txt"
    cat > "$tmp_app/Contents/Resources/launcher.conf" <<EOF
channel = "$channel"
executable = "DiscordDrover"
version = "0.1.3"
EOF

    local icon_file="AppIcon"
    if [ -f "$stock_app/Contents/Resources/electron.icns" ]; then
        cp "$stock_app/Contents/Resources/electron.icns" "$tmp_app/Contents/Resources/AppIcon.icns"
    elif [ -f "$stock_app/Contents/Resources/AppIcon.icns" ]; then
        cp "$stock_app/Contents/Resources/AppIcon.icns" "$tmp_app/Contents/Resources/AppIcon.icns"
    elif [ -f "$REPO_ROOT/installer/drover.Artwork/Windows/AppIcon.icns" ]; then
        cp "$REPO_ROOT/installer/drover.Artwork/Windows/AppIcon.icns" "$tmp_app/Contents/Resources/AppIcon.icns"
    else
        icon_file=""
    fi

    cat > "$tmp_app/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleDisplayName</key>
    <string>$app_title</string>
    <key>CFBundleExecutable</key>
    <string>DiscordDrover</string>
    <key>CFBundleIconFile</key>
    <string>$icon_file</string>
    <key>CFBundleIdentifier</key>
    <string>$bundle_id</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>$app_title</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>1.0.0</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
</dict>
</plist>
EOF

    codesign --force --deep --sign "${DROVER_CODESIGN_IDENTITY:--}" "$tmp_app"
    rm -rf "$dst_app"
    mv "$tmp_app" "$dst_app"
    echo "Installed launcher app: $dst_app"
}

create_launcher_app "stable" "Discord Drover" "com.drover.DiscordDrover" "/Applications/Discord.app" "auto"

if ls -d "$HOME/Library/Application Support/discord"/app-* >/dev/null 2>&1 || [ -d "/Applications/Discord.app" ]; then
    create_launcher_app "stable" "Discord Original Drover" "com.drover.DiscordOriginalDrover" "/Applications/Discord.app" "original"
fi
if ls -d "$HOME/Library/Application Support/discord"/phoenix-* >/dev/null 2>&1; then
    create_launcher_app "stable" "Discord Phoenix Drover" "com.drover.DiscordPhoenixDrover" "/Applications/Discord.app" "phoenix"
fi

if [ -d "/Applications/Discord PTB.app" ] || [ -d "$HOME/Library/Application Support/discordptb" ]; then
    create_launcher_app "ptb" "Discord PTB Drover" "com.drover.DiscordPTBDrover" "/Applications/Discord PTB.app" "auto"
fi
if [ -d "/Applications/Discord Canary.app" ] || [ -d "$HOME/Library/Application Support/discordcanary" ]; then
    create_launcher_app "canary" "Discord Canary Drover" "com.drover.DiscordCanaryDrover" "/Applications/Discord Canary.app" "auto"
fi

if [ "$SKIP_SYNC" -eq 0 ]; then
    echo "Pre-syncing macOS shadow bundle cache (Original + Phoenix)..."
    python3 "$RUNTIME_DIR/drover_macos.py" sync --channel stable --client all || true
fi

echo ""
echo "Discord Drover (macOS) installed successfully!"
echo "  Launcher Apps: $APPS_DIR/Discord Drover.app (auto)"
[ -d "$APPS_DIR/Discord Original Drover.app" ] && echo "                 $APPS_DIR/Discord Original Drover.app (Original Electron)"
[ -d "$APPS_DIR/Discord Phoenix Drover.app" ] && echo "                 $APPS_DIR/Discord Phoenix Drover.app (Phoenix)"
echo "  CLI:           $BIN_DIR/discord-drover, discord-drover-original, discord-drover-phoenix"
echo "  Library:       $RUNTIME_DIR/libdrover.dylib"
echo "  Config:        $INI_PATH"
echo "  Stock App:     /Applications/Discord.app (untouched)"
if [[ ":$PATH:" != *":$BIN_DIR:"* ]]; then
    echo "  Note: add '$BIN_DIR' to your PATH to run 'discord-drover' directly."
fi
if pgrep -fiE '(^|/)(Discord|Discord Helper)( |$)' >/dev/null 2>&1; then
    echo "  Note: Discord is currently running. Quit and reopen 'Discord Drover' to load the updated dylib."
fi
