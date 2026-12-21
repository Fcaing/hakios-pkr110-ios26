#!/usr/bin/env bash
# build_userland_pkr110.sh — Compile core ARM64 iOS 26 userland binaries & compatibility dylibs
# from repo userland/ using clang + Theos iPhoneOS16.5.sdk + ld64.
#
# Env: REPO, OUT_DIR, XNU_CLANG_DIR, CCTOOLS, THEOS_SDK, TC_HOST
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
OUT_DIR="${OUT_DIR:-$REPO/out/userland}"
WORK="${WORK:-$HOME/pkr110-oneclick}"
THEOS_SDK="${THEOS_SDK:-/root/theos/sdks/iPhoneOS16.5.sdk}"
CCTOOLS="${CCTOOLS:-/opt/arm64e-tools/bin}"
TC_HOST="${TC_HOST:-$REPO/toolchain/host}"

if [ -z "${XNU_CLANG_DIR:-}" ]; then
    if [ -x /usr/lib/llvm-19/bin/clang ]; then
        XNU_CLANG_DIR=/usr/lib/llvm-19/bin
    elif command -v clang-19 >/dev/null 2>&1; then
        XNU_CLANG_DIR="$(dirname "$(command -v clang-19)")"
    else
        XNU_CLANG_DIR="$(dirname "$(command -v clang || echo /usr/bin/clang)")"
    fi
fi

CC="$XNU_CLANG_DIR/clang"
LD_BIN=""
for cand in "$CCTOOLS/aarch64-apple-darwin-ld" "$CCTOOLS/ld" "$TC_HOST/bin/ld64"; do
    if [ -x "$cand" ]; then LD_BIN="$cand"; break; fi
done

LIST_ONLY=0
if [ "${1:-}" = "--list" ]; then LIST_ONLY=1; fi

# Core targets: NAME | SOURCE | EXTRA_CFLAGS | EXTRA_LDFLAGS | TYPE (bin|dylib)
TARGETS=(
    "hotd|userland/hotd.c|||"
    "bb_ctl|userland/bb_ctl.c|||"
    "accel26|userland/accel26.c||-framework CoreFoundation|"
    "loggrep|userland/loggrep.c|||"
    "cpu_top|userland/cpu_top.c|-D__opaque_pc=__pc -D__opaque_lr=__lr -D__opaque_fp=__fp||"
    "pandora_sink|userland/pandora_sink.c||-framework CoreFoundation|"
    "set_inject|userland/set_inject.c|||"
    "set_pref|userland/set_pref.c||-framework CoreFoundation|"
    "net_bench|userland/tools/net_bench.c|||"
    "var_clean|userland/tools/var_clean.c|||"
    "libmetal_compat.dylib|userland/metal_compat.m|-fobjc-arc|-dynamiclib -framework Foundation -framework Metal -framework IOSurface -lobjc|dylib"
)

if [ "$LIST_ONLY" = "1" ]; then
    for spec in "${TARGETS[@]}"; do
        IFS='|' read -r name src _ _ _ <<< "$spec"
        echo "$name <- $src"
    done
    exit 0
fi

[ -x "$CC" ] || { echo "ERROR: clang not found at $CC" >&2; exit 1; }
[ -d "$THEOS_SDK/usr/include" ] || { echo "ERROR: iPhoneOS SDK not found at $THEOS_SDK" >&2; exit 1; }
[ -n "$LD_BIN" ] || { echo "ERROR: ARM64 Mach-O linker (ld/ld64) not found in CCTOOLS=$CCTOOLS" >&2; exit 1; }

mkdir -p "$OUT_DIR" "$OUT_DIR/obj"
TMP_LD_DIR="$OUT_DIR/.ldwrap"
mkdir -p "$TMP_LD_DIR"
ln -sf "$LD_BIN" "$TMP_LD_DIR/ld"

BASE_CFLAGS=(-target arm64-apple-ios16.5 -isysroot "$THEOS_SDK" -O2 -Wall -Wno-deprecated-declarations -Wno-unused-function -Wno-unused-variable -Wno-format)
BASE_LDFLAGS=(-target arm64-apple-ios16.5 -isysroot "$THEOS_SDK" -fuse-ld=ld -B"$TMP_LD_DIR" -Wl,-platform_version,ios,16.5,16.5)

# Optional ad-hoc codesigner if ldid is installed
LDID_BIN=""
command -v ldid >/dev/null 2>&1 && LDID_BIN="$(command -v ldid)"

echo "=== Building pkr110 ARM64 iOS userland ==="
echo "  CC      : $CC"
echo "  LD      : $LD_BIN"
echo "  SDK     : $THEOS_SDK"
echo "  OUT_DIR : $OUT_DIR"

ok_count=0
fail_count=0

for spec in "${TARGETS[@]}"; do
    IFS='|' read -r name src extra_cf extra_lf kind <<< "$spec"
    src_path="$REPO/$src"
    if [ ! -f "$src_path" ]; then
        echo "  [SKIP] $name (missing $src)"
        continue
    fi
    obj_path="$OUT_DIR/obj/${name}.o"
    bin_path="$OUT_DIR/${name}"
    echo -n "  [CC] $name ... "
    read -r -a ecf <<< "${extra_cf:-}"
    read -r -a elf <<< "${extra_lf:-}"
    if "$CC" "${BASE_CFLAGS[@]}" "${ecf[@]}" -c "$src_path" -o "$obj_path" 2>"$OUT_DIR/obj/${name}.err" && \
       "$CC" "${BASE_LDFLAGS[@]}" "$obj_path" "${elf[@]}" -o "$bin_path" 2>>"$OUT_DIR/obj/${name}.err"; then
        if [ -n "$LDID_BIN" ]; then
            "$LDID_BIN" -S "$bin_path" >/dev/null 2>&1 || true
        fi
        rm -f "$OUT_DIR/obj/${name}.err"
        sz="$(stat -c %s "$bin_path")"
        echo "OK (${sz} B)"
        ok_count=$((ok_count + 1))
    else
        echo "FAILED (see $OUT_DIR/obj/${name}.err)"
        tail -n 10 "$OUT_DIR/obj/${name}.err" | sed 's/^/       /'
        fail_count=$((fail_count + 1))
    fi
done

echo "=== Userland summary: ${ok_count} built, ${fail_count} failed ==="
rm -rf "$TMP_LD_DIR"
[ "$ok_count" -gt 0 ] || exit 1
[ "$fail_count" -eq 0 ] || exit 2
