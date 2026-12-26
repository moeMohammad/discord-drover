#!/usr/bin/env bash
set -euo pipefail

# Unified cross-platform installer for Discord Drover (Linux & macOS).
# Supports both local repo installs and curl-piped installs.

SCRIPT_SOURCE="${BASH_SOURCE[0]:-}"
if [ -n "$SCRIPT_SOURCE" ] && [ -f "$SCRIPT_SOURCE" ]; then
    REPO_ROOT="$(cd "$(dirname "$SCRIPT_SOURCE")" && pwd)"
else
    # Invoked via curl | bash: clone the fork into a temporary directory and install from it
    REPO_URL="${DROVER_REPO_URL:-https://github.com/moeMohammad/discord-drover.git}"
    TMP_CLONE="$(mktemp -d /tmp/discord-drover-install.XXXXXX)"
    trap 'rm -rf "$TMP_CLONE"' EXIT
    echo "Cloning $REPO_URL..."
    git clone --depth 1 "$REPO_URL" "$TMP_CLONE"
    REPO_ROOT="$TMP_CLONE"
fi

OS="$(uname -s)"
case "$OS" in
    Linux)
        exec bash "$REPO_ROOT/unix/linux/install_linux.sh" "$@" ;;
    Darwin)
        exec bash "$REPO_ROOT/unix/macos/install_macos.sh" "$@" ;;
    *)
        echo "Unsupported OS '$OS' for install.sh. On Windows, use drover.exe from releases." >&2
        exit 1 ;;
esac
