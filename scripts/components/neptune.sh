#!/bin/bash
# Build the x86-64 and ARM64 Wine drivers and unixlibs from Neptune and the official Mesa utility library.
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/scripts/lib/common.sh"

ngx_expected_exports() {
    local api name
    for api in D3D11 D3D12; do
        for name in Init Init_Ext Init_ProjectID Init_with_ProjectID Shutdown Shutdown1 \
            AllocateParameters DestroyParameters GetParameters GetCapabilityParameters \
            GetFeatureRequirements GetScratchBufferSize CreateFeature EvaluateFeature \
            EvaluateFeature_C ReleaseFeature; do
            printf 'NVSDK_NGX_%s_%s\n' "$api" "$name"
        done
    done
    printf '%s\n' NVSDK_NGX_UpdateFeature
}

NAME=neptune
source "$ROOT/scripts/lib/mesa-source.sh"
NEPTUNE_SRC="$ROOT/runtime/neptune"
OUTDIR="$OUT/$NAME"
DOCKERFILE="$ROOT/scripts/containers/neptune.Dockerfile"
SOURCE_INPUT="$(cd "$NEPTUNE_SRC" && find . -type f ! -name '.DS_Store' ! -name '*.pyc' -print0 | LC_ALL=C sort -z | xargs -0 shasum -a 256 | shasum -a 256 | awk '{print $1}')"
read -r TOOLCHAIN_URL TOOLCHAIN_SHA < <(python3 - "$ROOT/deps.lock.json" <<'PY'
import json, sys
tool = json.load(open(sys.argv[1]))['neptune_toolchain']
print(tool['url'], tool['sha256'])
PY
)
NGX_CERT="$NEPTUNE_SRC/ngx/signing/brinewell-ngx-v1.pem"
NGX_SIGNING_DIR="${BRINEWELL_NGX_SIGNING_DIR:-$HOME/.config/brinewell-signing/ngx-v1}"
NGX_SIGN_RECIPE=1
NGX_CERT_SHA256="$(openssl x509 -in "$NGX_CERT" -outform DER | shasum -a 256 | awk '{print $1}')"
NGX_SIGNER_VERSION=none
NGX_SIGN_MODE=unsigned
if [[ -r "$NGX_SIGNING_DIR/private.pem" && -r "$NGX_SIGNING_DIR/public.pem" ]]; then
    NGX_SIGN_MODE=signed
else
    warn "no ngx signing key in $NGX_SIGNING_DIR; nvngx.dll will be unsigned"
fi
if [[ "$NGX_SIGN_MODE" == signed ]]; then
    require_cmd openssl osslsigncode
    [[ "$(openssl x509 -in "$NGX_SIGNING_DIR/public.pem" -outform DER | shasum -a 256 | awk '{print $1}')" == "$NGX_CERT_SHA256" ]] \
        || die "$NGX_SIGNING_DIR/public.pem does not match $NGX_CERT"
    key_pub="$(openssl pkey -in "$NGX_SIGNING_DIR/private.pem" -pubout 2>/dev/null)" \
        || die "cannot read ngx signing key $NGX_SIGNING_DIR/private.pem"
    [[ "$key_pub" == "$(openssl x509 -in "$NGX_CERT" -pubkey -noout)" ]] \
        || die "$NGX_SIGNING_DIR/private.pem does not match $NGX_CERT"
    key_perm="$(stat -f %Lp "$NGX_SIGNING_DIR/private.pem")"
    [[ "$key_perm" == 400 || "$key_perm" == 600 ]] \
        || die "$NGX_SIGNING_DIR/private.pem has insecure permissions $key_perm (want 600)"
    NGX_SIGNER_VERSION="$(osslsigncode --version | head -1)"
fi
INPUT="$(input_digest "$NAME" source "$SOURCE_INPUT" mesa "$MESA_SHA256" \
    recipe "$(sha256_file "$0")" builder "$(sha256_file "$DOCKERFILE")" \
    toolchain "$TOOLCHAIN_SHA" target x86_64-and-arm64-wine \
    ngx_sign_mode "$NGX_SIGN_MODE" ngx_cert "$NGX_CERT_SHA256" \
    ngx_sign_recipe "$NGX_SIGN_RECIPE" ngx_signer "$NGX_SIGNER_VERSION")"
if component_should_reuse "$NAME" "$INPUT" "$OUTDIR/root.tar"; then exit 0; fi

ensure_mesa_source
require_builder
ARCHIVE="$CACHE/${TOOLCHAIN_URL##*/}"
fetch_verified "$TOOLCHAIN_URL" "$ARCHIVE" "$TOOLCHAIN_SHA"
TOOLCHAIN="$BUILD_ROOT/toolchain/llvm-mingw-$TOOLCHAIN_SHA"
if [[ ! -x "$TOOLCHAIN/bin/x86_64-w64-mingw32-clang" ]]; then
    mkdir -p "$TOOLCHAIN"
    tar -xf "$ARCHIVE" -C "$TOOLCHAIN" --strip-components=1
fi
IMAGE="brinewell-neptune-builder:$(sha256_file "$DOCKERFILE" | cut -c1-12)"
if ! builder image exists "$IMAGE"; then
    builder build --tag "$IMAGE" -f "$DOCKERFILE" "$ROOT/scripts/containers"
fi

rm -rf "$OUTDIR"
mkdir -p "$OUTDIR/root/usr/lib/brinewell/neptune"
builder run --rm -i \
    -v "$NEPTUNE_SRC:/neptune:ro" -v "$MESA_SRC:/project/subprojects/mesa:ro" -v "$TOOLCHAIN:/toolchain:ro" \
    -v "$OUTDIR:/out:rw" "$IMAGE" bash -s <<'BUILD'
set -euo pipefail
export PATH="/toolchain/bin:$PATH"
ngx_expected_exports() {
    local api name
    for api in D3D11 D3D12; do
        for name in Init Init_Ext Init_ProjectID Init_with_ProjectID Shutdown Shutdown1 \
            AllocateParameters DestroyParameters GetParameters GetCapabilityParameters \
            GetFeatureRequirements GetScratchBufferSize CreateFeature EvaluateFeature \
            EvaluateFeature_C ReleaseFeature; do
            printf 'NVSDK_NGX_%s_%s\n' "$api" "$name"
        done
    done
    printf '%s\n' NVSDK_NGX_UpdateFeature
}
# Stage the build on the guest-local disk: virtio-fs timestamp conversion can
# transiently report host times a few milliseconds ahead, which meson rejects
# as clock skew. /out is only used for the finished payload.
cp -a /neptune/. /project/
payload=/out/root/usr/lib/brinewell/neptune
build_wine() {
    local pe_target="$1" arch="$2" unix_cc="$3" unix_target="$4"
    local triple="$pe_target-w64-mingw32"
    local build="/tmp/build-$pe_target"
    cat > /tmp/windows.cross <<CROSS
[binaries]
c = '/toolchain/bin/$triple-clang'
cpp = '/toolchain/bin/$triple-clang++'
ar = '/toolchain/bin/llvm-ar'
strip = '/toolchain/bin/llvm-strip'
windres = '/toolchain/bin/$triple-windres'
pkg-config = '/bin/false'
[host_machine]
system = 'windows'
cpu_family = '$arch'
cpu = '$pe_target'
endian = 'little'
[properties]
needs_exe_wrapper = true
CROSS
    if [[ $pe_target == arm64ec ]]; then
        # llvm-mingw advertises both x86-64 and Arm64EC. Mesa's utility code
        # recognizes the Microsoft Arm64EC spelling for the native ISA.
        cat >> /tmp/windows.cross <<'CROSS'
[built-in options]
c_args = ['-I/project/subprojects/mesa/src', '-include', '/project/llvm-mingw-arm64ec.h']
cpp_args = ['-I/project/subprojects/mesa/src', '-include', '/project/llvm-mingw-arm64ec.h']
CROSS
    fi
    meson setup "$build" /project --wrap-mode=nodownload --cross-file /tmp/windows.cross \
    --buildtype=release -Db_ndebug=true \
    -Dnpt_wine=true -Dnpt_umd=off \
    -Dmesa:platforms=windows -Dmesa:gallium-drivers=[] -Dmesa:vulkan-drivers=[] \
    -Dmesa:opengl=false -Dmesa:gles1=disabled -Dmesa:gles2=disabled \
    -Dmesa:egl=disabled -Dmesa:gbm=disabled -Dmesa:glx=disabled -Dmesa:glvnd=disabled \
    -Dmesa:llvm=disabled -Dmesa:build-tests=false -Dmesa:video-codecs= -Dmesa:tools= \
    -Dmesa:valgrind=disabled -Dmesa:libunwind=disabled -Dmesa:lmsensors=disabled \
    -Dmesa:shader-cache=disabled -Dmesa:xmlconfig=disabled -Dmesa:expat=disabled \
    -Dmesa:zstd=disabled -Dmesa:zlib=disabled -Dmesa:display-info=disabled
    local -a ninja_targets=(
        d3d11.dll d3d12.dll d3d12core.dll
        dxgi.dll d3d10core.dll
        nptunix/nptunix.dll
        nvngx.dll nvapi64.dll)
    ninja -C "$build" -j3 "${ninja_targets[@]}"
    mkdir -p "$payload/$arch-windows" "$payload/$arch-unix"
    cp "$build/"{d3d11,d3d12,d3d12core,dxgi,d3d10core}.dll \
        "$build/nptunix/nptunix.dll" "$payload/$arch-windows/"
    local dll expected
    for dll in d3d10core d3d11; do
        llvm-readobj --coff-exports "$payload/$arch-windows/$dll.dll" | awk '
            $1 == "Ordinal:" { ordinal = $2 }
            $1 == "Name:" { print ordinal, $2 }
        ' | LC_ALL=C sort > "/tmp/$dll-exports.txt"
        if [[ $dll == d3d10core ]]; then
            expected=$'1 D3D10CoreCreateDevice\n2 D3D10CoreGetVersion\n3 D3D10CoreRegisterLayers'
        else
            expected=$'1 D3D11CreateDevice\n2 D3D11CreateDeviceAndSwapChain\n3 D3D11On12CreateDevice'
        fi
        if ! cmp -s "/tmp/$dll-exports.txt" <(printf '%s\n' "$expected" | LC_ALL=C sort); then
            echo "Neptune $pe_target $dll.dll has incorrect exports or ordinals" >&2
            return 1
        fi
    done
    if ! llvm-readobj --coff-imports "$payload/$arch-windows/d3d10core.dll" | awk '
        $1 == "Name:" && tolower($2) ~ /\.dll$/ {
            dll = tolower($2)
            if (dll ~ /^(libstdc\+\+|libgcc|libc\+\+|libunwind|libwinpthread)/) bad = 1
        }
        $1 == "Symbol:" && dll == "d3d11.dll" && $2 == "D3D11CreateDevice" { found = 1 }
        $1 == "Symbol:" && $2 == "D3D11CoreCreateDevice" { bad = 1 }
        END { exit !(found && !bad) }
    '; then
        echo "Neptune $pe_target d3d10core.dll has incorrect imports" >&2
        return 1
    fi
    if ! llvm-readobj --coff-exports "$payload/$arch-windows/d3d12.dll" | awk '
        $1 == "Ordinal:" { ordinal = $2 }
        $1 == "Name:" && $2 == "D3D12CreateDevice" { create = (ordinal == 101) }
        $1 == "Name:" && $2 == "D3D12GetDebugInterface" { debug = (ordinal == 102) }
        $1 == "Name:" && $2 == "D3D12GetInterface" { get_iface = 1 }
        $1 == "Forwarder:" { forwarder = 1 }
        END { exit !(create && debug && get_iface && !forwarder) }
    '; then
        echo "Neptune $pe_target d3d12.dll has incorrect D3D12 exports, ordinals, or forwarders" >&2
        return 1
    fi
    if ! llvm-readobj --coff-exports "$payload/$arch-windows/d3d12core.dll" | awk '
        $1 == "Name:" && $2 == "D3D12GetInterface" { get_iface = 1 }
        $1 == "Name:" && $2 == "D3D12SDKVersion" { sdk_ver = 1 }
        $1 == "Forwarder:" { forwarder = 1 }
        END { exit !(get_iface && sdk_ver && !forwarder) }
    '; then
        echo "Neptune $pe_target d3d12core.dll missing D3D12GetInterface or D3D12SDKVersion export" >&2
        return 1
    fi
    if ! llvm-readobj --coff-imports "$payload/$arch-windows/d3d12core.dll" | awk '
        $1 == "Name:" && tolower($2) ~ /\.dll$/ {
            dll = tolower($2)
            if (dll ~ /^(libstdc\+\+|libgcc|libc\+\+|libunwind|libwinpthread)/) bad = 1
        }
        $1 == "Symbol:" && dll == "d3d12.dll" && $2 == "D3D12GetInterface" { found_iface = 1 }
        END { exit !(found_iface && !bad) }
    '; then
        echo "Neptune $pe_target d3d12core.dll has incorrect d3d12.dll imports" >&2
        return 1
    fi
    if llvm-readobj --coff-imports "$payload/$arch-windows/d3d12.dll" | awk '
        $1 == "Name:" && tolower($2) == "d3d12core.dll" { found = 1 }
        END { exit !found }
    '; then
        echo "Neptune $pe_target d3d12.dll must not statically import d3d12core.dll" >&2
        return 1
    fi
    cp "$build/"{nvngx,nvapi64}.dll \
        "$payload/$arch-windows/"
    llvm-readobj --coff-exports "$payload/$arch-windows/nvngx.dll" \
        | awk '$1 == "Name:" { print $2 }' | LC_ALL=C sort > /tmp/nvngx-exports.txt
    if ! cmp -s /tmp/nvngx-exports.txt <(ngx_expected_exports | LC_ALL=C sort); then
        echo "Neptune $pe_target nvngx.dll has an incorrect NGX export set" >&2
        return 1
    fi
    if ! llvm-readobj --coff-exports "$payload/$arch-windows/nvapi64.dll" \
            | grep -q 'Name: nvapi_QueryInterface'; then
        echo "Neptune $pe_target nvapi64.dll does not export nvapi_QueryInterface" >&2
        return 1
    fi
    # The shims go into game prefixes: only kernel32 and the Wine-provided
    # CRT forwarders may be imported, no MinGW C/C++ runtime DLLs.
    local dll
    for dll in "$payload/$arch-windows/"{nvngx,nvapi64}.dll; do
        if llvm-readobj --coff-imports "$dll" | awk '
            $1 == "Name:" && $2 ~ /\.dll$/ {
                ok = ($2 == "KERNEL32.dll" || $2 == "ntdll.dll" ||
                      $2 == "msvcrt.dll" || $2 ~ /^api-ms-win-crt-/)
                if (!ok) { bad = $2; exit }
            }
            END { if (bad) { print bad > "/dev/stderr"; exit 1 } }
        '; then
            :
        else
            echo "Neptune $pe_target ${dll##*/} imports a non-system runtime DLL" >&2
            return 1
        fi
    done
    if [[ $pe_target == arm64ec ]]; then
        local dll
        for dll in "$payload/$arch-windows/"*.dll; do
            llvm-readobj --coff-load-config "$dll" | grep 'CHPEMetadataPointer: 0x[1-9A-Fa-f]' > /dev/null
        done
    fi

    local unix=/project/nptunix
    local unix_flags
    unix_flags=$(PKG_CONFIG_LIBDIR="/usr/lib/$unix_target/pkgconfig:/usr/share/pkgconfig" \
        pkg-config --cflags --libs xcb xcb-dri3 xcb-present libdrm)
    local -a flags
    read -r -a flags <<< "$unix_flags"
    "$unix_cc" -std=gnu11 -O2 -fPIC -shared \
        -I/project/subprojects/mesa/include "$unix/npt_unix.c" "$unix/npt_unix_wsi.c" \
        "$unix/npt_unix_virtgpu.c" "$unix/npt_display_drm.c" \
        -Wl,-soname,nptunix.so -Wl,--no-undefined \
        "${flags[@]}" -pthread -o "$payload/$arch-unix/nptunix.so"
    readelf --dyn-syms --wide "$payload/$arch-unix/nptunix.so" \
        | grep 'GLOBAL.*DEFAULT.*__wine_unix_call_funcs' > /dev/null
}

build_wine x86_64 x86_64 x86_64-linux-gnu-gcc x86_64-linux-gnu
# Proton installs its ARM64EC graphics DLLs in the aarch64-windows slot.
build_wine arm64ec aarch64 gcc aarch64-linux-gnu
# WINEDLLPATH bridge: one directory per arch exposing nptunix in both PE and
# unix roles, relative so the payload stays relocatable.
for arch in x86_64 aarch64; do
    mkdir -p "$payload/bridge/$arch"
    ln -sfn "../../$arch-windows/nptunix.dll" "$payload/bridge/$arch/nptunix.dll"
    ln -sfn "../../$arch-unix/nptunix.so" "$payload/bridge/$arch/nptunix.so"
    # The bridge links resolve inside the staged root; fail the build if the
    # PE or unix target is missing or the relative depth drifted.
    test -f "$payload/bridge/$arch/nptunix.dll"
    test -f "$payload/bridge/$arch/nptunix.so"
done
BUILD

if [[ "$NGX_SIGN_MODE" == signed ]]; then
    for arch in x86_64 aarch64; do
        NGX_DLL="$OUTDIR/root/usr/lib/brinewell/neptune/$arch-windows/nvngx.dll"
        expected_fmt="coff-x86-64"
        if [[ "$arch" == aarch64 ]]; then
            expected_fmt="coff-arm64ec"
        fi
        NGX_TMP="$(mktemp -d "$OUTDIR/.ngx-sign.XXXXXX")"
        trap 'rm -rf "$NGX_TMP"' EXIT
        log "sign $arch nvngx.dll"
        osslsigncode sign -certs "$NGX_CERT" -key "$NGX_SIGNING_DIR/private.pem" \
            -n "Brinewell NGX" -h sha256 -in "$NGX_DLL" -out "$NGX_TMP/nvngx.dll" \
            || die "osslsigncode sign failed for $arch"
        osslsigncode verify -CAfile "$NGX_CERT" -in "$NGX_TMP/nvngx.dll" >/dev/null \
            || die "signed $arch nvngx.dll failed osslsigncode verify"
        osslsigncode extract-signature -in "$NGX_TMP/nvngx.dll" -out "$NGX_TMP/sig.der" \
            || die "cannot extract embedded signature from signed $arch nvngx.dll"
        openssl pkcs7 -inform DER -in "$NGX_TMP/sig.der" -print_certs -out "$NGX_TMP/signers.pem" \
            || die "cannot decode embedded signer certificates for $arch"
        leaf_sha="$(awk '/-----BEGIN CERTIFICATE-----/{n++} n==1' "$NGX_TMP/signers.pem" \
            | openssl x509 -outform DER | shasum -a 256 | awk '{print $1}')"
        [[ "$leaf_sha" == "$NGX_CERT_SHA256" ]] \
            || die "embedded signer certificate does not match $NGX_CERT for $arch"
        xcrun llvm-objdump -p "$NGX_TMP/nvngx.dll" > "$NGX_TMP/nvngx.txt" \
            || die "cannot inspect signed $arch nvngx.dll"
        grep -q "file format $expected_fmt" "$NGX_TMP/nvngx.txt" \
            || die "signed $arch nvngx.dll is not a $expected_fmt PE"
        awk '/^Export Table:/{in_exports=1; next} in_exports && $1 ~ /^[0-9]+$/ && $2 ~ /^0x/ {print $3}' \
            "$NGX_TMP/nvngx.txt" | LC_ALL=C sort > "$NGX_TMP/exports.txt"
        cmp -s "$NGX_TMP/exports.txt" <(ngx_expected_exports | LC_ALL=C sort) \
            || die "signed $arch nvngx.dll has an incorrect NGX export set"
        read -r _ _ sec_rva sec_size _ < <(grep 'Security Directory' "$NGX_TMP/nvngx.txt" || true)
        [[ -n "${sec_rva:-}" && "$sec_rva" != 0000000000000000 && "${sec_size:-}" != 00000000 ]] \
            || die "signed $arch nvngx.dll has an empty security directory"
        mv "$NGX_TMP/nvngx.dll" "$NGX_DLL"
        rm -rf "$NGX_TMP"
        trap - EXIT
    done
fi

python3 - "$OUTDIR/root/usr/lib/brinewell/neptune" "$MESA_COMMIT" "$SOURCE_INPUT" "$TOOLCHAIN_SHA" "$INPUT" "$NGX_SIGN_MODE" "$NGX_CERT_SHA256" <<'PY'
import hashlib, json, struct, sys
from pathlib import Path
root = Path(sys.argv[1])
files = {}
for arch, elf_machine in [('x86_64', 62), ('aarch64', 183)]:
    names = ['d3d11', 'd3d12', 'd3d12core', 'dxgi', 'd3d10core', 'nptunix', 'nvngx', 'nvapi64']
    for name in names:
        relative = f'{arch}-windows/{name}.dll'
        data = (root / relative).read_bytes()
        pe = struct.unpack_from('<I', data, 0x3c)[0]
        assert data[:2] == b'MZ' and data[pe:pe+4] == b'PE\0\0'
        assert struct.unpack_from('<H', data, pe + 4)[0] == 0x8664, relative
        if name == 'nptunix':
            assert data[0x40:0x50] == b'Wine builtin DLL', relative
            assert b'nptunix.dll\0' in data and b'nptunix_unpatched.dll\0' not in data, relative
        files[relative] = hashlib.sha256(data).hexdigest()
    relative = f'{arch}-unix/nptunix.so'
    data = (root / relative).read_bytes()
    assert data[:6] == b'\x7fELF\x02\x01' and struct.unpack_from('<H', data, 18)[0] == elf_machine, relative
    files[relative] = hashlib.sha256(data).hexdigest()
manifest = {'schema': 1, 'source_commit': sys.argv[2], 'source_sha256': sys.argv[3],
            'mesa_commit': sys.argv[2], 'neptune_sha256': sys.argv[3],
            'toolchain_sha256': sys.argv[4], 'build_input': sys.argv[5],
            'ngx_signing': {'mode': sys.argv[6], 'cert_sha256': sys.argv[7]}, 'files': files}
(root / 'payload.json').write_text(json.dumps(manifest, indent=2, sort_keys=True) + '\n')
PY
tar -C "$OUTDIR/root" -cf "$OUTDIR/root.tar" .
stamp_write "$NAME" "$INPUT" "$OUTDIR/root.tar"
