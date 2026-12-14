#!/usr/bin/env bash
set -euo pipefail

SRC="$(ls src/*.c | tr '\n' ' ')"
CFLAGS="-Wall -Wextra -Iinclude -D_DEFAULT_SOURCE"
LDFLAGS="-ldl"
OUTDIR="builds"
JOBS=0

usage() {
    echo "Usage: $0 [-j N]"
    echo "  -j N   parallel builds (default: serial)"
    exit 1
}

while getopts "j:" opt; do
    case "$opt" in
        j) JOBS="$OPTARG" ;;
        *) usage ;;
    esac
done

build() {
    local cc="$1" cflags="$2" out="$3"
    echo "  -> $out"
    $cc $CFLAGS $cflags $SRC $LDFLAGS -o "$OUTDIR/$out"
}

echo "Building tinyshell for all targets..."

# --- Darwin / macOS ---
if command -v gcc &>/dev/null; then
    ( build "gcc" "-arch x86_64 -Os" "tinyshell-darwin-amd64" ) &
    ( build "gcc" "-arch arm64 -Os"  "tinyshell-darwin-arm64" ) &
fi

# --- Linux (musl — static, runs on any Linux) ---
# Install: brew install FiloSottile/musl-cross/musl-cross
for tuple in x86_64-linux-musl aarch64-linux-musl arm-linux-musleabihf; do
    cc="${tuple}-gcc"
    case "$tuple" in
        x86_64-linux-musl)  out="tinyshell-linux-amd64"  ;;
        aarch64-linux-musl) out="tinyshell-linux-arm64"  ;;
        arm-linux-musleabihf) out="tinyshell-linux-armv7" ;;
    esac
    if command -v "$cc" &>/dev/null; then
        ( build "$cc" "-Os -static -s" "$out" ) &
    fi
done

wait

echo "Done. Built targets:"
ls -1 "$OUTDIR"/tinyshell-* 2>/dev/null | sed 's/^/  /' || echo "  (no binaries produced — install cross-compilers)"
