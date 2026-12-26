#!/usr/bin/env bash
# build_userland_pkr110.sh — 使用 clang/clang++ + Theos iPhoneOS16.5.sdk + ld64 编译
# 仓库 userland/ 中的全部 30 个 arm64e (PAC) iOS 26.6.2 用户态组件、兼容动态库与音频驱动。
#
# 注意: iOS 26.6.2 所有系统进程（SpringBoard/backboardd/PosterBoard/sharingd/CommCenter 等）
# 均为 arm64e 架构，注入 dylib 必须使用 -target arm64e-apple-ios16.5 编译，否则 dyld 会拒绝加载！
#
# 环境变量: REPO, OUT_DIR, XNU_CLANG_DIR, CCTOOLS, THEOS_SDK, TC_HOST, JOBS, FORCE_FRESH, NO_APT
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
OUT_DIR="${OUT_DIR:-$REPO/out/userland}"
WORK="${WORK:-$HOME/pkr110-oneclick}"
THEOS_SDK="${THEOS_SDK:-/root/theos/sdks/iPhoneOS16.5.sdk}"
CCTOOLS="${CCTOOLS:-/opt/arm64e-tools/bin}"
TC_HOST="${TC_HOST:-$REPO/toolchain/host}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 6)}"
FORCE_FRESH="${FORCE_FRESH:-0}"
NO_APT="${NO_APT:-0}"

if [ -z "${CC:-}" ] && [ ! -x "$WORK/clang24/bin/clang-24" ] && [ -f "$REPO/vendor/xnu-deps/clang24-arm64e-linux-x86_64.tar.xz" ]; then
    echo "  [内置依赖] 正在解压 arm64e PAC 编译器 (clang-24) -> $WORK/clang24 ..."
    mkdir -p "$WORK"
    tar -xJf "$REPO/vendor/xnu-deps/clang24-arm64e-linux-x86_64.tar.xz" -C "$WORK"
    chmod +x "$WORK/clang24/bin/clang-24" 2>/dev/null || true
fi

if [ -n "${CC:-}" ] && [ -x "$CC" ]; then
    CXX="${CXX:-$CC}"
    CXX_MODE=()
    case "$CXX" in
        *clang-24|*clang-24.real) CXX_MODE=(--driver-mode=g++) ;;
        *clang|*clang-[0-9]*)
            case "$CXX" in
                *++) ;;
                *) CXX_MODE=(--driver-mode=g++) ;;
            esac
            ;;
    esac
elif [ -x "$WORK/clang24/bin/clang-24" ]; then
    CC="$WORK/clang24/bin/clang-24"
    CXX="$WORK/clang24/bin/clang-24"
    CXX_MODE=(--driver-mode=g++)
elif [ -x /opt/unixnu-linux/llvm/bin/clang-24.real ]; then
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
    echo "  [警告] 未找到 clang-24，回退到 $CC（可能缺少完整 arm64e ObjC/__interpose PAC 签名！）" >&2
fi

COMPILER_ABI_TAG="clang19-fallback"
case "$CC" in
    *clang-24|*clang-24.real) COMPILER_ABI_TAG="clang24-arm64e-v1" ;;
esac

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
    "pkr_cam_probe|userland/tools/pkr_cam_probe.c|-I$REPO/kernel/bsd/sys|-lm|bin|"
    "spectra_test|userland/tools/spectra_test_pkr110.c|-I$REPO/kernel/bsd/sys||bin|"
    "camera_avtest|userland/tools/camera_avtest.m|-fobjc-arc|-framework Foundation -framework AVFoundation -framework CoreMedia -framework CoreVideo -lobjc|bin|userland/tools/camera_avtest.entitlements"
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
    "libannibale-media.dylib|userland/camera/inject_media.c userland/camera/camera_device.c userland/camera/camera_isp.c userland/camera/camera_isp_gpu.c userland/camera/cam3ad_client.c|-O3 -I$REPO/userland/camera -I$REPO/userland/cam3ad -I$REPO/userland -I$REPO/kernel/bsd/sys|-dynamiclib -install_name /annibale/lib/libannibale-media.dylib -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework IOSurface -lobjc -lMobileGestalt -Wl,-weak_library,$REPO/userland/stubs/CMCapture.tbd|dylib|"
    "libannibale-camapp.dylib|userland/inject_camera_app.c||-dynamiclib -install_name /annibale/lib/libannibale-camapp.dylib -framework CoreFoundation -lobjc|dylib|"
    "libannibale-vt.dylib|userland/vt_v2/iris_vt_plugin.c userland/vt_v2/iris_vt_decoder.c userland/vt_v2/iris_vt_encoder.c|-I$REPO/userland/vt_v2|-dynamiclib -install_name /annibale/lib/libannibale-vt.dylib -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework VideoToolbox|dylib|"
    "libannibale-appstore-corner.dylib|userland/appstore_corner_fix.c||-dynamiclib -install_name /annibale/lib/libannibale-appstore-corner.dylib -lobjc|dylib|"
    "libannibale-sb-compat.dylib|userland/sb_prox_guard.c||-dynamiclib -install_name /annibale/lib/libannibale-sb-compat.dylib -framework CoreFoundation -lobjc|dylib|"
    "libannibale-battery-health.dylib|userland/battery_health.m|-fobjc-arc -I$REPO/userland|-dynamiclib -install_name /annibale/lib/libannibale-battery-health.dylib -framework Foundation -framework CoreFoundation -lobjc|dylib|"
    "libannibale-chrono26.dylib|userland/inject_chrono26.c||-dynamiclib -install_name /annibale/lib/libannibale-chrono26.dylib -framework CoreFoundation -framework ImageIO -framework VideoToolbox -lobjc|dylib|"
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

# Deduplicated LD_LIB_PATH for cctools ld64 (libBlocksRuntime.so, libtapi.so.17, libdispatch.so)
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
cat > "$TMP_LD_DIR/ld" <<EOF
#!/usr/bin/env bash
export LD_LIBRARY_PATH="${LD_LIB_PATH}:\${LD_LIBRARY_PATH:-}"
exec "${LD_BIN}" "\$@"
EOF
chmod +x "$TMP_LD_DIR/ld"

BASE_CFLAGS=(-target arm64e-apple-ios16.5 -isysroot "$THEOS_SDK" -O2 -Wall -Wno-deprecated-declarations -Wno-unused-function -Wno-unused-variable -Wno-format)
PTRAUTH_FLAGS=()
if ! printf '' | "$CC" -target arm64e-apple-ios16.5 -dM -E -x c - 2>/dev/null | grep -q __PTRAUTH_INTRINSICS__; then
    PTRAUTH_FLAGS=(
        -fptrauth-calls -fptrauth-returns -fptrauth-intrinsics
        -fptrauth-auth-traps -fptrauth-init-fini
        -fptrauth-vtable-pointer-address-discrimination
        -fptrauth-vtable-pointer-type-discrimination
    )
    BASE_CFLAGS+=("${PTRAUTH_FLAGS[@]}")
fi
BASE_LDFLAGS=(-target arm64e-apple-ios16.5 -isysroot "$THEOS_SDK" -fuse-ld=ld -B"$TMP_LD_DIR" -Wl,-platform_version,ios,16.5,16.5)

LDID_BIN=""
for cand in "$CCTOOLS/ldid" "/opt/arm64e-tools/bin/ldid" "$WORK/cctools-theos/arm64e-tools/bin/ldid" "$WORK/cctools-theos/linux/iphone/bin/ldid"; do
    if [ -x "$cand" ]; then LDID_BIN="$cand"; break; fi
done
if [ -z "$LDID_BIN" ] && command -v ldid >/dev/null 2>&1; then
    LDID_BIN="$(command -v ldid)"
fi
[ -n "$LDID_BIN" ] || { echo "ERROR: 未找到 ldid 签名工具（已检查 $CCTOOLS/ldid、/opt/arm64e-tools/bin/ldid、PATH）" >&2; exit 1; }

if [ "$NO_APT" != "1" ] && command -v apt-get >/dev/null 2>&1 && \
   LD_LIBRARY_PATH="${LD_LIB_PATH}:${LD_LIBRARY_PATH:-}" ldd "$LDID_BIN" 2>&1 | grep -q "libplist-2.0.so.4 => not found"; then
    echo "  [修复] 检测到 ldid 缺少 libplist-2.0.so.4，正在自动安装 libplist-2.0-4..."
    SUDO=""
    [ "$(id -u)" -ne 0 ] && command -v sudo >/dev/null 2>&1 && SUDO="sudo"
    $SUDO env DEBIAN_FRONTEND=noninteractive apt-get update -qq || true
    $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends libplist-2.0-4
fi

stamp_arm64e_objs() {
    python3 - "$@" <<'PY'
import struct, sys
for p in sys.argv[1:]:
    with open(p, "r+b") as f:
        hdr = f.read(12)
        if len(hdr) == 12:
            magic, cpu, sub = struct.unpack("<III", hdr)
            if magic == 0xfeedfacf and cpu == 0x0100000c and sub == 0x00000002:
                f.seek(8)
                f.write(struct.pack("<I", 0x80000002))
PY
}

is_valid_arm64e_macho() {
    python3 - "$1" <<'PY' >/dev/null 2>&1
import struct, sys
try:
    with open(sys.argv[1], "rb") as f:
        hdr = f.read(12)
    if len(hdr) < 12:
        sys.exit(1)
    magic, cpu, sub = struct.unpack("<III", hdr)
    sys.exit(0 if (magic == 0xfeedfacf and cpu == 0x0100000c and sub == 0x80000002) else 1)
except Exception:
    sys.exit(1)
PY
}

ABI_STAMP="$OUT_DIR/.compiler_abi"
if [ "$FORCE_FRESH" != "1" ] && [ "$(cat "$ABI_STAMP" 2>/dev/null || true)" != "$COMPILER_ABI_TAG" ]; then
    echo "  [ABI 升级] 检测到旧版用户态产物（非 $COMPILER_ABI_TAG），自动触发全量重编..."
    FORCE_FRESH=1
fi

echo "=== 正在编译 pkr110 ARM64E (PAC) iOS 26.6.2 用户态组件 (JOBS=$JOBS, FORCE_FRESH=$FORCE_FRESH, ABI=$COMPILER_ABI_TAG) ==="
echo "  编译器  : $CC / $CXX${PTRAUTH_FLAGS:+ (已自动启用 -fptrauth-* 与 USR00 ABI 标记)}"
echo "  链接器  : $LD_BIN (LD_LIBRARY_PATH=$LD_LIB_PATH)"
echo "  签名工具: $LDID_BIN"
echo "  SDK     : $THEOS_SDK"
echo "  目标架构: arm64e-apple-ios16.5"
echo "  输出目录: $OUT_DIR"

export REPO OUT_DIR THEOS_SDK LDID_BIN LD_LIB_PATH CC CXX FORCE_FRESH TMP_LD_DIR
export -f stamp_arm64e_objs is_valid_arm64e_macho

ok_count=0
fail_count=0
done_count=0
total_targets=$(( ${#TARGETS[@]} + 1 ))
pids=()
names=()
statuses=()

rm -f "$OUT_DIR/obj/"*.status "$OUT_DIR/obj/"*.out

build_one() {
    local spec="$1"
    IFS='|' read -r name srcs extra_cf extra_lf kind ent_rel <<< "$spec"
    read -r -a src_arr <<< "$srcs"
    read -r -a ecf <<< "${extra_cf:-}"
    read -r -a elf <<< "${extra_lf:-}"

    local status_file="$OUT_DIR/obj/${name}.status"
    local out_file="$OUT_DIR/obj/${name}.out"
    local err_log="$OUT_DIR/obj/${name}.err"
    local bin_path="$OUT_DIR/${name}"

    local missing=0
    for s in "${src_arr[@]}"; do
        if [ ! -f "$REPO/$s" ]; then
            echo "  [跳过] $name（缺失 $s）" > "$out_file"
            echo "SKIP" > "$status_file"
            return 0
        fi
    done

    if [ "$FORCE_FRESH" != "1" ] && [ -f "$bin_path" ] && is_valid_arm64e_macho "$bin_path"; then
        local up_to_date=1
        for s in "${src_arr[@]}"; do
            if [ "$REPO/$s" -nt "$bin_path" ]; then up_to_date=0; break; fi
        done
        if [ "$up_to_date" = "1" ] && [ -n "${ent_rel:-}" ] && [ -f "$REPO/$ent_rel" ] && [ "$REPO/$ent_rel" -nt "$bin_path" ]; then
            up_to_date=0
        fi
        if [ "$up_to_date" = "1" ]; then
            local sz
            sz="$(stat -c %s "$bin_path")"
            echo "  [复用] $name ($kind) (${sz} B)" > "$out_file"
            echo "OK" > "$status_file"
            return 0
        fi
    fi

    : > "$err_log"
    local objs=()
    local compile_ok=1
    local linker=("$CC")
    if [[ " ${extra_lf:-} " == *" -lc++ "* ]]; then
        linker=("$CXX" "${CXX_MODE[@]}")
    fi
    for s in "${src_arr[@]}"; do
        local src_path="$REPO/$s"
        local obj_name="${name}_$(echo "$s" | tr '/.' '__').o"
        local obj_path="$OUT_DIR/obj/${obj_name}"
        local compiler=("$CC")
        local extra_lang=()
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

    if [ "$compile_ok" = "1" ]; then
        stamp_arm64e_objs "${objs[@]}"
    fi

    local ldid_args=(-Cadhoc -S)
    if [ -n "${ent_rel:-}" ] && [ -f "$REPO/$ent_rel" ]; then
        ldid_args=(-Cadhoc "-S$REPO/$ent_rel")
    fi
    if [ "$compile_ok" = "1" ] && "${linker[@]}" "${BASE_LDFLAGS[@]}" "${objs[@]}" "${elf[@]}" -o "$bin_path" 2>>"$err_log" && \
       LD_LIBRARY_PATH="${LD_LIB_PATH}:${LD_LIBRARY_PATH:-}" "$LDID_BIN" "${ldid_args[@]}" "$bin_path" >>"$err_log" 2>&1; then
        rm -f "$err_log"
        local sz
        sz="$(stat -c %s "$bin_path")"
        echo "  [编译] $name ($kind) ... 成功 (${sz} B)" > "$out_file"
        echo "OK" > "$status_file"
    else
        {
            echo "  [编译] $name ($kind) ... 失败（详见 $err_log）"
            tail -n 12 "$err_log" | sed 's/^/       /'
        } > "$out_file"
        echo "FAIL" > "$status_file"
    fi
}

wait_one() {
    local idx="$1"
    wait "${pids[$idx]}" || true
    local nm="${names[$idx]}"
    local st
    st="$(cat "$OUT_DIR/obj/${nm}.status" 2>/dev/null || echo FAIL)"
    cat "$OUT_DIR/obj/${nm}.out" 2>/dev/null || true
    rm -f "$OUT_DIR/obj/${nm}.status" "$OUT_DIR/obj/${nm}.out"
    done_count=$((done_count + 1))
    local pct=$(( 30 + done_count * 20 / total_targets ))
    echo "[PROGRESS] ${pct} | 用户态编译 (${done_count}/${total_targets}): ${nm}"
    case "$st" in
        OK) ok_count=$((ok_count + 1)) ;;
        SKIP) ;;
        *) fail_count=$((fail_count + 1)) ;;
    esac
}

echo "[PROGRESS] 30 | 用户态编译: 正在并行编译 ${#TARGETS[@]} 个 arm64e 组件 (JOBS=$JOBS)..."
next_wait=0
active=0
for spec in "${TARGETS[@]}"; do
    IFS='|' read -r name _ _ _ _ _ <<< "$spec"
    build_one "$spec" &
    pids+=("$!")
    names+=("$name")
    active=$((active + 1))
    if [ "$active" -ge "$JOBS" ]; then
        wait_one "$next_wait"
        next_wait=$((next_wait + 1))
        active=$((active - 1))
    fi
done
while [ "$next_wait" -lt "${#pids[@]}" ]; do
    wait_one "$next_wait"
    next_wait=$((next_wait + 1))
done

if [ -f "$REPO/scripts/wsl/build_anisetted_pkr110.sh" ] && [ -f "$REPO/userland/stage34/redwood_anisetted.mm" ]; then
    if REPO="$REPO" WORK="$WORK" OUT_DIR="$OUT_DIR" THEOS_SDK="$THEOS_SDK" \
       CCTOOLS="$CCTOOLS" LDID_BIN="$LDID_BIN" CC="$CC" CXX="$CXX" \
       FORCE_FRESH="$FORCE_FRESH" JOBS="$JOBS" LD_LIB_PATH="$LD_LIB_PATH" \
       bash "$REPO/scripts/wsl/build_anisetted_pkr110.sh"; then
        ok_count=$((ok_count + 1))
    else
        echo "  [失败] redwood_anisetted (详见 build_anisetted_pkr110.sh 输出)"
        fail_count=$((fail_count + 1))
    fi
fi

if [ -f "$REPO/scripts/wsl/build_cam3ad_pkr110.sh" ] && [ -f "$REPO/userland/cam3ad/cam3ad_main.c" ]; then
    if REPO="$REPO" WORK="$WORK" OUT_DIR="$OUT_DIR" THEOS_SDK="$THEOS_SDK" \
       CCTOOLS="$CCTOOLS" LDID_BIN="$LDID_BIN" CC="$CC" LD_LIB_PATH="$LD_LIB_PATH" \
       bash "$REPO/scripts/wsl/build_cam3ad_pkr110.sh"; then
        ok_count=$((ok_count + 1))
    else
        echo "  [失败] cam3ad (详见 build_cam3ad_pkr110.sh 输出)"
        fail_count=$((fail_count + 1))
    fi
fi

echo "[PROGRESS] 54 | 用户态编译完成 (成功 ${ok_count}，失败 ${fail_count})"
echo "=== 用户态编译汇总: 成功 ${ok_count} 个，失败 ${fail_count} 个 ==="
rm -rf "$TMP_LD_DIR"
[ "$ok_count" -gt 0 ] || exit 1
[ "$fail_count" -eq 0 ] || exit 2
printf '%s\n' "$COMPILER_ABI_TAG" > "$ABI_STAMP"
