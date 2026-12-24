#!/usr/bin/env bash
# install.sh — build and install khat for the current user (no sudo required).
#
# Two ways to use it:
#
#   from a checkout or extracted source tree:
#       ./install.sh
#
#   without the repository, straight from the network:
#       curl -fsSL https://kodejeet.github.io/khat/install | bash
#   (the script downloads the latest stable release, builds, and installs)
#
# Options:
#   --prefix=DIR    install prefix, default: $HOME/.local
#   --no-systemd    install but do not enable the systemd user unit
#   --version=REF   release tag or branch to download when run through curl
#                   (default: latest published release; env: KHAT_VERSION)
#
# What gets installed (per user):
#   $PREFIX/bin/khat
#   $PREFIX/bin/khat-settings
#   $PREFIX/share/applications/khat.desktop
#   $PREFIX/share/systemd/user/khat.service
#   $PREFIX/share/icons/hicolor/<size>x<size>/apps/khat.png

set -euo pipefail

REPO_URL="https://github.com/kodejeet/khat"
PREFIX="$HOME/.local"
ENABLE_SYSTEMD=1
SOURCE_REF="${KHAT_VERSION:-}"

usage() {
    cat <<USAGE
Usage: install.sh [--prefix=DIR] [--no-systemd] [--version=REF]

Builds khat from the current source checkout (or downloads a release first
when run through curl) and installs it for the current user.

  --prefix=DIR    install prefix, default: \$HOME/.local
  --no-systemd    install but do not enable the systemd user unit
  --version=REF   release tag or branch to download (default: latest release;
                  environment variable: KHAT_VERSION)
USAGE
}

for arg in "$@"; do
    case "$arg" in
        --prefix=*) PREFIX="${arg#--prefix=}" ;;
        --no-systemd) ENABLE_SYSTEMD=0 ;;
        --version=*) SOURCE_REF="${arg#--version=}" ;;
        -h|--help) usage; exit 0 ;;
        *) echo "install.sh: unknown option '$arg' (see --help)"; exit 2 ;;
    esac
done
set --    # clear the argument list; every option was consumed above

if [ -z "$PREFIX" ]; then
    echo "install.sh: install prefix cannot be empty" >&2
    exit 2
fi
PREFIX="$(readlink -m "$PREFIX")"
if [ "$PREFIX" = "/" ]; then
    echo "install.sh: refusing to install into /; use a per-user prefix" >&2
    exit 2
fi

log() { printf '\033[1m==> %s\033[0m\n' "$1"; }
warn() { printf '\033[33mwarning: %s\033[0m\n' "$1"; }

# ---------------------------------------------------------------------------
# 1. Get the source: use the checkout the script lives in, or download it.
# ---------------------------------------------------------------------------
SOURCE_DIR=""
if [ -n "${BASH_SOURCE[0]:-}" ] && [ -f "${BASH_SOURCE[0]}" ]; then
    candidate="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
    if grep -q "project(khat" "$candidate/CMakeLists.txt" 2>/dev/null; then
        SOURCE_DIR="$candidate"
        log "Using source at $SOURCE_DIR"
    fi
fi

TMPDIR_INSTALL=""
cleanup() {
    if [ -n "$TMPDIR_INSTALL" ]; then
        rm -rf "$TMPDIR_INSTALL"
    fi
}
trap cleanup EXIT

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
                -A "khat-install/1" -w '%{url_effective}' \
                "$REPO_URL/releases/latest" 2>/dev/null)"; then
            candidate_ref="${effective_url##*/}"
            if [ -n "$candidate_ref" ] && [ "$candidate_ref" != "latest" ] \
                && printf '%s' "$candidate_ref" | grep -Eq '^[A-Za-z0-9._-]+$'; then
                SOURCE_REF="$candidate_ref"
            fi
        fi
        if [ -z "$SOURCE_REF" ]; then
            echo "error: could not determine the latest khat release." >&2
            echo "Set KHAT_VERSION=v0.1.32 (or another tag/branch) and try again." >&2
            exit 1
        fi
    fi

    if ! printf '%s' "$SOURCE_REF" | grep -Eq '^[A-Za-z0-9._-]+$'; then
        echo "error: invalid version '$SOURCE_REF'." >&2
        exit 2
    fi

    log "Downloading khat $SOURCE_REF from $REPO_URL"
    archive="$TMPDIR_INSTALL/source.tar.gz"
    # Prefer a release tag. KHAT_VERSION=main (or another branch) also works.
    if ! curl --proto '=https' --tlsv1.2 -fsSL -A "khat-install/1" \
            "$REPO_URL/archive/refs/tags/$SOURCE_REF.tar.gz" \
            -o "$archive" 2>/dev/null; then
        if ! curl --proto '=https' --tlsv1.2 -fsSL -A "khat-install/1" \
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

HAS_BUILTIN_CLIENT=0
if grep -q "builtInOAuthClientConfig" "$SOURCE_DIR/src/config/OAuthClientConfig.cpp" 2>/dev/null \
    && grep -q "builtInOAuthClientConfig" "$SOURCE_DIR/src/auth/OAuthManager.cpp" 2>/dev/null; then
    HAS_BUILTIN_CLIENT=1
fi

# ---------------------------------------------------------------------------
# 2. Check the build prerequisites.
# ---------------------------------------------------------------------------
for tool in cmake; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "error: '$tool' is required but not installed." >&2
        exit 1
    fi
done
if ! command -v g++ >/dev/null 2>&1 && ! command -v clang++ >/dev/null 2>&1; then
    echo "error: a C++20 compiler is required (g++ or clang++)." >&2
    exit 1
fi

JOBS="${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc 2>/dev/null || echo 2)}"
if [ -z "${CMAKE_BUILD_PARALLEL_LEVEL:-}" ] && [ "$JOBS" -gt 4 ]; then
    JOBS=4
fi

# ---------------------------------------------------------------------------
# 3. Configure, build, install. A missing Qt 6 turns into a package hint.
# ---------------------------------------------------------------------------
BUILD_DIR="$SOURCE_DIR/build-release"
log "Configuring (prefix: $PREFIX, jobs: $JOBS)"
if ! cmake -S "$SOURCE_DIR" -B "$BUILD_DIR" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$PREFIX" \
        -DBUILD_TESTING=OFF; then
    warn "CMake configuration failed. On Ubuntu this usually means the toolchain or Qt 6 is missing:"
    warn "    sudo apt install build-essential cmake qt6-base-dev"
    warn "(Qt 6.5 or newer is required; older LTS releases ship Qt 6.4, see docs/installation.md)"
    exit 1
fi

log "Building khat"
cmake --build "$BUILD_DIR" --parallel "$JOBS"

log "Installing to $PREFIX"
cmake --install "$BUILD_DIR" --strip

# ---------------------------------------------------------------------------
# 4. Refresh desktop integration (best effort; optional tools may be absent).
# ---------------------------------------------------------------------------
if [ -x "$(command -v update-desktop-database || true)" ] \
    && [ -d "$PREFIX/share/applications" ]; then
    update-desktop-database "$PREFIX/share/applications" 2>/dev/null || true
fi
if [ -x "$(command -v gtk-update-icon-cache || true)" ] \
    && [ -d "$PREFIX/share/icons/hicolor" ]; then
    gtk-update-icon-cache -qtf "$PREFIX/share/icons/hicolor" 2>/dev/null || true
fi
# Index the installed manual page so `whatis khat` / `man khat` work.
# Run as the user; man-db (>= 2.9) adds ~/.local/share/man to the user
# manpath automatically once the directory exists.
if [ -d "$PREFIX/share/man/man1" ] && command -v mandb >/dev/null 2>&1; then
    mandb -q 2>/dev/null || true
fi

# ---------------------------------------------------------------------------
# 5. Enable the systemd user service so khat starts at login.
# ---------------------------------------------------------------------------
if [ "$ENABLE_SYSTEMD" = 1 ] && command -v systemctl >/dev/null 2>&1; then
    if [ -f "$PREFIX/share/systemd/user/khat.service" ] \
        && systemctl --user daemon-reload >/dev/null 2>&1 \
        && systemctl --user enable --now khat.service >/dev/null 2>&1; then
        log "Enabled and started the khat systemd user service"
        # A previous installation may already be running with the old unit.
        systemctl --user try-restart khat.service >/dev/null 2>&1 || true
    else
        warn "Systemd user service could not be enabled (headless session?)."
        warn "Start khat manually instead:   $PREFIX/bin/khat --background"
        warn "Open the settings window with:  $PREFIX/bin/khat --settings"
    fi
fi

# ---------------------------------------------------------------------------
# 6. Next steps.
# ---------------------------------------------------------------------------
echo
log "khat is installed."
if [ "$HAS_BUILTIN_CLIENT" = 1 ]; then
    cat <<NEXT

Next steps:

  1. Open Settings and connect your Gmail account:

         $PREFIX/bin/khat --settings     (Settings -> Accounts -> Add Account...)

     Complete the Google consent screen in your browser. No Google Cloud
     project or OAuth client file is required; khat includes its own Desktop
     OAuth client. A custom client can still be supplied at
     ~/.config/khat/oauth-client.json if you prefer to use your own project.

  The settings window can be closed afterwards; polling keeps running in
  the background service.
NEXT
else
    cat <<NEXT

Next steps:

  1. This release does not include the built-in Desktop OAuth client yet.
     Create a Google Cloud Desktop app OAuth client, enable the Gmail API,
     configure its consent screen, and save its downloaded JSON to:

         ~/.config/khat/oauth-client.json

     Guide: https://github.com/kodejeet/khat/blob/main/docs/google-oauth-setup.md

  2. Open Settings and connect your Gmail account:

         $PREFIX/bin/khat --settings     (Settings -> Accounts -> Add Account...)

     Complete the Google consent screen in your browser.

  The settings window can be closed afterwards; polling keeps running in
  the background service.
NEXT
fi
