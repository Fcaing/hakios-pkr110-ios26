#!/usr/bin/env bash
# build_userland_pkr110.sh — 使用 clang/clang++ + Theos iPhoneOS16.5.sdk + ld64 编译
# 仓库 userland/ 中的全部 30 个 arm64e (PAC) iOS 26.6.2 用户态组件、兼容动态库与音频驱动。
#
# 注意: iOS 26.6.2 所有系统进程（SpringBoard/backboardd/PosterBoard/sharingd/CommCenter 等）
# 均为 arm64e 架构，注入 dylib 必须使用 -target arm64e-apple-ios16.5 编译，否则 dyld 会拒绝加载！
#
# 环境变量: REPO, OUT_DIR, XNU_CLANG_DIR, CCTOOLS, THEOS_SDK, TC_HOST
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
OUT_DIR="${OUT_DIR:-$REPO/out/userland}"
WORK="${WORK:-$HOME/pkr110-oneclick}"
THEOS_SDK="${THEOS_SDK:-/root/theos/sdks/iPhoneOS16.5.sdk}"
CCTOOLS="${CCTOOLS:-/opt/arm64e-tools/bin}"
TC_HOST="${TC_HOST:-$REPO/toolchain/host}"

if [ -x /opt/unixnu-linux/llvm/bin/clang-24.real ]; then
    CC="/opt/unixnu-linux/llvm/bin/clang-24.real"
    CXX="/opt/unixnu-linux/llvm/bin/clang-24.real"
    CXX_MODE=(--driver-mode=g++)
else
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
    CXX="$XNU_CLANG_DIR/clang++"
    [ -x "$CXX" ] || CXX="$CC"
    CXX_MODE=()
fi

LD_BIN=""
for cand in "$CCTOOLS/aarch64-apple-darwin-ld" "$CCTOOLS/ld" "$WORK/cctools-theos/arm64e-tools/bin/aarch64-apple-darwin-ld" "$TC_HOST/bin/ld64"; do
    if [ -x "$cand" ]; then LD_BIN="$cand"; break; fi
done

LIST_ONLY=0
if [ "${1:-}" = "--list" ]; then LIST_ONLY=1; fi

# 目标格式: 名称 | 空格分隔的源文件 | 额外编译 CFLAGS | 额外链接 LDFLAGS | 类型 (bin|dylib|bundle) | 可选 entitlements 相对路径
TARGETS=(
    "hotd|userland/hotd.c|||bin|"
    "bb_ctl|userland/bb_ctl.c|||bin|"
    "bb_net|userland/bb_net.c|||bin|"
    "accel26-service|userland/accel26.c||-framework CoreFoundation|bin|userland/entitlements/accel26-service.ent.plist"
    "cell26-service|userland/cell26_service.m|-fobjc-arc|-framework Foundation -framework SystemConfiguration -framework CoreFoundation -lobjc|bin|"
    "loggrep|userland/loggrep.c|||bin|"
    "cpu_top|userland/cpu_top.c|-D__opaque_pc=__pc -D__opaque_lr=__lr -D__opaque_fp=__fp||bin|"
    "pandora_sink|userland/pandora_sink.c||-framework CoreFoundation|bin|"
    "set_inject|userland/set_inject.c|||bin|"
    "set_pref|userland/set_pref.c||-framework CoreFoundation|bin|"
    "net_bench|userland/tools/net_bench.c|||bin|"
    "var_clean|userland/tools/var_clean.c|||bin|"
    "vt_bind_setup|userland/vt_v2/vt_bind_setup.c|||bin|userland/vt_v2/vt_bind_setup.entitlements"
    "pkr_store_ctl|userland/stage34/pkr_store_ctl.c|-I$REPO/userland/stage34||bin|"
    "redwood_fpdec|userland/stage34/redwood_fpdec.c|-I$REPO/userland/stage34||bin|"
    "redwood_gnssd|userland/stage37/redwood_gnssd.c|-I$REPO/userland/stage37|-framework Foundation -framework CoreFoundation -lobjc|bin|"
    "redwood-metal-primer|userland/redwood_metal_primer.mm|-std=c++17 -fobjc-arc|-framework Foundation -framework Metal -lobjc -lc++|bin|"
    "libannibale-metal-compat.dylib|userland/metal_compat.m|-fobjc-arc|-dynamiclib -install_name /annibale/lib/libannibale-metal-compat.dylib -framework Foundation -framework Metal -framework IOSurface -lobjc|dylib|"
    "libannibale-sharing.dylib|userland/stage56/sharing_ff_compat.c||-dynamiclib -install_name /annibale/lib/libannibale-sharing.dylib $REPO/userland/stage56/CoreUtils.tbd -framework CoreFoundation|dylib|"
    "libannibale-wallpaper.dylib|userland/stage35/inject_wallpaper_pkr110.m||-dynamiclib -install_name /annibale/lib/libannibale-wallpaper.dylib -framework Foundation -framework QuartzCore -framework CoreGraphics -lobjc|dylib|"
    "libannibale-bb-compat.dylib|userland/bb_compat.c userland/bb_compat_cxx.cpp|-I$REPO/userland -fno-exceptions -fno-rtti|-dynamiclib -install_name /annibale/lib/libannibale-bb-compat.dylib -framework CoreFoundation -Wl,-weak_library,$REPO/userland/stubs/CarrierBundleUtilities.tbd -Wl,-weak_library,$REPO/userland/stubs/libCommCenterBase.tbd|dylib|"
    "libannibale-hangwatch.dylib|userland/stage35/hangwatch_pkr110.c||-dynamiclib -install_name /annibale/lib/libannibale-hangwatch.dylib|dylib|"
    "libannibale-locationd.dylib|userland/stage35/inject_locationd_pkr110.c||-dynamiclib -install_name /annibale/lib/libannibale-locationd.dylib -lobjc|dylib|"
    "libannibale-fp26.dylib|userland/stage34/inject_fp26_pkr110.c||-dynamiclib -install_name /annibale/lib/libannibale-fp26.dylib -lobjc|dylib|"
    "libannibale-store26.dylib|userland/stage34/inject_store26_pkr110.m|-fobjc-arc|-dynamiclib -install_name /annibale/lib/libannibale-store26.dylib -framework Foundation -framework CoreFoundation -framework Security -lobjc|dylib|"
    "libannibale-camcap-compat.dylib|userland/camcap_compat.m||-dynamiclib -install_name /annibale/lib/libannibale-camcap-compat.dylib -framework Foundation -lobjc|dylib|"
    "libannibale-camapp.dylib|userland/inject_camera_app.c||-dynamiclib -install_name /annibale/lib/libannibale-camapp.dylib -framework CoreFoundation -lobjc|dylib|"
    "libannibale-vt.dylib|userland/vt_v2/iris_vt_plugin.c userland/vt_v2/iris_vt_decoder.c userland/vt_v2/iris_vt_encoder.c|-I$REPO/userland/vt_v2|-dynamiclib -install_name /annibale/lib/libannibale-vt.dylib -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework VideoToolbox|dylib|"
    "AnnibaleAudio|userland/audio_plugin.c|-I$REPO/userland -I$REPO/kernel/bsd/sys|-bundle -framework CoreFoundation|bundle|"
)

if [ "$LIST_ONLY" = "1" ]; then
    for spec in "${TARGETS[@]}"; do
        IFS='|' read -r name src _ _ kind _ <<< "$spec"
        echo "$name ($kind) <- $src"
    done
    exit 0
fi

[ -x "$CC" ] || { echo "ERROR: 未找到 clang: $CC（请先运行 build.cmd -Target deps）" >&2; exit 1; }
[ -d "$THEOS_SDK/usr/include" ] || { echo "ERROR: 未找到 iPhoneOS16.5.sdk: $THEOS_SDK（请先运行 build.cmd -Target deps）" >&2; exit 1; }
[ -n "$LD_BIN" ] || { echo "ERROR: 在 CCTOOLS=$CCTOOLS 中未找到 ARM64 Mach-O 链接器 (ld/ld64)" >&2; exit 1; }

mkdir -p "$OUT_DIR" "$OUT_DIR/obj"
TMP_LD_DIR="$OUT_DIR/.ldwrap"
mkdir -p "$TMP_LD_DIR"
ln -sf "$LD_BIN" "$TMP_LD_DIR/ld"

BASE_CFLAGS=(-target arm64e-apple-ios16.5 -isysroot "$THEOS_SDK" -O2 -Wall -Wno-deprecated-declarations -Wno-unused-function -Wno-unused-variable -Wno-format)
BASE_LDFLAGS=(-target arm64e-apple-ios16.5 -isysroot "$THEOS_SDK" -fuse-ld=ld -B"$TMP_LD_DIR" -Wl,-platform_version,ios,16.5,16.5)

LDID_BIN=""
for cand in "$CCTOOLS/ldid" "/opt/arm64e-tools/bin/ldid" "$WORK/cctools-theos/arm64e-tools/bin/ldid" "$WORK/cctools-theos/linux/iphone/bin/ldid"; do
    if [ -x "$cand" ]; then LDID_BIN="$cand"; break; fi
done
if [ -z "$LDID_BIN" ] && command -v ldid >/dev/null 2>&1; then
    LDID_BIN="$(command -v ldid)"
fi
[ -n "$LDID_BIN" ] || { echo "ERROR: 未找到 ldid 签名工具（已检查 $CCTOOLS/ldid、/opt/arm64e-tools/bin/ldid、PATH）" >&2; exit 1; }

echo "=== 正在编译 pkr110 ARM64E (PAC) iOS 26.6.2 用户态组件 ==="
echo "  编译器  : $CC / $CXX"
echo "  链接器  : $LD_BIN"
echo "  签名工具: $LDID_BIN"
echo "  SDK     : $THEOS_SDK"
echo "  目标架构: arm64e-apple-ios16.5"
echo "  输出目录: $OUT_DIR"

ok_count=0
fail_count=0

for spec in "${TARGETS[@]}"; do
    IFS='|' read -r name srcs extra_cf extra_lf kind ent_rel <<< "$spec"
    read -r -a src_arr <<< "$srcs"
    read -r -a ecf <<< "${extra_cf:-}"
    read -r -a elf <<< "${extra_lf:-}"

    missing=0
    for s in "${src_arr[@]}"; do
        if [ ! -f "$REPO/$s" ]; then
            echo "  [跳过] $name（缺失 $s）"
            missing=1
            break
        fi
    done
    [ "$missing" = "0" ] || continue

    err_log="$OUT_DIR/obj/${name}.err"
    : > "$err_log"
    bin_path="$OUT_DIR/${name}"
    echo -n "  [编译] $name ($kind) ... "

    objs=()
    compile_ok=1
    linker=("$CC")
    if [[ " ${extra_lf:-} " == *" -lc++ "* ]]; then
        linker=("$CXX" "${CXX_MODE[@]}")
    fi
    for s in "${src_arr[@]}"; do
        src_path="$REPO/$s"
        obj_name="${name}_$(echo "$s" | tr '/.' '__').o"
        obj_path="$OUT_DIR/obj/${obj_name}"
        compiler=("$CC")
        extra_lang=()
        case "$s" in
            *.cpp|*.cc|*.cxx)
                compiler=("$CXX" "${CXX_MODE[@]}")
                ;;
            *.mm)
                compiler=("$CXX" "${CXX_MODE[@]}")
                extra_lang=(-ObjC++)
                ;;
        esac
        if ! "${compiler[@]}" "${BASE_CFLAGS[@]}" "${extra_lang[@]}" "${ecf[@]}" -c "$src_path" -o "$obj_path" 2>>"$err_log"; then
            compile_ok=0
            break
        fi
        objs+=("$obj_path")
    done

    ldid_args=(-Cadhoc -S)
    if [ -n "${ent_rel:-}" ] && [ -f "$REPO/$ent_rel" ]; then
        ldid_args=(-Cadhoc "-S$REPO/$ent_rel")
    fi
    if [ "$compile_ok" = "1" ] && "${linker[@]}" "${BASE_LDFLAGS[@]}" "${objs[@]}" "${elf[@]}" -o "$bin_path" 2>>"$err_log" && \
       LD_LIBRARY_PATH="$CCTOOLS/../lib:/opt/arm64e-tools/lib:${LD_LIBRARY_PATH:-}" "$LDID_BIN" "${ldid_args[@]}" "$bin_path" >>"$err_log" 2>&1; then
        rm -f "$err_log"
        sz="$(stat -c %s "$bin_path")"
        echo "成功 (${sz} B)"
        ok_count=$((ok_count + 1))
    else
        echo "失败（详见 $err_log）"
        tail -n 12 "$err_log" | sed 's/^/       /'
        fail_count=$((fail_count + 1))
    fi
done

if [ -f "$REPO/scripts/wsl/build_anisetted_pkr110.sh" ] && [ -f "$REPO/userland/stage34/redwood_anisetted.mm" ]; then
    if REPO="$REPO" WORK="$WORK" OUT_DIR="$OUT_DIR" THEOS_SDK="$THEOS_SDK" \
       CCTOOLS="$CCTOOLS" LDID_BIN="$LDID_BIN" CC="$CC" CXX="$CXX" \
       bash "$REPO/scripts/wsl/build_anisetted_pkr110.sh"; then
        ok_count=$((ok_count + 1))
    else
        echo "  [失败] redwood_anisetted (详见 build_anisetted_pkr110.sh 输出)"
        fail_count=$((fail_count + 1))
    fi
fi

echo "=== 用户态编译汇总: 成功 ${ok_count} 个，失败 ${fail_count} 个 ==="
rm -rf "$TMP_LD_DIR"
[ "$ok_count" -gt 0 ] || exit 1
[ "$fail_count" -eq 0 ] || exit 2
