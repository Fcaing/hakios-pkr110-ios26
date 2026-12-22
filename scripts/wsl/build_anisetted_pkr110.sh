#!/usr/bin/env bash
# build_anisetted_pkr110.sh — 从开源 apple-auth + mbedtls 交叉编译完整的 arm64e
# redwood_anisetted（同时监听 127.0.0.1:6969 Anisette/Store/KBSync/FairPlay 与
# 127.0.0.1:8099 SAP/Mescal /sign + /sap/health，并调用 /annibale/bin/redwood_fpdec）。
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
WORK="${WORK:-$HOME/pkr110-oneclick}"
OUT_DIR="${OUT_DIR:-$REPO/out/userland}"
THEOS_SDK="${THEOS_SDK:-/root/theos/sdks/iPhoneOS16.5.sdk}"
CCTOOLS="${CCTOOLS:-/opt/arm64e-tools/bin}"
FORCE_FRESH="${FORCE_FRESH:-0}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 8)}"

AA_URL="https://github.com/apple-auth/apple-auth.git"
AA_REV="98c862f7bebc8283a9b87f1578e703f0765dc81d"
MB_URL="https://github.com/Mbed-TLS/mbedtls.git"
MB_REV="107ea89daaefb9867ea9121002fbbdf926780e98"
PATCH_FILE="$REPO/userland/stage34/apple-auth-pkr110.patch"
SRC_MM="$REPO/userland/stage34/redwood_anisetted.mm"

if [ -z "${CXX:-}" ]; then
    if [ -x /opt/unixnu-linux/llvm/bin/clang-24.real ]; then
        CC="/opt/unixnu-linux/llvm/bin/clang-24.real"
        CXX="/opt/unixnu-linux/llvm/bin/clang-24.real"
        CXX_MODE=(--driver-mode=g++)
    else
        CC="${CC:-$(command -v clang-19 || command -v clang)}"
        CXX="$(command -v clang++-19 || command -v clang++ || echo "$CC")"
        CXX_MODE=()
    fi
else
    CC="${CC:-$CXX}"
    CXX_MODE=()
    case "$CXX" in
        *clang-24.real) CXX_MODE=(--driver-mode=g++) ;;
    esac
fi

LD_BIN=""
for cand in "$CCTOOLS/aarch64-apple-darwin-ld" "$CCTOOLS/ld" "$WORK/cctools-theos/arm64e-tools/bin/aarch64-apple-darwin-ld"; do
    if [ -x "$cand" ]; then LD_BIN="$cand"; break; fi
done
[ -n "$LD_BIN" ] || { echo "ERROR: 未找到 ARM64 Mach-O 链接器 (CCTOOLS=$CCTOOLS)" >&2; exit 1; }

if [ -z "${LDID_BIN:-}" ]; then
    for cand in "$CCTOOLS/ldid" "/opt/arm64e-tools/bin/ldid" "$WORK/cctools-theos/arm64e-tools/bin/ldid" "$WORK/cctools-theos/linux/iphone/bin/ldid"; do
        if [ -x "$cand" ]; then LDID_BIN="$cand"; break; fi
    done
fi
[ -n "${LDID_BIN:-}" ] && [ -x "$LDID_BIN" ] || { echo "ERROR: 未找到 ldid 签名工具" >&2; exit 1; }

AR_BIN=""
for cand in "/opt/unixnu-linux/llvm/bin/llvm-ar" "$(command -v llvm-ar-19 || true)" "$(command -v llvm-ar || true)" "$CCTOOLS/aarch64-apple-darwin-ar" "$(command -v ar || true)"; do
    if [ -n "$cand" ] && [ -x "$cand" ]; then AR_BIN="$cand"; break; fi
done
[ -n "$AR_BIN" ] || { echo "ERROR: 未找到 ar/llvm-ar 工具" >&2; exit 1; }

# 选择或自动构建开源静态库 (apple-auth + mbedtls)
ANI_ROOT=""
if [ "$FORCE_FRESH" != "1" ] && \
   [ -f /root/k90-port/ani-deps/arm64e/libapple_auth_adi_arm64e.a ] && \
   [ -f /root/k90-port/ani-deps/arm64e/libmbedcrypto_arm64e.a ] && \
   [ -f /root/k90-port/ani-deps/arm64e/libmbedx509_arm64e.a ] && \
   [ -d /root/k90-port/ani-deps/apple-auth/include ] && \
   [ -d /root/k90-port/ani-deps/mbedtls/include ]; then
    ANI_ROOT="/root/k90-port/ani-deps"
else
    ANI_ROOT="$WORK/ani-deps"
fi

AA_DIR="$ANI_ROOT/apple-auth"
MB_DIR="$ANI_ROOT/mbedtls"
LIB_DIR="$ANI_ROOT/arm64e"
LIB_AA="$LIB_DIR/libapple_auth_adi_arm64e.a"
LIB_MB="$LIB_DIR/libmbedcrypto_arm64e.a"
LIB_X509="$LIB_DIR/libmbedx509_arm64e.a"

mkdir -p "$ANI_ROOT" "$LIB_DIR" "$LIB_DIR/aa_inc/apple_auth" "$OUT_DIR" "$OUT_DIR/obj"

if [ ! -f "$LIB_DIR/aa_inc/apple_auth/export.h" ]; then
    cat > "$LIB_DIR/aa_inc/apple_auth/export.h" <<'EOF'
#pragma once
#define APPLE_AUTH_EXPORT
EOF
fi

BASE_CF=(-target arm64e-apple-ios16.5 -isysroot "$THEOS_SDK" -O2 -w)

if [ ! -f "$LIB_AA" ] || [ ! -f "$LIB_MB" ] || [ ! -f "$LIB_X509" ]; then
    if [ -f "$REPO/vendor/ani-deps/ani-deps-src.tar.xz" ] && { [ ! -d "$AA_DIR/include" ] || [ ! -d "$MB_DIR/include" ]; }; then
        echo "  [anisetted] 从仓库内置 vendor/ 解压开源依赖 (apple-auth + mbedtls) -> $ANI_ROOT"
        tar -xJf "$REPO/vendor/ani-deps/ani-deps-src.tar.xz" -C "$ANI_ROOT"
    fi
    echo "  [anisetted] 正在准备开源依赖 (apple-auth + mbedtls) -> $ANI_ROOT"
    if [ ! -d "$AA_DIR/include" ]; then
        git clone --filter=blob:none "$AA_URL" "$AA_DIR"
        git -C "$AA_DIR" checkout "$AA_REV"
    fi
    if [ -d "$AA_DIR/.git" ] && [ -f "$PATCH_FILE" ] && git -C "$AA_DIR" apply --check "$PATCH_FILE" >/dev/null 2>&1; then
        git -C "$AA_DIR" apply "$PATCH_FILE"
        echo "  [anisetted] 已应用 apple-auth-pkr110.patch"
    fi
    if [ ! -d "$MB_DIR/include" ]; then
        git clone --filter=blob:none "$MB_URL" "$MB_DIR"
        git -C "$MB_DIR" checkout "$MB_REV"
    fi

    OBJ_MB="$ANI_ROOT/obj_mb_pac"
    OBJ_X509="$ANI_ROOT/obj_x509_pac"
    OBJ_AA="$ANI_ROOT/obj_aa_pac"
    mkdir -p "$OBJ_MB" "$OBJ_X509" "$OBJ_AA"

    echo "  [anisetted] 正在交叉编译 mbedtls (arm64e)..."
    mb_srcs=()
    for s in "$MB_DIR"/library/*.c; do
        bn="$(basename "$s")"
        case "$bn" in
            ssl_*|net_sockets.c|debug.c|mps_*|timing.c|x509*.c|pkcs7.c) continue ;;
        esac
        mb_srcs+=("$s")
    done
    printf '%s\n' "${mb_srcs[@]}" | xargs -P "$JOBS" -I{} bash -c '
        src="$1"; bn="$(basename "$src" .c)"; out="'"$OBJ_MB"'/${bn}.o"
        "'"$CC"'" '"${BASE_CF[*]}"' -I"'"$MB_DIR"'/include" -I"'"$MB_DIR"'/library" -c "$src" -o "$out"
    ' _
    rm -f "$LIB_MB"
    "$AR_BIN" rcs "$LIB_MB" "$OBJ_MB"/*.o

    x509_srcs=(
        "$MB_DIR/library/pkcs7.c" "$MB_DIR/library/x509.c" "$MB_DIR/library/x509_create.c"
        "$MB_DIR/library/x509_crl.c" "$MB_DIR/library/x509_crt.c" "$MB_DIR/library/x509_csr.c"
        "$MB_DIR/library/x509write.c" "$MB_DIR/library/x509write_crt.c" "$MB_DIR/library/x509write_csr.c"
    )
    printf '%s\n' "${x509_srcs[@]}" | xargs -P "$JOBS" -I{} bash -c '
        src="$1"; bn="$(basename "$src" .c)"; out="'"$OBJ_X509"'/${bn}.o"
        "'"$CC"'" '"${BASE_CF[*]}"' -I"'"$MB_DIR"'/include" -I"'"$MB_DIR"'/library" -c "$src" -o "$out"
    ' _
    rm -f "$LIB_X509"
    "$AR_BIN" rcs "$LIB_X509" "$OBJ_X509"/*.o

    echo "  [anisetted] 正在交叉编译 apple-auth (arm64e)..."
    aa_srcs=(
        "$AA_DIR"/src/adi/*.cpp
        "$AA_DIR"/src/api/c_api.cpp
        "$AA_DIR"/src/crypto/*.cpp
        "$AA_DIR"/src/sap/*.cpp
        "$AA_DIR"/src/store/core.cpp
    )
    for s in "${aa_srcs[@]}"; do
        rel="${s#$AA_DIR/}"
        oname="$(echo "${rel%.cpp}" | tr '/' '_').o"
        "$CXX" "${CXX_MODE[@]}" "${BASE_CF[@]}" -std=c++20 -DAPPLE_AUTH_STATIC \
            -I"$AA_DIR/include" -I"$LIB_DIR/aa_inc" -I"$AA_DIR/src" -I"$MB_DIR/include" \
            -c "$s" -o "$OBJ_AA/$oname"
    done
    rm -f "$LIB_AA"
    "$AR_BIN" rcs "$LIB_AA" "$OBJ_AA"/*.o
fi

TMP_LD_DIR="$OUT_DIR/.ldwrap_ani"
mkdir -p "$TMP_LD_DIR"
ln -sf "$LD_BIN" "$TMP_LD_DIR/ld"
trap 'rm -rf "$TMP_LD_DIR"' EXIT

OBJ_MAIN="$OUT_DIR/obj/redwood_anisetted.o"
BIN_OUT="$OUT_DIR/redwood_anisetted"

"$CXX" "${CXX_MODE[@]}" "${BASE_CF[@]}" -ObjC++ -std=c++20 -fobjc-arc -DAPPLE_AUTH_STATIC \
    -I"$REPO/userland/stage34" -I"$AA_DIR/include" -I"$LIB_DIR/aa_inc" -I"$MB_DIR/include" \
    -c "$SRC_MM" -o "$OBJ_MAIN"

"$CXX" "${CXX_MODE[@]}" -target arm64e-apple-ios16.5 -isysroot "$THEOS_SDK" \
    -fuse-ld=ld -B"$TMP_LD_DIR" -Wl,-platform_version,ios,16.5,16.5 \
    "$OBJ_MAIN" "$LIB_AA" "$LIB_X509" "$LIB_MB" \
    -framework Foundation -framework Security -framework CoreFoundation -lobjc -lc++ \
    -o "$BIN_OUT"

LD_LIBRARY_PATH="$CCTOOLS/../lib:/opt/arm64e-tools/lib:${LD_LIBRARY_PATH:-}" \
    "$LDID_BIN" -Cadhoc -S "$BIN_OUT"

sz="$(stat -c %s "$BIN_OUT")"
echo "  [编译] redwood_anisetted (bin, 6969+8099 SAP) ... 成功 (${sz} B)"
