#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
LIB_DIR="$HOME/.local/lib/discord-drover"
BIN_DIR="$HOME/.local/bin"
CONFIG_DIR="$CONFIG_HOME/discord-drover"
APPS_DIR="$DATA_HOME/applications"

MODE="install"
PROXY_ARG=""
SET_PROXY=0
SKIP_DESKTOP=0
INSTALL_PACKET=1

usage() {
    cat <<'EOF'
Usage: install_linux.sh [options]

Options:
  --reinstall            Rebuild and reinstall binary/launcher/desktop entries, preserving drover.ini
  --uninstall            Remove installed library, launcher, and desktop overrides (keeps drover.ini unless --purge)
  --purge                With --uninstall, also delete ~/.config/discord-drover
  --proxy <url|direct>   Write proxy setting into ~/.config/discord-drover/drover.ini
  --no-packet            Do not install the bundled dist/drover-packet.bin if absent
  --no-desktop           Skip creating ~/.local/share/applications desktop overrides
  -h, --help             Show this help
EOF
}

PURGE=0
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
        --no-desktop)
            SKIP_DESKTOP=1; shift ;;
        -h|--help)
            usage; exit 0 ;;
        *)
            echo "install_linux.sh: unknown option '$1'" >&2
            usage; exit 1 ;;
    esac
done

uninstall_linux() {
    echo "Uninstalling Discord Drover (Linux)..."
    rm -f "$LIB_DIR/libdrover.so"
    rmdir "$LIB_DIR" 2>/dev/null || true
    rm -f "$BIN_DIR/discord-drover" \
          "$BIN_DIR/discord-drover-original" \
          "$BIN_DIR/discord-drover-phoenix"

    for desktop in discord.desktop discord-ptb.desktop discord-canary.desktop \
                   discord-drover-original.desktop discord-drover-phoenix.desktop; do
        local f="$APPS_DIR/$desktop"
        if [ -f "$f" ] && grep -q "X-Discord-Drover=true" "$f" 2>/dev/null; then
            rm -f "$f"
            echo "  Removed desktop override: $f"
        fi
    done
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database "$APPS_DIR" 2>/dev/null || true
    fi

    if [ "$PURGE" -eq 1 ]; then
        rm -rf "$CONFIG_DIR"
        echo "  Purged config directory: $CONFIG_DIR"
    else
        echo "  Kept config directory: $CONFIG_DIR (pass --purge to remove)"
    fi
    echo "Uninstall complete."
}

if [ "$MODE" = "uninstall" ]; then
    uninstall_linux
    exit 0
fi

CC="${CC:-cc}"
if ! command -v "$CC" >/dev/null 2>&1; then
    echo "Error: C compiler ($CC) not found. Install gcc or clang first." >&2
    exit 1
fi

echo "Building libdrover.so..."
BUILD_DIR="$REPO_ROOT/build/linux"
mkdir -p "$BUILD_DIR"

"$CC" -std=c11 -O2 -Wall -Wextra -fPIC -shared \
    -D_GNU_SOURCE \
    -I"$REPO_ROOT/unix/common" \
    "$REPO_ROOT/unix/common/drover_log.c" \
    "$REPO_ROOT/unix/common/drover_config.c" \
    "$REPO_ROOT/unix/common/socket_manager.c" \
    "$REPO_ROOT/unix/common/udp_bypass.c" \
    "$REPO_ROOT/unix/common/proxy_translator.c" \
    "$REPO_ROOT/unix/common/process_filter.c" \
    "$REPO_ROOT/unix/common/env_helper.c" \
    "$REPO_ROOT/unix/linux/hooks_linux.c" \
    -o "$BUILD_DIR/libdrover.so" \
    -ldl -lpthread

mkdir -p "$LIB_DIR" "$BIN_DIR" "$CONFIG_DIR"

# Install atomically so a running Discord process never crashes on an overwritten mmap'd .so
install -m 0755 "$BUILD_DIR/libdrover.so" "$LIB_DIR/libdrover.so.tmp"
mv -f "$LIB_DIR/libdrover.so.tmp" "$LIB_DIR/libdrover.so"

install -m 0755 "$REPO_ROOT/unix/linux/launcher.sh" "$BIN_DIR/discord-drover.tmp"
mv -f "$BIN_DIR/discord-drover.tmp" "$BIN_DIR/discord-drover"

cat > "$BIN_DIR/discord-drover-original.tmp" <<EOF
#!/usr/bin/env bash
exec "$BIN_DIR/discord-drover" --client=original "\$@"
EOF
chmod 0755 "$BIN_DIR/discord-drover-original.tmp"
mv -f "$BIN_DIR/discord-drover-original.tmp" "$BIN_DIR/discord-drover-original"

cat > "$BIN_DIR/discord-drover-phoenix.tmp" <<EOF
#!/usr/bin/env bash
exec "$BIN_DIR/discord-drover" --client=phoenix "\$@"
EOF
chmod 0755 "$BIN_DIR/discord-drover-phoenix.tmp"
mv -f "$BIN_DIR/discord-drover-phoenix.tmp" "$BIN_DIR/discord-drover-phoenix"

# Initialize or update drover.ini
INI_PATH="$CONFIG_DIR/drover.ini"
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

if [ "$INSTALL_PACKET" -eq 1 ] && [ -f "$REPO_ROOT/dist/drover-packet.bin" ] && [ ! -f "$CONFIG_DIR/drover-packet.bin" ]; then
    install -m 0644 "$REPO_ROOT/dist/drover-packet.bin" "$CONFIG_DIR/drover-packet.bin"
    echo "Installed default packet payload to $CONFIG_DIR/drover-packet.bin"
fi

# Create XDG desktop overrides so launching Discord from desktop menus / URIs uses Drover
install_desktop_override() {
    local channel="$1" desktop_name="$2" sys_desktop="$3" display_name="$4" icon_name="$5"
    if [ ! -f "$sys_desktop" ]; then
        return 0
    fi
    local dst="$APPS_DIR/$desktop_name"
    cat > "$dst" <<EOF
[Desktop Entry]
Name=$display_name
StartupWMClass=discord
Comment=All-in-one voice and text chat (launched via Discord Drover)
GenericName=Internet Messenger
Exec=$BIN_DIR/discord-drover --channel=$channel -- --url -- %u
Icon=$icon_name
Type=Application
Categories=Network;InstantMessaging;
MimeType=x-scheme-handler/discord;
X-Discord-Drover=true
EOF
    echo "Installed desktop entry override: $dst"
}

if [ "$SKIP_DESKTOP" -eq 0 ]; then
    mkdir -p "$APPS_DIR"
    install_desktop_override "stable" "discord.desktop" "/usr/share/applications/discord.desktop" "Discord" "discord"
    install_desktop_override "ptb" "discord-ptb.desktop" "/usr/share/applications/discord-ptb.desktop" "Discord PTB" "discord-ptb"
    install_desktop_override "canary" "discord-canary.desktop" "/usr/share/applications/discord-canary.desktop" "Discord Canary" "discord-canary"

    # Also provide explicit launchers for both Original (Electron) and Phoenix when installed
    if ls -d "$CONFIG_HOME"/discord/app-* >/dev/null 2>&1 || [ -x "/usr/bin/discord" ] || [ -x "/opt/discord/Discord" ]; then
        cat > "$APPS_DIR/discord-drover-original.desktop" <<EOF
[Desktop Entry]
Name=Discord Original (Drover)
StartupWMClass=discord
Comment=Discord Original (Electron) client launched via Discord Drover
GenericName=Internet Messenger
Exec=$BIN_DIR/discord-drover --client=original -- --url -- %u
Icon=discord
Type=Application
Categories=Network;InstantMessaging;
X-Discord-Drover=true
EOF
        echo "Installed Original desktop entry: $APPS_DIR/discord-drover-original.desktop"
    fi

    if ls -d "$CONFIG_HOME"/discord/phoenix-* >/dev/null 2>&1; then
        cat > "$APPS_DIR/discord-drover-phoenix.desktop" <<EOF
[Desktop Entry]
Name=Discord Phoenix (Drover)
StartupWMClass=discord
Comment=Discord Phoenix client launched via Discord Drover
GenericName=Internet Messenger
Exec=$BIN_DIR/discord-drover --client=phoenix -- %u
Icon=discord
Type=Application
Categories=Network;InstantMessaging;
X-Discord-Drover=true
EOF
        echo "Installed Phoenix desktop entry: $APPS_DIR/discord-drover-phoenix.desktop"
    fi

    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database "$APPS_DIR" 2>/dev/null || true
    fi
fi

echo ""
echo "Discord Drover (Linux) installed successfully!"
echo "  Library:   $LIB_DIR/libdrover.so"
echo "  Launchers: $BIN_DIR/discord-drover (auto), discord-drover-original, discord-drover-phoenix"
echo "  Config:    $INI_PATH"
if [[ ":$PATH:" != *":$BIN_DIR:"* ]]; then
    echo "  Note: add '$BIN_DIR' to your PATH to run 'discord-drover' directly."
fi
if pgrep -fiE '(^|/)(Discord|discord-phoenix)( |$)' >/dev/null 2>&1; then
    echo "  Note: Discord is currently running. Restart Discord to load the updated libdrover.so."
fi
