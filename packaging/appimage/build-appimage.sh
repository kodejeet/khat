#!/usr/bin/env bash
# build-appimage.sh — build an x86_64 AppImage for khat.
#
# Supports both legacy (v0.1.32: khat + khat-settings) and modular
# (khatd + khat + khat-settings) source trees.
#
# Usage:
#   packaging/appimage/build-appimage.sh [--source-dir DIR] [--build-dir DIR] [--out-dir DIR] [--tools-dir DIR] [--version VER]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

SOURCE_DIR="$REPO_ROOT"
BUILD_DIR=""
OUT_DIR="$REPO_ROOT/dist"
TOOLS_DIR=""
VERSION=""

while [ "$#" -gt 0 ]; do
    case "$1" in
        --source-dir) SOURCE_DIR="$2"; shift 2 ;;
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --tools-dir) TOOLS_DIR="$2"; shift 2 ;;
        --version) VERSION="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,8p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *) echo "build-appimage.sh: unknown option '$1'" >&2; exit 2 ;;
    esac
done

SOURCE_DIR="$(readlink -f -- "$SOURCE_DIR")"
mkdir -p -- "$OUT_DIR"
OUT_DIR="$(readlink -f -- "$OUT_DIR")"

if [ -z "$VERSION" ]; then
    VERSION="$(sed -n 's/^project(khat VERSION \([^ )]*\).*/\1/p' "$SOURCE_DIR/CMakeLists.txt" | head -n 1)"
fi
if [ -z "$VERSION" ]; then
    echo "build-appimage.sh: could not determine version from CMakeLists.txt" >&2
    exit 1
fi

TMPDIR_WORK="$(mktemp -d "${TMPDIR:-/tmp}/khat-appimage.XXXXXX")"
trap 'rm -rf -- "$TMPDIR_WORK"' EXIT

if [ -z "$TOOLS_DIR" ]; then
    TOOLS_DIR="$TMPDIR_WORK/tools"
fi
mkdir -p -- "$TOOLS_DIR"
TOOLS_DIR="$(readlink -f -- "$TOOLS_DIR")"

fetch_tool() {
    local name="$1" url="$2"
    if [ ! -x "$TOOLS_DIR/$name" ]; then
        curl -fsSL -o "$TOOLS_DIR/$name" "$url"
        chmod +x "$TOOLS_DIR/$name"
    fi
}

fetch_tool linuxdeploy-x86_64.AppImage \
    "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage"
fetch_tool linuxdeploy-plugin-qt-x86_64.AppImage \
    "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage"

if [ -z "$BUILD_DIR" ]; then
    BUILD_DIR="$TMPDIR_WORK/build"
    cmake -S "$SOURCE_DIR" -B "$BUILD_DIR" \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTING=OFF \
        -DCMAKE_INSTALL_PREFIX=/usr
    cmake --build "$BUILD_DIR" -j"$(nproc 2>/dev/null || echo 4)"
fi

APPDIR="$TMPDIR_WORK/AppDir"
DESTDIR="$APPDIR" cmake --install "$BUILD_DIR" --strip

# Adjust desktop file to invoke bare executable inside AppDir.
DESKTOP_FILE="$APPDIR/usr/share/applications/khat.desktop"
if [ -f "$APPDIR/usr/libexec/khat/khatd" ]; then
    sed -i 's|^Exec=.*|Exec=khat-settings|; s|^TryExec=.*|TryExec=khat-settings|' "$DESKTOP_FILE"
    MAIN_EXE="$APPDIR/usr/bin/khat-settings"
else
    sed -i 's|^Exec=.*|Exec=khat --settings|; s|^TryExec=.*|TryExec=khat|' "$DESKTOP_FILE"
    MAIN_EXE="$APPDIR/usr/bin/khat"
fi

# Include AppStream metainfo.
METAINFO_SRC="$SOURCE_DIR/data/io.github.kodejeet.khat.metainfo.xml"
if [ ! -f "$METAINFO_SRC" ]; then
    METAINFO_SRC="$REPO_ROOT/data/io.github.kodejeet.khat.metainfo.xml"
fi
if [ -f "$METAINFO_SRC" ]; then
    install -Dm644 "$METAINFO_SRC" "$APPDIR/usr/share/metainfo/io.github.kodejeet.khat.metainfo.xml"
fi

# Ensure linuxdeploy can find linuxdeploy-plugin-qt when run extracted (no FUSE required).
mkdir -p "$TMPDIR_WORK/bin"
ln -sf "$TOOLS_DIR/linuxdeploy-plugin-qt-x86_64.AppImage" "$TMPDIR_WORK/bin/linuxdeploy-plugin-qt"

QMAKE6="$(command -v qmake6 || command -v qmake || true)"
if [ -z "$QMAKE6" ]; then
    echo "build-appimage.sh: qmake6/qmake not found in PATH" >&2
    exit 1
fi

# Keep the bundled daemon next to qt.conf so it resolves the same Qt and
# SQLite/TLS plugins as the frontends. DaemonLauncher supports both layouts.
if [ -x "$APPDIR/usr/libexec/khat/khatd" ]; then
    mv "$APPDIR/usr/libexec/khat/khatd" "$APPDIR/usr/bin/khatd"
fi
if [ -f "$APPDIR/usr/share/applications/khat-priority.desktop" ]; then
    sed -i 's|/usr/bin/||g' "$APPDIR/usr/share/applications/khat-priority.desktop"
fi

# linuxdeploy-plugin-qt may select only xcb on a headless build host.
# Stage the native platform plugins before dependency scanning.
QT_PLUGINS="$("$QMAKE6" -query QT_INSTALL_PLUGINS)"
PLUGIN_DEPS=()
for plugin in platforms/libqwayland.so platforms/libqoffscreen.so \
        wayland-shell-integration/libxdg-shell.so \
        wayland-graphics-integration-client/libqt-plugin-wayland-egl.so \
        wayland-decoration-client/libadwaita.so wayland-decoration-client/libbradient.so; do
    if [ -f "$QT_PLUGINS/$plugin" ]; then
        install -Dm755 "$QT_PLUGINS/$plugin" "$APPDIR/usr/plugins/$plugin"
        PLUGIN_DEPS+=(--deploy-deps-only "$APPDIR/usr/plugins/$plugin")
    fi
done

EXTRA_EXES=()
for bin_path in "$APPDIR/usr/bin/khat" "$APPDIR/usr/bin/khat-settings" "$APPDIR/usr/bin/khatd"; do
    if [ -x "$bin_path" ] && [ "$bin_path" != "$MAIN_EXE" ]; then
        EXTRA_EXES+=(--executable "$bin_path")
    fi
done

# Replace systemd ExecStart / AppImage doesn't use systemd units.
rm -rf "$APPDIR/usr/share/systemd"

OUT_FILE="$OUT_DIR/khat-${VERSION}-x86_64.AppImage"
env \
    PATH="$TMPDIR_WORK/bin:$PATH" \
    QMAKE="$QMAKE6" \
    APPIMAGE_EXTRACT_AND_RUN=1 \
    NO_STRIP=1 \
    OUTPUT="$OUT_FILE" \
    "$TOOLS_DIR/linuxdeploy-x86_64.AppImage" --appimage-extract-and-run \
        --appdir "$APPDIR" \
        --executable "$MAIN_EXE" \
        "${EXTRA_EXES[@]}" \
        "${PLUGIN_DEPS[@]}" \
        --desktop-file "$DESKTOP_FILE" \
        --icon-file "$APPDIR/usr/share/icons/hicolor/256x256/apps/khat.png" \
        --plugin qt \
        --output appimage

echo "Built $OUT_FILE"
