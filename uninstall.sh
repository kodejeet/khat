#!/usr/bin/env bash
# uninstall.sh — remove the per-user khat installation safely.
#
# Usage:
#   ./uninstall.sh [--prefix=$HOME/.local] [--purge]
#
#   --purge   additionally delete configuration and synchronization state
#             (${XDG_CONFIG_HOME:-$HOME/.config}/khat,
#              ${XDG_DATA_HOME:-$HOME/.local/share}/khat).
#             OAuth tokens in the desktop keyring stay unaffected; revoke
#             access at https://myaccount.google.com/permissions.
#
# Without --purge your account data (config.json, optional oauth-client.json,
# state.db) is preserved so reinstalling keeps your accounts intact.

set -euo pipefail

PREFIX="$HOME/.local"
PURGE=0

for arg in "$@"; do
    case "$arg" in
        --prefix=*) PREFIX="${arg#--prefix=}" ;;
        --purge) PURGE=1 ;;
        -h|--help)
            echo "Usage: uninstall.sh [--prefix=DIR] [--purge]"
            exit 0 ;;
        *) echo "uninstall.sh: unknown option '$arg'" >&2; exit 2 ;;
    esac
done

if [ -z "$PREFIX" ]; then
    echo "uninstall.sh: prefix cannot be empty" >&2
    exit 2
fi
PREFIX="$(readlink -m -- "$PREFIX")"
if [ "$PREFIX" = "/" ]; then
    echo "uninstall.sh: refusing to uninstall from /" >&2
    exit 2
fi

log() { printf '\033[1m==> %s\033[0m\n' "$1"; }
warn() { printf '\033[33mwarning: %s\033[0m\n' "$1" >&2; }

DAEMON_BIN="$PREFIX/libexec/khat/khatd"
CLI_BIN="$PREFIX/bin/khat"
GUI_BIN="$PREFIX/bin/khat-settings"
UNIT_FILE="$PREFIX/share/systemd/user/khat.service"

unescape_systemd_token() {
    local raw="$1"
    local out=""
    local len="${#raw}"
    local i=0 ch next hex
    while [ "$i" -lt "$len" ]; do
        ch="${raw:$i:1}"
        if [ "$ch" = "\\" ] && [ $((i + 1)) -lt "$len" ]; then
            i=$((i + 1))
            next="${raw:$i:1}"
            case "$next" in
                n) out+=$'\n' ;;
                t) out+=$'\t' ;;
                r) out+=$'\r' ;;
                s) out+=" " ;;
                x)
                    if [ $((i + 2)) -lt "$len" ]; then
                        hex="${raw:$((i + 1)):2}"
                        if printf '%s' "$hex" | grep -Eq '^[0-9A-Fa-f]{2}$'; then
                            out+="$(printf "\\x$hex")"
                            i=$((i + 2))
                        else
                            out+="\\$next"
                        fi
                    else
                        out+="\\$next"
                    fi
                    ;;
                *) out+="$next" ;;
            esac
        elif [ "$ch" = "%" ] && [ $((i + 1)) -lt "$len" ] && [ "${raw:$((i + 1)):1}" = "%" ]; then
            out+="%"
            i=$((i + 1))
        elif [ "$ch" = "$" ] && [ $((i + 1)) -lt "$len" ] && [ "${raw:$((i + 1)):1}" = "$" ]; then
            out+="$"
            i=$((i + 1))
        else
            out+="$ch"
        fi
        i=$((i + 1))
    done
    printf '%s' "$out"
}

parse_exec_start_path() {
    local val="$1"
    local raw=""
    val="${val#"${val%%[![:space:]]*}"}"
    val="${val%"${val##*[![:space:]]}"}"
    [ -n "$val" ] || return 0
    if [[ "$val" == "{"* && "$val" == *"path="* ]]; then
        raw="${val#*path=}"
        if [[ "$raw" == *" ;"* ]]; then
            raw="${raw%% ;*}"
        else
            raw="${raw%%\}*}"
        fi
        raw="${raw#"${raw%%[![:space:]]*}"}"
        raw="${raw%"${raw##*[![:space:]]}"}"
        unescape_systemd_token "$raw"
        return 0
    fi
    while [ -n "$val" ]; do
        case "${val:0:1}" in
            -|@|!|+|:) val="${val:1}" ;;
            *) break ;;
        esac
    done
    if [[ "$val" == '"'* ]]; then
        val="${val:1}"
        local i=0 len="${#val}" ch
        while [ "$i" -lt "$len" ]; do
            ch="${val:$i:1}"
            if [ "$ch" = "\\" ] && [ $((i + 1)) -lt "$len" ]; then
                raw+="\\${val:$((i + 1)):1}"
                i=$((i + 2))
                continue
            fi
            if [ "$ch" = '"' ]; then
                break
            fi
            raw+="$ch"
            i=$((i + 1))
        done
    else
        raw="${val%%[[:space:]]*}"
    fi
    unescape_systemd_token "$raw"
}

# A drop-in can replace ExecStart without changing FragmentPath.
unit_is_owned() {
    local exec_start="$1" daemon_bin="$2" cli_bin="$3"
    local exec_path canon_exec
    exec_path="$(parse_exec_start_path "$exec_start")"
    [[ "$exec_path" == /* ]] || return 1
    canon_exec="$(readlink -m -- "$exec_path")"
    if [ "$canon_exec" = "$(readlink -m -- "$daemon_bin")" ]; then
        return 0
    fi
    # Pre-modular installations used khat --background --foreground.
    [ "$canon_exec" = "$(readlink -m -- "$cli_bin")" ] &&
        [[ "$exec_start" =~ [[:space:]]--background([[:space:]]|$) ]]
}

# ---------------------------------------------------------------------------
# 1. Stop and disable only the service/processes owned by $PREFIX.
# ---------------------------------------------------------------------------
if command -v systemctl >/dev/null 2>&1; then
    show_out="$(systemctl --user show -p LoadState -p FragmentPath -p ExecStart khat.service 2>/dev/null || true)"
    load_state=""
    frag=""
    exec_start=""
    while IFS= read -r line; do
        case "$line" in
            LoadState=*) load_state="${line#LoadState=}" ;;
            FragmentPath=*) frag="${line#FragmentPath=}" ;;
            ExecStart=*) exec_start="${line#ExecStart=}" ;;
        esac
    done <<< "$show_out"
    if [ "$load_state" = "loaded" ]; then
        if unit_is_owned "$exec_start" "$DAEMON_BIN" "$CLI_BIN"; then
            if systemctl --user disable --now khat.service >/dev/null 2>&1; then
                log "Disabled and stopped the khat systemd user service"
            fi
        else
            if [ -n "$frag" ] && [ "$(readlink -m -- "$frag")" = "$(readlink -m -- "$UNIT_FILE")" ]; then
                warn "Refusing to modify $UNIT_FILE because its effective ExecStart does not match this installation. Check systemctl --user cat khat.service."
                exit 1
            fi
            warn "Existing khat.service belongs to another installation (${frag:-$exec_start}); leaving it untouched."
        fi
    fi
fi

matching_owned_pids() {
    local target_exe="$1"
    local require_bg="${2:-0}"
    local my_uid
    my_uid="$(id -u)"
    local proc exe uid
    for proc in /proc/[0-9]*; do
        [ -r "$proc/status" ] || continue
        uid="$(awk '/^Uid:/{print $2}' "$proc/status" 2>/dev/null || true)"
        [ "$uid" = "$my_uid" ] || continue
        exe="$(readlink "$proc/exe" 2>/dev/null || true)"
        exe="${exe% (deleted)}"
        [ "$exe" = "$target_exe" ] || continue
        if [ "$require_bg" = 1 ]; then
            tr '\000' '\n' < "$proc/cmdline" 2>/dev/null | grep -Fxq -- --background || continue
        fi
        basename "$proc"
    done
}

pids=()
for p in $(matching_owned_pids "$DAEMON_BIN" 0); do pids+=("$p"); done
for p in $(matching_owned_pids "$CLI_BIN" 1); do pids+=("$p"); done
for p in $(matching_owned_pids "$GUI_BIN" 0); do pids+=("$p"); done

if [ "${#pids[@]}" -gt 0 ]; then
    for p in "${pids[@]}"; do
        kill -TERM "$p" 2>/dev/null || true
    done
    for _ in $(seq 1 50); do
        alive=0
        for p in "${pids[@]}"; do
            if kill -0 "$p" 2>/dev/null; then alive=1; break; fi
        done
        [ "$alive" = 0 ] && break
        sleep 0.1
    done
    for p in "${pids[@]}"; do
        if kill -0 "$p" 2>/dev/null; then
            warn "Process $p did not exit within 5 seconds; remove stale runtime files under \$XDG_RUNTIME_DIR/khat/ manually."
        fi
    done
fi

# ---------------------------------------------------------------------------
# 2. Remove installed binaries, metadata, unit, desktop entry, man page, icons.
#    Never touch $PREFIX/share/khat/state.db unless --purge is given.
# ---------------------------------------------------------------------------
SIZES="16 22 24 32 48 64 128 256 512"
log "Removing files under $PREFIX"
rm -fv "$DAEMON_BIN" "$CLI_BIN" "$GUI_BIN"
rm -fv "$PREFIX/share/applications/khat.desktop"
rm -fv "$PREFIX/share/applications/khat-priority.desktop"
rm -fv "$UNIT_FILE"
rm -fv "$PREFIX/share/man/man1/khat.1"
rm -fv "$PREFIX/share/khat-meta/profile"
for size in $SIZES; do
    rm -fv "$PREFIX/share/icons/hicolor/${size}x${size}/apps/khat.png"
done
rmdir --ignore-fail-on-non-empty "$PREFIX/libexec/khat" "$PREFIX/share/khat-meta" 2>/dev/null || true

if command -v update-desktop-database >/dev/null 2>&1 \
    && [ -d "$PREFIX/share/applications" ]; then
    update-desktop-database "$PREFIX/share/applications" 2>/dev/null || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1 \
    && [ -d "$PREFIX/share/icons/hicolor" ]; then
    gtk-update-icon-cache -qtf "$PREFIX/share/icons/hicolor" 2>/dev/null || true
fi
if command -v mandb >/dev/null 2>&1; then
    mandb -q 2>/dev/null || true
fi
if command -v systemctl >/dev/null 2>&1; then
    systemctl --user daemon-reload >/dev/null 2>&1 || true
fi

# ---------------------------------------------------------------------------
# 3. User data handling.
# ---------------------------------------------------------------------------
CONFIG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/khat"
DATA_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/khat"

if [ "$PURGE" = 1 ]; then
    log "Purging configuration and state"
    rm -rf "$CONFIG_DIR" "$DATA_DIR"
    echo
    log "khat removed completely."
    cat <<PURGE

Also revoke the Google grant so the stored refresh token becomes useless:
    https://myaccount.google.com/permissions
(OAuth tokens live in the desktop Secret Service keyring, not in these directories.)
PURGE
else
    echo
    log "khat removed."
    cat <<KEPT

User data was kept (configuration: $CONFIG_DIR, state: $DATA_DIR).
Reinstalling restores your accounts as they were.
To erase everything:  ./uninstall.sh --purge
KEPT
fi
