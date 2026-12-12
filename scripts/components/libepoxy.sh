#!/bin/bash
# Build native arm64 libepoxy for the host render stack.
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/scripts/lib/common.sh"

NAME=libepoxy
SRC="$ROOT/../libepoxy"
OUTDIR="$OUT/$NAME"
ensure_git_clone "https://github.com/anholt/libepoxy.git" "$SRC" 1.5.10
ensure_meson
ensure_brew ninja pkg-config
INPUT="$(input_digest "$NAME" source "$(git_state_digest "$SRC")" meson "$(meson --version)" build release arch "$(uname -m)")"
if component_should_reuse "$NAME" "$INPUT" "$OUTDIR/libepoxy.0.dylib"; then exit 0; fi

rm -rf "$OUTDIR"
mkdir -p "$OUTDIR"
export PATH="$BUILD_ROOT/toolchain/venv/bin:$PATH"
meson setup "$OUTDIR/build" "$SRC" \
    --prefix="$OUTDIR/prefix" --libdir=lib --buildtype=release \
    -Dtests=false
ninja -C "$OUTDIR/build"
ninja -C "$OUTDIR/build" install

cp "$(find "$OUTDIR/build" -name 'libepoxy.0.dylib' -type f | head -1)" \
    "$OUTDIR/libepoxy.0.dylib"
install_name "$OUTDIR/libepoxy.0.dylib" libepoxy.0.dylib
sign "$OUTDIR/libepoxy.0.dylib"
require_macho_arch arm64 "$OUTDIR/libepoxy.0.dylib"
lipo -info "$OUTDIR/libepoxy.0.dylib"
stamp_write "$NAME" "$INPUT" "$OUTDIR/libepoxy.0.dylib"
