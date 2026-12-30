#!/usr/bin/env bash
# build-deb.sh — build a Debian/Ubuntu .deb package for khat without root.
#
# Supports both legacy (v0.1.32: khat + khat-settings) and modular
# (khatd + khat + khat-settings) source trees.
#
# Usage:
#   packaging/deb/build-deb.sh [--source-dir DIR] [--build-dir DIR] [--out-dir DIR] [--version VER]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

SOURCE_DIR="$REPO_ROOT"
BUILD_DIR=""
OUT_DIR="$REPO_ROOT/dist"
VERSION=""

while [ "$#" -gt 0 ]; do
    case "$1" in
        --source-dir) SOURCE_DIR="$2"; shift 2 ;;
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --version) VERSION="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,8p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *) echo "build-deb.sh: unknown option '$1'" >&2; exit 2 ;;
    esac
done

SOURCE_DIR="$(readlink -f -- "$SOURCE_DIR")"
mkdir -p -- "$OUT_DIR"
OUT_DIR="$(readlink -f -- "$OUT_DIR")"

if [ -z "$VERSION" ]; then
    VERSION="$(sed -n 's/^project(khat VERSION \([^ )]*\).*/\1/p' "$SOURCE_DIR/CMakeLists.txt" | head -n 1)"
fi
if [ -z "$VERSION" ]; then
    echo "build-deb.sh: could not determine version from CMakeLists.txt" >&2
    exit 1
fi

ARCH="$(dpkg --print-architecture)"
TMPDIR_WORK="$(mktemp -d "${TMPDIR:-/tmp}/khat-deb.XXXXXX")"
trap 'rm -rf -- "$TMPDIR_WORK"' EXIT

if [ -z "$BUILD_DIR" ]; then
    BUILD_DIR="$TMPDIR_WORK/build"
    cmake -S "$SOURCE_DIR" -B "$BUILD_DIR" \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTING=OFF \
        -DCMAKE_INSTALL_PREFIX=/usr
    cmake --build "$BUILD_DIR" -j"$(nproc 2>/dev/null || echo 4)"
fi

PKG_ROOT="$TMPDIR_WORK/pkg"
DESTDIR="$PKG_ROOT" cmake --install "$BUILD_DIR" --strip

# Ship AppStream metainfo for software centers (use repo copy if source predates it).
METAINFO_SRC="$SOURCE_DIR/data/io.github.kodejeet.khat.metainfo.xml"
if [ ! -f "$METAINFO_SRC" ]; then
    METAINFO_SRC="$REPO_ROOT/data/io.github.kodejeet.khat.metainfo.xml"
fi
if [ -f "$METAINFO_SRC" ]; then
    install -Dm644 "$METAINFO_SRC" "$PKG_ROOT/usr/share/metainfo/io.github.kodejeet.khat.metainfo.xml"
fi

# Ship copyright file per Debian policy.
if [ -f "$SOURCE_DIR/LICENSE" ]; then
    mkdir -p "$PKG_ROOT/usr/share/doc/khat"
    cat > "$PKG_ROOT/usr/share/doc/khat/copyright" <<'EOF'
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: khat
Upstream-Contact: https://github.com/kodejeet/khat/issues
Source: https://github.com/kodejeet/khat

Files: *
Copyright: 2026 khat contributors
License: GPL-3.0-or-later
 On Debian systems, the full text of the GNU General Public License
 version 3 can be found in /usr/share/common-licenses/GPL-3.
EOF
fi

# Compress man page if present.
if [ -f "$PKG_ROOT/usr/share/man/man1/khat.1" ]; then
    gzip -9n "$PKG_ROOT/usr/share/man/man1/khat.1"
fi

INSTALLED_SIZE="$(du -sk --apparent-size "$PKG_ROOT/usr" | awk '{print $1}')"

# Keep the Debian epoch for future packages. Upstream 0.1.5 succeeds 0.1.32.
mkdir -p "$PKG_ROOT/DEBIAN"
# The Qt ABI floor depends on the build host. Prevent installing an
# apparently compatible package that fails before main() on an older distro.
mkdir -p "$TMPDIR_WORK/debian"
touch "$TMPDIR_WORK/debian/control"
binaries=("$PKG_ROOT/usr/bin/khat" "$PKG_ROOT/usr/bin/khat-settings")
if [ -x "$PKG_ROOT/usr/libexec/khat/khatd" ]; then
    binaries+=("$PKG_ROOT/usr/libexec/khat/khatd")
fi
deps="$(cd "$TMPDIR_WORK" && dpkg-shlibdeps -O "${binaries[@]}")"
deps="${deps#shlibs:Depends=}"
test -n "$deps"
cat > "$PKG_ROOT/DEBIAN/control" <<EOF
Package: khat
Version: 1:${VERSION}
Section: mail
Priority: optional
Architecture: ${ARCH}
Installed-Size: ${INSTALLED_SIZE}
Maintainer: khat contributors <https://github.com/kodejeet/khat/issues>
Homepage: https://kodejeet.github.io/khat/
Depends: ${deps}, libqt6sql6-sqlite, xdg-utils
Recommends: qt6-wayland, gnome-keyring | libsecret-tools, dbus-user-session
Description: Native Gmail inbox notifications for Linux GNOME
 khat sits quietly in the GNOME session with multi-account support,
 delivering native desktop notifications for new Gmail mail across every
 connected account without opening a browser. Checks read Gmail's
 incremental history feed and request only sender, subject, and snippet
 metadata using read-only OAuth with tokens stored in GNOME Keyring.
EOF

cat > "$PKG_ROOT/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
fi
exit 0
EOF
chmod 0755 "$PKG_ROOT/DEBIAN/postinst"

cat > "$PKG_ROOT/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
fi
exit 0
EOF
chmod 0755 "$PKG_ROOT/DEBIAN/postrm"

OUT_FILE="$OUT_DIR/khat_${VERSION}_${ARCH}.deb"
dpkg-deb --build --root-owner-group "$PKG_ROOT" "$OUT_FILE"
echo "Built $OUT_FILE"
