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
PREFIX="$(readlink -m "$PREFIX")"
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

# ---------------------------------------------------------------------------
# 1. Stop and disable only the service/processes owned by $PREFIX.
# ---------------------------------------------------------------------------
if command -v systemctl >/dev/null 2>&1; then
    frag="$(systemctl --user show -p FragmentPath --value khat.service 2>/dev/null || true)"
    exec_start="$(systemctl --user show -p ExecStart --value khat.service 2>/dev/null || true)"
    if [ "$frag" = "$UNIT_FILE" ] \
        || printf '%s' "$exec_start" | grep -Fq "$DAEMON_BIN" \
        || printf '%s' "$exec_start" | grep -Fq "$CLI_BIN"; then
        if systemctl --user disable --now khat.service >/dev/null 2>&1; then
            log "Disabled and stopped the khat systemd user service"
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
