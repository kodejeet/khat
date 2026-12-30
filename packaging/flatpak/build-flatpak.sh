#!/usr/bin/env bash
# build-flatpak.sh — build a single-file .flatpak bundle for khat.
#
# Usage:
#   packaging/flatpak/build-flatpak.sh [--out-dir DIR] [--version VER]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

OUT_DIR="$REPO_ROOT/dist"
VERSION="$(sed -n 's/^project(khat VERSION \([^ )]*\).*/\1/p' "$REPO_ROOT/CMakeLists.txt" | head -n 1)"

while [ "$#" -gt 0 ]; do
    case "$1" in
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --version) VERSION="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,6p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *) echo "build-flatpak.sh: unknown option '$1'" >&2; exit 2 ;;
    esac
done

mkdir -p -- "$OUT_DIR"
OUT_DIR="$(readlink -f -- "$OUT_DIR")"

TMPDIR_WORK="$(mktemp -d "${TMPDIR:-/tmp}/khat-flatpak.XXXXXX")"
trap 'rm -rf -- "$TMPDIR_WORK"' EXIT

MANIFEST="$SCRIPT_DIR/io.github.kodejeet.khat.yml"
BUILD_DIR="$TMPDIR_WORK/build"
REPO_DIR="$TMPDIR_WORK/repo"
STATE_DIR="$TMPDIR_WORK/state"

flatpak-builder \
    --force-clean \
    --disable-rofiles-fuse \
    --default-branch=stable \
    --state-dir="$STATE_DIR" \
    --repo="$REPO_DIR" \
    "$BUILD_DIR" \
    "$MANIFEST"

OUT_FILE="$OUT_DIR/io.github.kodejeet.khat-${VERSION}-x86_64.flatpak"
flatpak build-bundle "$REPO_DIR" "$OUT_FILE" io.github.kodejeet.khat stable
echo "Built $OUT_FILE"
