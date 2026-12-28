#!/usr/bin/env bash
# install.sh — build and install khat for the current user (no sudo required).
#
# Two ways to use it:
#
#   from a checkout or extracted source tree:
#       ./install.sh [--cli|--gui|--both]
#
#   without the repository, straight from the network:
#       curl -fsSL https://kodejeet.github.io/khat/install | bash
#   (downloads the latest stable release, builds, and installs)
#
# Options:
#   --cli              install CLI only (khat + khatd; no QtGui/QtWidgets required)
#   --gui              install GUI only (khat-settings + khatd)
#   --both             install both CLI and GUI (default for fresh non-interactive)
#   --prefix=DIR       install prefix, default: $HOME/.local
#   --no-systemd       install but do not enable/start the systemd user unit
#   --version=REF      release tag or branch to download when run through curl
#                      (default: latest published release; env: KHAT_VERSION)
#   --non-interactive  do not prompt for a profile menu
#
# Environment variables:
#   KHAT_PROFILE       cli, gui, or both (same as --cli/--gui/--both)
#   KHAT_VERSION       release tag or branch to download (same as --version=REF)
#
# Installed layout (per user):
#   $PREFIX/libexec/khat/khatd                               (always)
#   $PREFIX/bin/khat                                         (cli, both)
#   $PREFIX/share/man/man1/khat.1                            (cli, both)
#   $PREFIX/bin/khat-settings                                (gui, both)
#   $PREFIX/share/applications/khat.desktop                  (full or NoDisplay=true)
#   $PREFIX/share/applications/khat-priority.desktop         (NoDisplay=true)
#   $PREFIX/share/systemd/user/khat.service                  (always)
#   $PREFIX/share/icons/hicolor/<size>x<size>/apps/khat.png  (always)
#   $PREFIX/share/khat-meta/profile                          (always, separate from state.db)

set -euo pipefail

REPO_URL="https://github.com/kodejeet/khat"
PREFIX="$HOME/.local"
ENABLE_SYSTEMD=1
SOURCE_REF="${KHAT_VERSION:-}"
PROFILE_ARG=""
NON_INTERACTIVE=0

usage() {
    cat <<USAGE
Usage: install.sh [--cli|--gui|--both] [--prefix=DIR] [--no-systemd] [--version=REF] [--non-interactive]

Builds khat from the current source checkout (or downloads a release first
when run through curl) and installs it for the current user.

  --cli              install CLI only (no QtGui/QtWidgets required)
  --gui              install GUI only
  --both             install both CLI and GUI (default)
  --prefix=DIR       install prefix, default: \$HOME/.local
  --no-systemd       install but do not enable or start khat.service
  --version=REF      release tag or branch to download (env: KHAT_VERSION)
  --non-interactive  skip the interactive profile menu
USAGE
}

set_profile_arg() {
    local requested="$1"
    if [ -n "$PROFILE_ARG" ] && [ "$PROFILE_ARG" != "$requested" ]; then
        echo "install.sh: conflicting profile flags (--$PROFILE_ARG vs --$requested)" >&2
        exit 2
    fi
    PROFILE_ARG="$requested"
}

for arg in "$@"; do
    case "$arg" in
        --cli) set_profile_arg "cli" ;;
        --gui) set_profile_arg "gui" ;;
        --both) set_profile_arg "both" ;;
        --prefix=*) PREFIX="${arg#--prefix=}" ;;
        --no-systemd) ENABLE_SYSTEMD=0 ;;
        --version=*) SOURCE_REF="${arg#--version=}" ;;
        --non-interactive) NON_INTERACTIVE=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "install.sh: unknown option '$arg' (see --help)" >&2; exit 2 ;;
    esac
done
set --

if [ -n "${KHAT_PROFILE:-}" ]; then
    case "$KHAT_PROFILE" in
        cli|gui|both) set_profile_arg "$KHAT_PROFILE" ;;
        *) echo "install.sh: invalid KHAT_PROFILE '$KHAT_PROFILE' (expected cli, gui, or both)" >&2; exit 2 ;;
    esac
fi

if [ -z "$PREFIX" ]; then
    echo "install.sh: install prefix cannot be empty" >&2
    exit 2
fi
PREFIX="$(readlink -m -- "$PREFIX")"
if [ "$PREFIX" = "/" ]; then
    echo "install.sh: refusing to install into /; use a per-user prefix" >&2
    exit 2
fi

log() { printf '\033[1m==> %s\033[0m\n' "$1"; }
warn() { printf '\033[33mwarning: %s\033[0m\n' "$1" >&2; }

ICON_SIZES="16 22 24 32 48 64 128 256 512"
MANAGED_FILES=(
    "libexec/khat/khatd"
    "bin/khat"
    "bin/khat-settings"
    "share/applications/khat.desktop"
    "share/applications/khat-priority.desktop"
    "share/systemd/user/khat.service"
    "share/man/man1/khat.1"
    "share/khat-meta/profile"
)
for size in $ICON_SIZES; do
    MANAGED_FILES+=("share/icons/hicolor/${size}x${size}/apps/khat.png")
done

TMPDIR_INSTALL=""
STAGE_BASE=""
BACKUP_DIR=""
ROLLBACK_ARMED=0
IN_ROLLBACK=0
FILES_MODIFIED=0
STOPPED_PREV_SERVICE=0
TMP_IN_FLIGHT=""
OLD_WAS_INSTALLED=0
PREV_SYSTEMD_OWNED=0
FOREIGN_SYSTEMD_UNIT=0
PREV_SYSTEMD_ENABLED=0
PREV_SYSTEMD_ACTIVE=0

valid_git_ref() {
    local ref="$1"
    [ -n "$ref" ] || return 1
    case "$ref" in
        *..*|*//*) return 1 ;;
    esac
    printf '%s' "$ref" | grep -Eq '^[A-Za-z0-9._-]+(/[A-Za-z0-9._-]+)*$'
}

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
    # Trim leading whitespace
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

restore_backup() {
    if [ "$ROLLBACK_ARMED" != 1 ] || [ "$IN_ROLLBACK" = 1 ]; then
        return
    fi
    trap '' INT TERM
    IN_ROLLBACK=1
    ROLLBACK_ARMED=0
    if [ -n "$TMP_IN_FLIGHT" ]; then
        rm -f -- "$TMP_IN_FLIGHT" 2>/dev/null || true
    fi
    if [ "$FILES_MODIFIED" = 1 ]; then
        warn "Installation failed or was interrupted; restoring previous files under $PREFIX"
        local rel dst bkp
        for rel in "${MANAGED_FILES[@]}"; do
            dst="$PREFIX/$rel"
            bkp="$BACKUP_DIR/$rel"
            if [ -f "$bkp" ] || [ -L "$bkp" ]; then
                mkdir -p -- "$(dirname -- "$dst")" 2>/dev/null || true
                cp -a -- "$bkp" "$dst" 2>/dev/null || true
            else
                rm -f -- "$dst" 2>/dev/null || true
            fi
        done
        rmdir --ignore-fail-on-non-empty "$PREFIX/libexec/khat" "$PREFIX/share/khat-meta" 2>/dev/null || true
    else
        warn "Installation failed or was interrupted before replacing files."
    fi
    if [ "$STOPPED_PREV_SERVICE" = 1 ] && [ "$ENABLE_SYSTEMD" = 1 ] \
        && command -v systemctl >/dev/null 2>&1; then
        systemctl --user daemon-reload >/dev/null 2>&1 || true
        if ! systemctl --user start khat.service >/dev/null 2>&1; then
            warn "Could not restart previous khat.service during rollback."
        fi
    fi
}

cleanup() {
    local status=$?
    if [ "$status" -ne 0 ] && [ "$ROLLBACK_ARMED" = 1 ]; then
        restore_backup
    fi
    if [ -n "$STAGE_BASE" ]; then
        rm -rf -- "$STAGE_BASE" 2>/dev/null || true
    fi
    if [ -n "$BACKUP_DIR" ]; then
        rm -rf -- "$BACKUP_DIR" 2>/dev/null || true
    fi
    if [ -n "$TMPDIR_INSTALL" ]; then
        rm -rf -- "$TMPDIR_INSTALL" 2>/dev/null || true
    fi
    exit "$status"
}
on_sigint() {
    trap '' INT TERM
    restore_backup
    exit 130
}
on_sigterm() {
    trap '' INT TERM
    restore_backup
    exit 143
}
trap cleanup EXIT
trap on_sigint INT
trap on_sigterm TERM

# ---------------------------------------------------------------------------
# 1. Determine installation profile (flag -> existing metadata -> menu -> both).
# ---------------------------------------------------------------------------
META_PROFILE_FILE="$PREFIX/share/khat-meta/profile"
EXISTING_PROFILE=""
if [ -f "$META_PROFILE_FILE" ]; then
    raw_prev="$(head -n 1 "$META_PROFILE_FILE" | tr -d '[:space:]')"
    case "$raw_prev" in
        cli|gui|both) EXISTING_PROFILE="$raw_prev" ;;
    esac
fi

PROFILE=""
if [ -n "$PROFILE_ARG" ]; then
    PROFILE="$PROFILE_ARG"
elif [ -n "$EXISTING_PROFILE" ]; then
    PROFILE="$EXISTING_PROFILE"
    log "Preserving existing installation profile: $PROFILE"
elif [ "$NON_INTERACTIVE" = 0 ] && [ -t 1 ] && ( : >/dev/tty && : </dev/tty ) 2>/dev/null; then
    printf '\nChoose your Khat installation\n\n' > /dev/tty
    printf '  [1] CLI only    Lightweight command-line interface\n' > /dev/tty
    printf '  [2] GUI only    Native graphical interface\n' > /dev/tty
    printf '  [3] Both        Command-line and graphical interfaces (default)\n\n' > /dev/tty
    attempts=0
    while [ "$attempts" -lt 3 ]; do
        printf 'Select [1-3] (default 3): ' > /dev/tty
        choice=""
        if ! IFS= read -r choice < /dev/tty; then
            choice="3"
        fi
        choice="$(printf '%s' "$choice" | tr -d '[:space:]')"
        case "$choice" in
            1|cli|CLI) PROFILE="cli"; break ;;
            2|gui|GUI) PROFILE="gui"; break ;;
            ""|3|both|BOTH) PROFILE="both"; break ;;
            *)
                printf 'Please enter 1, 2, or 3.\n' > /dev/tty
                attempts=$((attempts + 1))
                ;;
        esac
    done
    if [ -z "$PROFILE" ]; then
        echo "install.sh: invalid selection." >&2
        exit 2
    fi
else
    PROFILE="both"
fi

# ---------------------------------------------------------------------------
# 2. Get the source: use the checkout the script lives in, or download it.
# ---------------------------------------------------------------------------
SOURCE_DIR=""
if [ -n "${BASH_SOURCE[0]:-}" ] && [ -f "${BASH_SOURCE[0]}" ]; then
    candidate="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
    if grep -q "project(khat" "$candidate/CMakeLists.txt" 2>/dev/null; then
        SOURCE_DIR="$candidate"
        log "Using source at $SOURCE_DIR"
    fi
fi

if [ -z "$SOURCE_DIR" ]; then
    for tool in curl tar; do
        if ! command -v "$tool" >/dev/null 2>&1; then
            echo "error: '$tool' is required but not installed." >&2
            exit 1
        fi
    done

    TMPDIR_INSTALL="$(mktemp -d "${TMPDIR:-/tmp}/khat-install.XXXXXX")"
    mkdir -p "$TMPDIR_INSTALL/src"

    if [ -z "$SOURCE_REF" ]; then
        effective_url=""
        if effective_url="$(curl --proto '=https' --tlsv1.2 -fsSLI -o /dev/null \
                -A "khat-install/2" -w '%{url_effective}' \
                "$REPO_URL/releases/latest" 2>/dev/null)"; then
            candidate_ref="${effective_url##*/}"
            if [ -n "$candidate_ref" ] && [ "$candidate_ref" != "latest" ] \
                && valid_git_ref "$candidate_ref"; then
                SOURCE_REF="$candidate_ref"
            fi
        fi
        if [ -z "$SOURCE_REF" ]; then
            echo "error: could not determine the latest khat release." >&2
            echo "Set KHAT_VERSION=v0.1.32 (or another tag/branch) and try again." >&2
            exit 1
        fi
    fi

    if ! valid_git_ref "$SOURCE_REF"; then
        echo "error: invalid version '$SOURCE_REF'." >&2
        exit 2
    fi

    log "Downloading khat $SOURCE_REF from $REPO_URL"
    archive="$TMPDIR_INSTALL/source.tar.gz"
    if ! curl --proto '=https' --tlsv1.2 -fsSL -A "khat-install/2" \
            "$REPO_URL/archive/refs/tags/$SOURCE_REF.tar.gz" \
            -o "$archive" 2>/dev/null; then
        if ! curl --proto '=https' --tlsv1.2 -fsSL -A "khat-install/2" \
                "$REPO_URL/archive/refs/heads/$SOURCE_REF.tar.gz" \
                -o "$archive"; then
            echo "error: could not download tag or branch '$SOURCE_REF'." >&2
            exit 1
        fi
    fi
    tar -xzf "$archive" -C "$TMPDIR_INSTALL/src" --strip-components=1
    if ! grep -q "project(khat" "$TMPDIR_INSTALL/src/CMakeLists.txt" 2>/dev/null; then
        echo "error: downloaded archive does not look like a khat source tree." >&2
        exit 1
    fi
    SOURCE_DIR="$TMPDIR_INSTALL/src"
    log "Source extracted to $SOURCE_DIR"
fi

IS_MODULAR=0
if grep -q "KHAT_BUILD_CLI" "$SOURCE_DIR/CMakeLists.txt" 2>/dev/null; then
    IS_MODULAR=1
elif [ -n "$PROFILE_ARG" ] && [ "$PROFILE_ARG" != "both" ]; then
    warn "This release predates modular frontends; building full legacy khat + khat-settings."
fi

HAS_BUILTIN_CLIENT=0
if grep -q "builtInOAuthClientConfig" "$SOURCE_DIR/src/config/OAuthClientConfig.cpp" 2>/dev/null \
    && grep -q "builtInOAuthClientConfig" "$SOURCE_DIR/src/auth/OAuthManager.cpp" 2>/dev/null; then
    HAS_BUILTIN_CLIENT=1
fi

# ---------------------------------------------------------------------------
# 3. Check build prerequisites.
# ---------------------------------------------------------------------------
if ! command -v cmake >/dev/null 2>&1; then
    echo "error: 'cmake' is required but not installed." >&2
    exit 1
fi
if ! command -v g++ >/dev/null 2>&1 && ! command -v clang++ >/dev/null 2>&1; then
    echo "error: a C++20 compiler is required (g++ or clang++)." >&2
    exit 1
fi

JOBS="${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc 2>/dev/null || echo 2)}"
if [ -z "${CMAKE_BUILD_PARALLEL_LEVEL:-}" ] && [ "$JOBS" -gt 4 ]; then
    JOBS=4
fi

# ---------------------------------------------------------------------------
# 4. Configure, build, and stage BEFORE touching any live file in $PREFIX.
# ---------------------------------------------------------------------------
CMAKE_ARGS=(
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_PREFIX="$PREFIX"
    -DBUILD_TESTING=OFF
)
if [ "$IS_MODULAR" = 1 ]; then
    case "$PROFILE" in
        cli) CMAKE_ARGS+=(-DKHAT_BUILD_CLI=ON -DKHAT_BUILD_GUI=OFF) ;;
        gui) CMAKE_ARGS+=(-DKHAT_BUILD_CLI=OFF -DKHAT_BUILD_GUI=ON) ;;
        both) CMAKE_ARGS+=(-DKHAT_BUILD_CLI=ON -DKHAT_BUILD_GUI=ON) ;;
    esac
fi

if [ -n "$TMPDIR_INSTALL" ]; then
    BUILD_DIR="$TMPDIR_INSTALL/build"
else
    BUILD_DIR="$SOURCE_DIR/build-release-${PROFILE}"
fi

log "Configuring khat (profile: $PROFILE, prefix: $PREFIX, jobs: $JOBS)"
if ! cmake -S "$SOURCE_DIR" -B "$BUILD_DIR" "${CMAKE_ARGS[@]}"; then
    warn "CMake configuration failed. On Ubuntu this usually means the toolchain or Qt 6 is missing:"
    warn "    sudo apt install build-essential cmake qt6-base-dev"
    warn "(Qt 6.5 or newer is required; older LTS releases ship Qt 6.4, see docs/installation.md)"
    exit 1
fi

log "Building khat ($PROFILE)"
cmake --build "$BUILD_DIR" --parallel "$JOBS"

# Create staging and backup directories on the same parent filesystem as $PREFIX.
PREFIX_PARENT="$(dirname "$PREFIX")"
mkdir -p "$PREFIX_PARENT"
STAGE_BASE="$(mktemp -d "$PREFIX_PARENT/.khat-stage.XXXXXX")"
BACKUP_DIR="$(mktemp -d "$PREFIX_PARENT/.khat-backup.XXXXXX")"
DESTDIR="$STAGE_BASE" cmake --install "$BUILD_DIR" --strip >/dev/null
STAGED_PREFIX="$STAGE_BASE$PREFIX"

if [ ! -d "$STAGED_PREFIX" ]; then
    echo "error: staged install tree not found at $STAGED_PREFIX" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
# 5. Inspect existing installation ownership and back up managed files.
# ---------------------------------------------------------------------------
for rel in "${MANAGED_FILES[@]}"; do
    dst="$PREFIX/$rel"
    if [ -e "$dst" ] || [ -L "$dst" ]; then
        case "$rel" in
            libexec/khat/khatd|bin/khat|bin/khat-settings|share/systemd/user/khat.service|share/khat-meta/profile)
                OLD_WAS_INSTALLED=1
                ;;
        esac
        mkdir -p "$BACKUP_DIR/$(dirname "$rel")"
        cp -a "$dst" "$BACKUP_DIR/$rel"
    fi
done

DAEMON_BIN="$PREFIX/libexec/khat/khatd"
CLI_BIN="$PREFIX/bin/khat"
GUI_BIN="$PREFIX/bin/khat-settings"
UNIT_FILE="$PREFIX/share/systemd/user/khat.service"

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
            PREV_SYSTEMD_OWNED=1
            if systemctl --user is-enabled khat.service >/dev/null 2>&1; then
                PREV_SYSTEMD_ENABLED=1
            fi
            if systemctl --user is-active khat.service >/dev/null 2>&1; then
                PREV_SYSTEMD_ACTIVE=1
            fi
        else
            FOREIGN_SYSTEMD_UNIT=1
            if [ -n "$frag" ] && [ "$(readlink -m -- "$frag")" = "$(readlink -m -- "$UNIT_FILE")" ]; then
                warn "Refusing to modify $UNIT_FILE because its effective ExecStart does not match this installation. Check systemctl --user cat khat.service."
                exit 1
            fi
            warn "Existing khat.service belongs to another installation (${frag:-$exec_start}); it will not be modified."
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

stop_owned_processes() {
    if [ "$PREV_SYSTEMD_OWNED" = 1 ] && [ "$PREV_SYSTEMD_ACTIVE" = 1 ]; then
        # Mark before invoking stop so an INT/TERM arriving mid-stop still
        # restarts the previous unit during rollback (start is idempotent).
        STOPPED_PREV_SERVICE=1
        if ! systemctl --user stop khat.service >/dev/null 2>&1; then
            warn "Could not stop existing khat.service cleanly; continuing with owned process shutdown."
        fi
    fi
    local pids=()
    local p
    for p in $(matching_owned_pids "$DAEMON_BIN" 0); do pids+=("$p"); done
    for p in $(matching_owned_pids "$CLI_BIN" 1); do pids+=("$p"); done
    for p in $(matching_owned_pids "$GUI_BIN" 0); do pids+=("$p"); done
    if [ "${#pids[@]}" -eq 0 ]; then
        return
    fi
    for p in "${pids[@]}"; do
        kill -TERM "$p" 2>/dev/null || true
    done
    local i alive
    for i in $(seq 1 30); do
        alive=0
        for p in "${pids[@]}"; do
            if kill -0 "$p" 2>/dev/null; then alive=1; break; fi
        done
        [ "$alive" = 0 ] && break
        sleep 0.1
    done
    for p in "${pids[@]}"; do
        if kill -0 "$p" 2>/dev/null; then
            kill -KILL "$p" 2>/dev/null || true
        fi
    done
}

# ---------------------------------------------------------------------------
# 6. Atomically commit staged files and remove obsolete profile binaries.
#    User data ($PREFIX/share/khat/state.db) is NEVER touched.
# ---------------------------------------------------------------------------
log "Installing khat ($PROFILE) into $PREFIX"
ROLLBACK_ARMED=1
stop_owned_processes

FILES_MODIFIED=1
mkdir -p -- "$PREFIX"

for rel in "${MANAGED_FILES[@]}"; do
    src="$STAGED_PREFIX/$rel"
    dst="$PREFIX/$rel"
    if [ -e "$src" ] || [ -L "$src" ]; then
        mkdir -p -- "$(dirname -- "$dst")"
        tmp_dst="$(dirname -- "$dst")/.khat-new.$$.$(basename -- "$dst")"
        TMP_IN_FLIGHT="$tmp_dst"
        cp -a -- "$src" "$tmp_dst"
        mv -f -- "$tmp_dst" "$dst"
        TMP_IN_FLIGHT=""
    fi
done

if [ "$IS_MODULAR" = 1 ]; then
    case "$PROFILE" in
        cli)
            rm -f -- "$PREFIX/bin/khat-settings"
            ;;
        gui)
            rm -f -- "$PREFIX/bin/khat" "$PREFIX/share/man/man1/khat.1"
            ;;
    esac
    mkdir -p -- "$PREFIX/share/khat-meta"
    tmp_meta="$PREFIX/share/khat-meta/.profile.new.$$"
    printf '%s\n' "$PROFILE" > "$tmp_meta"
    mv -f -- "$tmp_meta" "$META_PROFILE_FILE"
else
    # Downgrading to a pre-modular release: remove modular-only daemon binary
    # and profile metadata so later upgrades do not mistake this for modular.
    rm -f -- "$PREFIX/libexec/khat/khatd" "$META_PROFILE_FILE"
    rmdir --ignore-fail-on-non-empty "$PREFIX/libexec/khat" "$PREFIX/share/khat-meta" 2>/dev/null || true
fi

# ---------------------------------------------------------------------------
# 7. Refresh desktop integration (best effort).
# ---------------------------------------------------------------------------
if command -v update-desktop-database >/dev/null 2>&1 \
    && [ -d "$PREFIX/share/applications" ]; then
    update-desktop-database "$PREFIX/share/applications" 2>/dev/null || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1 \
    && [ -d "$PREFIX/share/icons/hicolor" ]; then
    gtk-update-icon-cache -qtf "$PREFIX/share/icons/hicolor" 2>/dev/null || true
fi
if [ -d "$PREFIX/share/man/man1" ] && command -v mandb >/dev/null 2>&1; then
    mandb -q 2>/dev/null || true
fi

# ---------------------------------------------------------------------------
# 8. Configure/restart systemd user service, preserving prior enable state.
# ---------------------------------------------------------------------------
if [ "$FOREIGN_SYSTEMD_UNIT" = 1 ]; then
    ROLLBACK_ARMED=0
    warn "Skipped systemd user service changes because khat.service belongs to another installation."
elif [ "$ENABLE_SYSTEMD" = 1 ] && command -v systemctl >/dev/null 2>&1 \
    && [ -f "$UNIT_FILE" ]; then
    if systemctl --user daemon-reload >/dev/null 2>&1; then
        if [ "$OLD_WAS_INSTALLED" = 0 ] && [ "$PREV_SYSTEMD_OWNED" = 0 ]; then
            ROLLBACK_ARMED=0
            if systemctl --user enable --now khat.service >/dev/null 2>&1; then
                log "Enabled and started the khat systemd user service"
            else
                warn "Systemd user service could not be enabled (headless session?)."
            fi
        else
            if [ "$PREV_SYSTEMD_ENABLED" = 1 ]; then
                systemctl --user enable khat.service >/dev/null 2>&1 || true
            fi
            if [ "$PREV_SYSTEMD_ACTIVE" = 1 ] || [ "$PREV_SYSTEMD_ENABLED" = 1 ]; then
                if systemctl --user restart khat.service >/dev/null 2>&1; then
                    ROLLBACK_ARMED=0
                    STOPPED_PREV_SERVICE=0
                    log "Restarted the khat systemd user service (autostart state preserved)"
                else
                    warn "Failed to restart khat.service."
                    restore_backup
                    exit 1
                fi
            else
                ROLLBACK_ARMED=0
                log "Preserved disabled login autostart state for khat.service"
            fi
        fi
    else
        if [ "$STOPPED_PREV_SERVICE" = 1 ]; then
            warn "Systemd user manager unavailable during restart."
            restore_backup
            exit 1
        fi
        ROLLBACK_ARMED=0
        warn "Systemd user manager unavailable; start khatd manually with: $DAEMON_BIN"
    fi
else
    ROLLBACK_ARMED=0
fi

# ---------------------------------------------------------------------------
# 9. Next steps tailored to the selected profile.
# ---------------------------------------------------------------------------
echo
if [ "$IS_MODULAR" = 0 ]; then
    log "khat (legacy) is installed."
else
    log "khat ($PROFILE) is installed."
fi
if [ "$HAS_BUILTIN_CLIENT" = 0 ]; then
    cat <<OAUTH_NOTE

Note: This release does not include the built-in Desktop OAuth client yet.
Save your Google Cloud Desktop OAuth client JSON to ~/.config/khat/oauth-client.json
(guide: https://github.com/kodejeet/khat/blob/main/docs/google-oauth-setup.md).
OAUTH_NOTE
fi

if [ "$IS_MODULAR" = 0 ]; then
    cat <<NEXT

Next steps (legacy release):
  $CLI_BIN --settings    Open Settings and connect your Gmail account
  $CLI_BIN --check-now   Check enabled accounts immediately
  $CLI_BIN --exit        Stop the background notifier
  $CLI_BIN --help        See all legacy flags
NEXT
else
    case "$PROFILE" in
        cli)
            cat <<NEXT

Next steps (CLI only):
  $CLI_BIN account add         Connect a Gmail account in your browser
  $CLI_BIN status              Check daemon, sync, and account status
  $CLI_BIN help                See all commands (or: man khat)
NEXT
            ;;
        gui)
            cat <<NEXT

Next steps (GUI only):
  $GUI_BIN                     Open Settings (or launch "khat" from Applications)
  Connect your Gmail account under Accounts -> Add Account
  Manage background mode, login autostart, pause/resume, and quit under System.
NEXT
            ;;
        both)
            cat <<NEXT

Next steps (CLI & GUI):
  $GUI_BIN                     Open Settings (or run: $CLI_BIN --settings)
  $CLI_BIN account add         Connect a Gmail account from the terminal
  $CLI_BIN status              Check daemon, sync, and account status
  $CLI_BIN help                See all commands (or: man khat)
NEXT
            ;;
    esac
fi
