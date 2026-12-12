#!/bin/bash
# Build native arm64 virglrenderer (Venus + Neptune) and its render server.
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/scripts/lib/common.sh"

NAME=virglrenderer
SRC="$ROOT/../virglrenderer"
OUTDIR="$OUT/$NAME"
[[ -f "$OUT/libepoxy/libepoxy.0.dylib" ]] || die "libepoxy must be built first"
ensure_meson
ensure_brew ninja pkg-config
INPUT="$(input_digest "$NAME" source "$(git_state_digest "$SRC")" meson "$(meson --version)" epoxy "$(sha256_file "$OUT/libepoxy/libepoxy.0.dylib")" neptune true arch "$(uname -m)")"
if component_should_reuse "$NAME" "$INPUT" "$OUTDIR/libvirglrenderer.1.dylib" "$OUTDIR/virgl_render_server"; then exit 0; fi

rm -rf "$OUTDIR"
mkdir -p "$OUTDIR"
export PATH="$BUILD_ROOT/toolchain/venv/bin:$PATH"
export PKG_CONFIG_PATH="$OUT/libepoxy/prefix/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
meson setup "$OUTDIR/build" "$SRC" \
    --prefix="$OUTDIR/prefix" --libdir=lib --buildtype=release \
    -Dvenus=true -Dneptune=true -Dvulkan-dload=true -Dplatforms=[] \
    -Drender-server-mode=process -Drender-server-worker=process \
    -Dvtest=false -Dtests=false -Dvideo=false -Dcheck-gl-errors=false
ninja -C "$OUTDIR/build"
ninja -C "$OUTDIR/build" install

dylib="$OUTDIR/prefix/lib/libvirglrenderer.1.dylib"
[[ -f "$dylib" ]] || dylib="$(find "$OUTDIR/build" -name 'libvirglrenderer.1.dylib' -type f | head -1)"
server="$OUTDIR/build/server/virgl_render_server"
[[ -f "$dylib" && -f "$server" ]] || die "virglrenderer outputs not found"

cp "$dylib" "$OUTDIR/libvirglrenderer.1.dylib"
cp "$server" "$OUTDIR/virgl_render_server"
ln -sf libvirglrenderer.1.dylib "$OUTDIR/libvirglrenderer.dylib"
install_name "$OUTDIR/libvirglrenderer.1.dylib" libvirglrenderer.1.dylib
epoxy_dep="$(otool -L "$OUTDIR/libvirglrenderer.1.dylib" | awk '/libepoxy/{print $1; exit}')"
[[ -z "$epoxy_dep" ]] || install_name_tool -change "$epoxy_dep" @rpath/libepoxy.0.dylib "$OUTDIR/libvirglrenderer.1.dylib"
install_name_tool -add_rpath @loader_path "$OUTDIR/libvirglrenderer.1.dylib" 2>/dev/null || true
sign "$OUTDIR/libvirglrenderer.1.dylib"

install_name_tool -add_rpath @executable_path/../Frameworks "$OUTDIR/virgl_render_server" 2>/dev/null || true
sign "$OUTDIR/virgl_render_server"
require_macho_arch arm64 "$OUTDIR/libvirglrenderer.1.dylib"
require_macho_arch arm64 "$OUTDIR/virgl_render_server"
lipo -info "$OUTDIR/virgl_render_server"
stamp_write "$NAME" "$INPUT" "$OUTDIR/libvirglrenderer.1.dylib" "$OUTDIR/virgl_render_server"
