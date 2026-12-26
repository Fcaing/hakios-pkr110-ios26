#!/usr/bin/env bash
# build_cam3ad_pkr110.sh — Build 15-TU arm64 (non-arm64e, custom-x18-abi) cam3ad
# daemon for OnePlus Ace 5 Pro (pkr110 / SM8750 Titan 980).
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
OUT_DIR="${OUT_DIR:-$REPO/out/userland}"
WORK="${WORK:-$HOME/pkr110-oneclick}"
THEOS_SDK="${THEOS_SDK:-/root/theos/sdks/iPhoneOS16.5.sdk}"
CCTOOLS="${CCTOOLS:-/opt/arm64e-tools/bin}"
TC_HOST="${TC_HOST:-$REPO/toolchain/host}"
LDID_BIN="${LDID_BIN:-$CCTOOLS/ldid}"
XNU_BSD="${XNU_BSD:-$REPO/kernel/bsd}"

# Pick clang capable of arm64-apple-ios16.5 / 17.0
CC_BIN="${CC:-}"
if [ -z "$CC_BIN" ] || [ ! -x "$CC_BIN" ]; then
    for cand in "$WORK/clang24/bin/clang-24" "/opt/unixnu-linux/llvm/bin/clang-24.real" "/usr/lib/llvm-19/bin/clang" "$(command -v clang || true)"; do
        if [ -n "$cand" ] && [ -x "$cand" ]; then
            CC_BIN="$cand"
            break
        fi
    done
fi
[ -x "$CC_BIN" ] || { echo "ERROR: no clang found for cam3ad" >&2; exit 1; }

# Pick ld64 (matches build_userland_pkr110.sh)
LD_BIN=""
for cand in "$CCTOOLS/aarch64-apple-darwin-ld" "$CCTOOLS/ld" "$WORK/cctools-theos/arm64e-tools/bin/aarch64-apple-darwin-ld" "$TC_HOST/bin/ld64"; do
    if [ -x "$cand" ]; then
        LD_BIN="$cand"
        break
    fi
done
[ -n "$LD_BIN" ] || { echo "ERROR: no ld64 found for cam3ad" >&2; exit 1; }

if [ ! -x "$LDID_BIN" ]; then
    for cand in "/opt/arm64e-tools/bin/ldid" "$WORK/cctools-theos/arm64e-tools/bin/ldid" "$WORK/cctools-theos/linux/iphone/bin/ldid" "$(command -v ldid || true)"; do
        if [ -n "$cand" ] && [ -x "$cand" ]; then LDID_BIN="$cand"; break; fi
    done
fi
[ -x "$LDID_BIN" ] || { echo "ERROR: no ldid found for cam3ad" >&2; exit 1; }

LD_LIB_DIR="$(cd "$(dirname "$LD_BIN")/.." && pwd)/lib"
CCTOOLS_LIB_DIR="$(cd "$(dirname "$CCTOOLS")" 2>/dev/null && pwd || true)/lib"
LD_LIB_PATH=""
for _ldp in "$LD_LIB_DIR" "$CCTOOLS_LIB_DIR" "/opt/arm64e-tools/lib"; do
    if [ -d "$_ldp" ]; then
        case ":$LD_LIB_PATH:" in
            *":$_ldp:"*) ;;
            *) LD_LIB_PATH="${LD_LIB_PATH:+$LD_LIB_PATH:}$_ldp" ;;
        esac
    fi
done

mkdir -p "$OUT_DIR" "$OUT_DIR/obj/cam3ad"
TMP_LD_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_LD_DIR"' EXIT
cat > "$TMP_LD_DIR/ld" <<EOF
#!/usr/bin/env bash
export LD_LIBRARY_PATH="${LD_LIB_PATH}:\${LD_LIBRARY_PATH:-}"
exec "${LD_BIN}" "\$@"
EOF
chmod +x "$TMP_LD_DIR/ld"

CFLAGS=(
    -target arm64-apple-ios16.5
    -isysroot "$THEOS_SDK"
    -std=c11 -O2 -Wall -Wextra
    -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare -Wno-missing-field-initializers
    -Wno-deprecated-declarations -Wno-format
    -I"$XNU_BSD"
    -I"$XNU_BSD/sys"
    -I"$REPO/userland/cam3ad"
    -I"$REPO/userland/camera"
    -I"$REPO/userland"
)
LDFLAGS=(
    -target arm64-apple-ios16.5
    -isysroot "$THEOS_SDK"
    -B"$TMP_LD_DIR"
    -fuse-ld=ld
    -Wl,-platform_version,ios,16.5,16.5
    -Wl,-dead_strip
    -lm -lz -lpthread
)

SRCS=(
    cam3ad_main.c
    cam3ad_ccm.c
    cam3ad_hwliq.c
    cam3ad_ofehwl.c
    cam3ad_ipehwl.c
    cam3ad_m2_cdm.c
    cam3ad_csl_shim.c
    cam3ad_spectra_exec.c
    cam3ad_swreg.c
    cam3ad_udc_dehaze.c
    cam3ad_stock_opencl_shim.c
    cam3ad_mfnr_network.c
    cam3ad_m3_m4_fusion.c
    bionic_elf.c
    bionic_shims.c
)

OBJS=()
echo "=== Building 15-TU arm64 cam3ad (custom-x18-abi) ==="
echo "  CC=$CC_BIN LD=$LD_BIN SDK=$THEOS_SDK"
for s in "${SRCS[@]}"; do
    src="$REPO/userland/cam3ad/$s"
    obj="$OUT_DIR/obj/cam3ad/${s%.c}.o"
    echo "  [CC] $s"
    "$CC_BIN" "${CFLAGS[@]}" -c "$src" -o "$obj"
    OBJS+=("$obj")
done

BIN="$OUT_DIR/cam3ad"
echo "  [LD] $BIN"
"$CC_BIN" "${LDFLAGS[@]}" "${OBJS[@]}" -o "$BIN"

ENT="$REPO/userland/cam3ad/cam3ad.entitlements"
echo "  [SIGN] $BIN (entitlements: $ENT)"
LD_LIBRARY_PATH="${LD_LIB_PATH}:${LD_LIBRARY_PATH:-}" "$LDID_BIN" -Cadhoc -S"$ENT" "$BIN"

file "$BIN"
if ! LD_LIBRARY_PATH="${LD_LIB_PATH}:${LD_LIBRARY_PATH:-}" "$LDID_BIN" -e "$BIN" | grep -q "com.apple.private.custom-x18-abi"; then
    echo "ERROR: cam3ad missing com.apple.private.custom-x18-abi entitlement!" >&2
    exit 1
fi
echo "  [OK] cam3ad built & signed ($(stat -c %s "$BIN") B, custom-x18-abi=OK)"
