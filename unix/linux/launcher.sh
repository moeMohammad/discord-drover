#!/usr/bin/env bash
set -euo pipefail

# Discord Drover launcher for Linux (supports original Electron & Phoenix clients across channels)

CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
DROVER_CONFIG_DIR="${DROVER_CONFIG_DIR:-$CONFIG_HOME/discord-drover}"
DROVER_CONFIG="${DROVER_CONFIG:-$DROVER_CONFIG_DIR/drover.ini}"
DROVER_LIB="${DROVER_LIB:-$HOME/.local/lib/discord-drover/libdrover.so}"

CHANNEL="stable"
CLIENT="auto"
DRY_RUN=0
PASS_ARGS=()

usage() {
    cat <<'EOF'
Usage: discord-drover [drover options] [-- discord args...]

Drover options:
  --client <auto|original|electron|app|phoenix>
                         Which Discord client to launch (default: auto)
  --channel <stable|ptb|canary|development>
                         Discord release channel (default: stable)
  --config <path>        Path to drover.ini (default: ~/.config/discord-drover/drover.ini)
  --packet <path>        Path to optional drover-packet.bin
  --proxy <url|direct>   Temporarily override proxy for this launch
  --debug                Enable verbose Drover hook logging (DROVER_LOG=1)
  --status               Show detected Discord clients, config, and library paths
  --dry-run              Print resolved command and environment without launching
  -h, --help             Show this help
EOF
}

PROXY_OVERRIDE=""
SHOW_STATUS=0

while [ $# -gt 0 ]; do
    case "$1" in
        --client)
            CLIENT="$2"; shift 2 ;;
        --client=*)
            CLIENT="${1#*=}"; shift ;;
        --channel)
            CHANNEL="$2"; shift 2 ;;
        --channel=*)
            CHANNEL="${1#*=}"; shift ;;
        --config)
            DROVER_CONFIG="$2"; shift 2 ;;
        --config=*)
            DROVER_CONFIG="${1#*=}"; shift ;;
        --packet)
            export DROVER_PACKET="$2"; shift 2 ;;
        --packet=*)
            export DROVER_PACKET="${1#*=}"; shift ;;
        --proxy)
            PROXY_OVERRIDE="$2"; shift 2 ;;
        --proxy=*)
            PROXY_OVERRIDE="${1#*=}"; shift ;;
        --debug)
            export DROVER_LOG=1; shift ;;
        --status)
            SHOW_STATUS=1; shift ;;
        --dry-run)
            DRY_RUN=1; shift ;;
        -h|--help)
            usage; exit 0 ;;
        --)
            shift
            PASS_ARGS+=("$@")
            break ;;
        *)
            PASS_ARGS+=("$1"); shift ;;
    esac
done

case "$CHANNEL" in
    stable)
        DIR_NAME="discord"
        BIN_NAME="Discord"
        SYS_CMD="discord" ;;
    ptb)
        DIR_NAME="discordptb"
        BIN_NAME="DiscordPTB"
        SYS_CMD="discord-ptb" ;;
    canary)
        DIR_NAME="discordcanary"
        BIN_NAME="DiscordCanary"
        SYS_CMD="discord-canary" ;;
    development|dev)
        DIR_NAME="discorddevelopment"
        BIN_NAME="DiscordDevelopment"
        SYS_CMD="discord-development" ;;
    *)
        echo "discord-drover: unknown channel '$CHANNEL'" >&2
        exit 1 ;;
esac

DISCORD_DIR="$CONFIG_HOME/$DIR_NAME"

read_toml_value() {
    local file="$1" key="$2"
    [ -f "$file" ] || return 1
    awk -F'=' -v k="$key" '
        $1 ~ "^[[:space:]]*" k "[[:space:]]*$" {
            val = $2
            sub(/^[[:space:]]*/, "", val)
            sub(/[[:space:]]*$/, "", val)
            gsub(/^["'\'']|["'\'']$/, "", val)
            print val
            exit
        }
    ' "$file"
}

find_latest_version_dir() {
    local base="$1" prefix="$2"
    local best=""
    for d in "$base"/${prefix}*; do
        [ -d "$d" ] || continue
        best="$d"
    done
    # Prefer version-sorted highest directory
    local sorted
    sorted="$(ls -1d "$base"/${prefix}* 2>/dev/null | sort -V | tail -n 1 || true)"
    if [ -n "$sorted" ] && [ -d "$sorted" ]; then
        printf '%s\n' "$sorted"
    elif [ -n "$best" ]; then
        printf '%s\n' "$best"
    fi
}

resolve_original_exe() {
    local next_ver
    next_ver="$(read_toml_value "$DISCORD_DIR/install-state/app.toml" "next" 2>/dev/null || true)"
    if [ -n "$next_ver" ] && [ -x "$DISCORD_DIR/app-$next_ver/$BIN_NAME" ]; then
        printf '%s\n' "$DISCORD_DIR/app-$next_ver/$BIN_NAME"
        return 0
    fi

    local latest_app
    latest_app="$(find_latest_version_dir "$DISCORD_DIR" "app-")"
    if [ -n "$latest_app" ] && [ -x "$latest_app/$BIN_NAME" ]; then
        printf '%s\n' "$latest_app/$BIN_NAME"
        return 0
    fi

    for candidate in \
        "/opt/$DIR_NAME/$BIN_NAME" \
        "/usr/share/$DIR_NAME/$BIN_NAME" \
        "/usr/lib/$DIR_NAME/$BIN_NAME" \
        "/usr/lib64/$DIR_NAME/$BIN_NAME" \
        "$HOME/Discord/$BIN_NAME"; do
        if [ -x "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done

    return 1
}

resolve_phoenix_exe() {
    local next_ver
    next_ver="$(read_toml_value "$DISCORD_DIR/install-state/phoenix.toml" "next" 2>/dev/null || true)"
    if [ -n "$next_ver" ]; then
        if [ -x "$DISCORD_DIR/phoenix-$next_ver/bin/discord-phoenix" ]; then
            printf '%s\n' "$DISCORD_DIR/phoenix-$next_ver/bin/discord-phoenix"
            return 0
        fi
        if [ -x "$DISCORD_DIR/phoenix-$next_ver/$BIN_NAME" ]; then
            printf '%s\n' "$DISCORD_DIR/phoenix-$next_ver/$BIN_NAME"
            return 0
        fi
    fi

    local latest_phx
    latest_phx="$(find_latest_version_dir "$DISCORD_DIR" "phoenix-")"
    if [ -n "$latest_phx" ]; then
        if [ -x "$latest_phx/bin/discord-phoenix" ]; then
            printf '%s\n' "$latest_phx/bin/discord-phoenix"
            return 0
        fi
        if [ -x "$latest_phx/$BIN_NAME" ]; then
            printf '%s\n' "$latest_phx/$BIN_NAME"
            return 0
        fi
    fi

    return 1
}

resolve_auto_exe() {
    # Respect launcher_settings.toml if Discord switched distribution to phoenix/app
    local dist
    dist="$(read_toml_value "$DISCORD_DIR/launcher_settings.toml" "distribution" 2>/dev/null || true)"
    if [ "$dist" = "phoenix" ]; then
        if resolve_phoenix_exe; then
            return 0
        fi
    elif [ "$dist" = "app" ]; then
        if resolve_original_exe; then
            return 0
        fi
    fi

    # Respect Discord's active host symlink/launcher if present
    if [ -x "$DISCORD_DIR/$BIN_NAME" ]; then
        printf '%s\n' "$DISCORD_DIR/$BIN_NAME"
        return 0
    fi

    # System wrapper (e.g. /usr/bin/discord) which can also bootstrap a fresh install
    if [ -x "/usr/bin/$SYS_CMD" ]; then
        printf '%s\n' "/usr/bin/$SYS_CMD"
        return 0
    fi

    if resolve_original_exe; then
        return 0
    fi
    if resolve_phoenix_exe; then
        return 0
    fi
    return 1
}

read_proxy_from_ini() {
    local ini="$1"
    [ -f "$ini" ] || return 0
    awk '
        BEGIN { in_sec = 0 }
        /^[[:space:]]*\[/ {
            sec = $0
            sub(/^[[:space:]]*\[/, "", sec)
            sub(/\].*$/, "", sec)
            gsub(/^[[:space:]]+|[[:space:]]+$/, "", sec)
            in_sec = (tolower(sec) == "drover")
            next
        }
        in_sec && /^[[:space:]]*[Pp][Rr][Oo][Xx][Yy][[:space:]]*=/ {
            val = $0
            sub(/^[^=]*=/, "", val)
            sub(/[[:space:]]+[;#].*$/, "", val)
            gsub(/^[[:space:]]+|[[:space:]]+$/, "", val)
            gsub(/^["'\'']|["'\'']$/, "", val)
            print val
            exit
        }
    ' "$ini"
}

parse_chrome_proxy() {
    local raw="$1"
    [ -n "$raw" ] || return 0
    python3 - "$raw" <<'PY' 2>/dev/null || true
import re, sys
raw = sys.argv[1].strip().rstrip('/')
m = re.match(r'^(?:([a-zA-Z0-9]+)://)?(?:[^@]+@)?(\[[^\]]+\]|[^:/\s]+):(\d+)$', raw)
if not m:
    sys.exit(0)
prot = (m.group(1) or 'http').lower()
if prot == 'https':
    prot = 'http'
if prot not in ('http', 'socks5'):
    sys.exit(0)
host, port = m.group(2), int(m.group(3))
if 1 <= port <= 65535:
    print(f"{prot}://{host}:{port}")
PY
}

is_electron_target() {
    local exe="$1"
    local resolved="$exe"
    if [ -L "$exe" ]; then
        resolved="$(readlink -f "$exe" 2>/dev/null || printf '%s' "$exe")"
    fi
    case "$resolved" in
        */phoenix-*/*|*discord-phoenix*) return 1 ;;
        */app-*/*|*/Discord|*/DiscordPTB|*/DiscordCanary|*/DiscordDevelopment) return 0 ;;
        /usr/bin/discord*)
            local target="$DISCORD_DIR/$BIN_NAME"
            if [ -L "$target" ]; then
                local real_t
                real_t="$(readlink -f "$target" 2>/dev/null || true)"
                case "$real_t" in
                    */phoenix-*/*|*discord-phoenix*) return 1 ;;
                esac
            fi
            return 0 ;;
        *) return 1 ;;
    esac
}

if [ "$SHOW_STATUS" -eq 1 ]; then
    echo "Discord Drover (Linux)"
    echo "  Library:         $DROVER_LIB $([ -f "$DROVER_LIB" ] && echo '[OK]' || echo '[MISSING]')"
    echo "  Config:          $DROVER_CONFIG $([ -f "$DROVER_CONFIG" ] && echo '[OK]' || echo '[DEFAULT: direct]')"
    cur_proxy="$(read_proxy_from_ini "$DROVER_CONFIG")"
    echo "  Mode:            ${cur_proxy:-direct (UDP bypass only)}"
    pkt_default="$DROVER_CONFIG_DIR/drover-packet.bin"
    echo "  Packet file:     ${DROVER_PACKET:-$pkt_default} $([ -f "${DROVER_PACKET:-$pkt_default}" ] && echo '[PRESENT]' || echo '[optional/absent]')"
    echo "  Channel dir:     $DISCORD_DIR"
    echo "  Original client: $(resolve_original_exe 2>/dev/null || echo 'not found')"
    echo "  Phoenix client:  $(resolve_phoenix_exe 2>/dev/null || echo 'not found')"
    echo "  Auto target:     $(resolve_auto_exe 2>/dev/null || echo 'not found')"
    exit 0
fi

if [ ! -f "$DROVER_LIB" ]; then
    echo "discord-drover: library not found at $DROVER_LIB" >&2
    echo "Run ./install.sh (or make reinstall) from your discord-drover repo." >&2
    exit 1
fi

TARGET_EXE=""
case "$CLIENT" in
    auto)
        TARGET_EXE="$(resolve_auto_exe || true)" ;;
    original|electron|app)
        TARGET_EXE="$(resolve_original_exe || true)" ;;
    phoenix)
        TARGET_EXE="$(resolve_phoenix_exe || true)" ;;
    *)
        echo "discord-drover: unknown client '$CLIENT' (use auto, original, or phoenix)" >&2
        exit 1 ;;
esac

if [ -z "$TARGET_EXE" ] || [ ! -x "$TARGET_EXE" ]; then
    echo "discord-drover: could not locate Discord ($CLIENT / $CHANNEL) executable." >&2
    exit 1
fi

TMP_CONFIG=""
cleanup() {
    if [ -n "$TMP_CONFIG" ] && [ -f "$TMP_CONFIG" ]; then
        rm -f "$TMP_CONFIG"
    fi
}
trap cleanup EXIT

if [ -n "$PROXY_OVERRIDE" ]; then
    TMP_CONFIG="$(mktemp /tmp/drover-override.XXXXXX.ini)"
    {
        echo "[drover]"
        if [ "$PROXY_OVERRIDE" = "direct" ]; then
            echo "proxy ="
        else
            echo "proxy = $PROXY_OVERRIDE"
        fi
    } > "$TMP_CONFIG"
    export DROVER_CONFIG="$TMP_CONFIG"
    ACTIVE_PROXY="$( [ "$PROXY_OVERRIDE" = "direct" ] && echo "" || echo "$PROXY_OVERRIDE" )"
else
    export DROVER_CONFIG
    ACTIVE_PROXY="$(read_proxy_from_ini "$DROVER_CONFIG")"
fi

# Insert --proxy-server for Chromium/Electron before any "--" separator (matching upstream)
FINAL_ARGS=()
CHROME_PROXY=""
if [ -n "$ACTIVE_PROXY" ] && is_electron_target "$TARGET_EXE"; then
    CHROME_PROXY="$(parse_chrome_proxy "$ACTIVE_PROXY")"
fi

if [ -n "$CHROME_PROXY" ]; then
    inserted=0
    for arg in "${PASS_ARGS[@]}"; do
        if [ "$inserted" -eq 0 ] && [ "$arg" = "--" ]; then
            FINAL_ARGS+=("--proxy-server=$CHROME_PROXY")
            inserted=1
        fi
        FINAL_ARGS+=("$arg")
    done
    if [ "$inserted" -eq 0 ]; then
        FINAL_ARGS+=("--proxy-server=$CHROME_PROXY")
    fi
else
    FINAL_ARGS=("${PASS_ARGS[@]}")
fi

if [ -n "${LD_PRELOAD:-}" ]; then
    case ":$LD_PRELOAD:" in
        *":$DROVER_LIB:"*) NEW_LD_PRELOAD="$LD_PRELOAD" ;;
        *) NEW_LD_PRELOAD="$DROVER_LIB:$LD_PRELOAD" ;;
    esac
else
    NEW_LD_PRELOAD="$DROVER_LIB"
fi

if [ "$DRY_RUN" -eq 1 ]; then
    echo "LD_PRELOAD=$NEW_LD_PRELOAD"
    echo "DROVER_CONFIG=$DROVER_CONFIG"
    [ -n "${DROVER_PACKET:-}" ] && echo "DROVER_PACKET=$DROVER_PACKET"
    printf 'EXEC:'
    printf ' %q' "$TARGET_EXE" "${FINAL_ARGS[@]}"
    printf '\n'
    exit 0
fi

export LD_PRELOAD="$NEW_LD_PRELOAD"

# If using a temporary override config, don't exec away before the file is read;
# keep a subshell or avoid trap deleting it before Discord starts.
if [ -n "$TMP_CONFIG" ]; then
    trap - EXIT
    ( sleep 15; rm -f "$TMP_CONFIG" ) >/dev/null 2>&1 &
fi

exec "$TARGET_EXE" "${FINAL_ARGS[@]}"
