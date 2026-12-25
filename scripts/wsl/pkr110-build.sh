#!/usr/bin/env bash
# 一加 Ace 5 Pro (pkr110) iOS 26.6.2 零缓存 WSL 构建编排脚本
# 环境变量: REPO, WORK, TARGET (all|check|deps|xnuloader|ath12k|usbcdc|kernel|userland|uefi|ipsw|bootimg),
#           OUT_DIR, WIN_OUT_DIR, JOBS, NO_APT (0|1), FORCE_FRESH (0|1)
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
WORK="${WORK:-$HOME/pkr110-oneclick}"
OUT_DIR="${OUT_DIR:-$WORK/out}"
WIN_OUT_DIR="${WIN_OUT_DIR:-}"
TARGET="${TARGET:-all}"
NO_APT="${NO_APT:-0}"
FORCE_FRESH="${FORCE_FRESH:-0}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 8)}"

[ -f "$REPO/pkr110-build.conf" ] && { set -a; source "$REPO/pkr110-build.conf"; set +a; }

pick_dir() {
    local var_val="$1"; shift
    if [ -n "$var_val" ] && [ -e "$var_val" ]; then echo "$var_val"; return; fi
    if [ "$FORCE_FRESH" != "1" ]; then
        for c in "$@"; do
            if [ -e "$c" ]; then echo "$c"; return; fi
        done
    fi
    echo "${!#}"
}

export XNUDEPS="${XNUDEPS:-$(pick_dir "${XNUDEPS:-}" /root/k90-port/xnu26-deps "$WORK/xnu26-deps")}"
export SRC_DEPS="${SRC_DEPS:-$(pick_dir "${SRC_DEPS:-}" /root/xnu-12377-hakios-deps "$WORK/xnu-12377-deps")}"
export CCTOOLS="${CCTOOLS:-$(pick_dir "${CCTOOLS:-}" /opt/arm64e-tools/bin "$HOME/theos/toolchain/linux/iphone/bin" "$WORK/cctools-theos/linux/iphone/bin" "$WORK/cctools-theos/arm64e-tools/bin")}"
export K90_KERNEL="${K90_KERNEL:-$(pick_dir "${K90_KERNEL:-}" /root/k90-port/hackios-xnu-kernel /root/refs/hackios-redmi-k90-annibale/hackios-xnu-kernel "$WORK/hackios-xnu-kernel")}"
export THEOS_SDK="${THEOS_SDK:-$(pick_dir "${THEOS_SDK:-}" /root/theos/sdks/iPhoneOS16.5.sdk "$HOME/theos/sdks/iPhoneOS16.5.sdk" "$WORK/theos/sdks/iPhoneOS16.5.sdk")}"
export ATH12K_OBJ="${ATH12K_OBJ:-$(pick_dir "${ATH12K_OBJ:-}" "$K90_KERNEL/xnu-deps/build/ath12k/out/ath12k.o" "$WORK/ath12k-build/out/ath12k.o")}"
export USBCDC_LIB="${USBCDC_LIB:-$XNUDEPS/build/usbcdc/libPkr110UsbCdc.a}"
export TC_HOST="${TC_HOST:-$REPO/toolchain/host}"

if [ -z "${XNU_SRC:-}" ]; then
    if [ "$FORCE_FRESH" != "1" ] && [ -d "/root/k90-port/xnu26-pkr110/osfmk" ]; then
        export XNU_SRC="/root/k90-port/xnu26-pkr110"
    else
        export XNU_SRC="$WORK/xnu26-pkr110"
    fi
fi

if [ -z "${XNU_CLANG_DIR:-}" ]; then
    if [ -x /usr/lib/llvm-19/bin/clang ]; then
        export XNU_CLANG_DIR=/usr/lib/llvm-19/bin
    elif command -v clang-19 >/dev/null 2>&1; then
        export XNU_CLANG_DIR="$(dirname "$(command -v clang-19)")"
    else
        export XNU_CLANG_DIR="$(dirname "$(command -v clang || echo /usr/bin/clang)")"
    fi
fi

INPUTS_DIR="${INPUTS_DIR:-$REPO/inputs}"
mkdir -p "$WORK" "$OUT_DIR"

say() { echo; echo "=== pkr110 构建: $*"; }
die() { echo "ERROR: pkr110 构建: $*" >&2; exit 1; }
have_cctools() { [ -x "$CCTOOLS/aarch64-apple-darwin-ld" ] || [ -x "$CCTOOLS/ld" ]; }

step_check() {
    say "环境检查 (REPO=$REPO, WORK=$WORK, TARGET=$TARGET, JOBS=$JOBS, FORCE_FRESH=$FORCE_FRESH)"
    echo "  XNU_CLANG_DIR = $XNU_CLANG_DIR"
    echo "  TC_HOST       = $TC_HOST ($( [ -d "$TC_HOST/bin" ] && echo 已就绪 || echo 缺失 ))"
    echo "  WIFI_LX       = $REPO/wifi/lx ($( [ -d "$REPO/wifi/lx" ] && echo 已就绪 || echo 缺失 ))"
    echo "  XNU_SRC       = $XNU_SRC ($( [ -d "$XNU_SRC/osfmk" ] && echo 已就绪 || echo 将自动克隆 ))"
    echo "  XNUDEPS       = $XNUDEPS ($( [ -d "$XNUDEPS" ] && echo 已就绪 || echo 将自动创建 ))"
    echo "  SRC_DEPS      = $SRC_DEPS ($( [ -d "$SRC_DEPS/libdispatch" ] && echo 已就绪 || echo 将自动拉取 ))"
    echo "  CCTOOLS       = $CCTOOLS ($( have_cctools && echo 已就绪 || echo 将自动下载 ))"
    echo "  THEOS_SDK     = $THEOS_SDK ($( [ -d "$THEOS_SDK/usr/include" ] && echo 已就绪 || echo 将自动拉取 ))"
    if [ -f "$REPO/vendor/bootimg-tools/mkbootimg.py" ] && [ -f "$REPO/vendor/bootimg-tools/avbtool.py" ]; then
        echo "  K90_KERNEL    = 内置 vendor/bootimg-tools (已就绪，无需克隆)"
    else
        echo "  K90_KERNEL    = $K90_KERNEL ($( [ -d "$K90_KERNEL/prebuilt" ] && echo 已就绪 || echo 将自动克隆 ))"
    fi
    echo "  ATH12K_OBJ    = $ATH12K_OBJ ($( [ -f "$ATH12K_OBJ" ] && echo 已就绪 || echo 将自动编译 ))"
    echo "  USBCDC_LIB    = $USBCDC_LIB ($( [ -f "$USBCDC_LIB" ] && echo 已就绪 || echo 将自动编译 ))"
}

step_deps() {
    local prog="${1:-69}"
    echo "[PROGRESS] ${prog} | 依赖准备: 正在校验/安装构建依赖与工具链..."
    say "准备开源构建依赖（scripts/wsl/setup_xnu_deps.sh）"
    export REPO WORK SRC_DEPS THEOS_SDK CCTOOLS FORCE_FRESH NO_APT JOBS
    bash "$REPO/scripts/wsl/setup_xnu_deps.sh"
    if [ -f "$REPO/vendor/bootimg-tools/mkbootimg.py" ] && [ -f "$REPO/vendor/bootimg-tools/avbtool.py" ]; then
        echo "  [内置] 已就绪 mkbootimg.py 与 avbtool.py（vendor/bootimg-tools/，无需克隆 hackios-xnu-kernel）"
    elif [ ! -d "$K90_KERNEL/prebuilt" ]; then
        say "正在克隆 hackios-xnu-kernel（用于 mkbootimg.py / avbtool.py）-> $K90_KERNEL"
        git clone --depth 1 https://github.com/iola1999/hackios-xnu-kernel.git "$K90_KERNEL"
    fi
    if ! have_cctools && [ -x "$WORK/cctools-theos/arm64e-tools/bin/ld" ]; then
        export CCTOOLS="$WORK/cctools-theos/arm64e-tools/bin"
    elif ! have_cctools && [ -x "$WORK/cctools-theos/linux/iphone/bin/ld" ]; then
        export CCTOOLS="$WORK/cctools-theos/linux/iphone/bin"
    fi
}

step_xnuloader() {
    echo "[PROGRESS] 70 | xnuloader: 正在编译 loader.efi 与 loader-phone.efi..."
    say "正在编译 xnuloader（loader.efi 与 loader-phone.efi）"
    local shim_bin="$WORK/xl-bin"
    mkdir -p "$shim_bin"
    local c_bin="$XNU_CLANG_DIR/clang"
    [ -x "$c_bin" ] || c_bin="$(command -v clang-19 || command -v clang)"
    local l_bin="$XNU_CLANG_DIR/lld-link"
    [ -x "$l_bin" ] || l_bin="$(command -v lld-link-19 || command -v lld-link)"
    [ -x "$c_bin" ] || die "未找到编译 xnuloader 所需的 clang"
    [ -x "$l_bin" ] || die "未找到编译 xnuloader 所需的 lld-link"
    ln -sf "$c_bin" "$shim_bin/clang"
    ln -sf "$l_bin" "$shim_bin/lld-link"
    (
        export PATH="$shim_bin:$XNU_CLANG_DIR:$PATH"
        export LOADER_VERSION="${LOADER_VERSION:-pkr110-58i}"
        cd "$REPO/xnuloader"
        bash ./build.sh
        EXTRA_CFLAGS="-DDIRECT_PHONE_PLAT" bash ./build.sh
        cp -f loader.efi loader-phone.efi "$OUT_DIR/"
    )
    ls -lh "$OUT_DIR/loader.efi" "$OUT_DIR/loader-phone.efi"
}

step_ath12k() {
    if [ "$FORCE_FRESH" != "1" ] && [ -f "$ATH12K_OBJ" ]; then
        echo "[PROGRESS] 77 | ath12k: 复用已有 QCC2072 Wi-Fi 7 驱动"
        say "检测到已有 ath12k.o: $ATH12K_OBJ"
        return 0
    fi
    echo "[PROGRESS] 71 | ath12k: 正在准备 QCC2072 Wi-Fi 7 驱动..."
    say "正在编译 QCC2072 ath12k.o（Linux 7.0.14 + 12 个 .peach 补丁 + FreeBSD 15.1 LinuxKPI）"
    export REPO WORK XNUDEPS CCTOOLS XNU_CLANG_DIR JOBS ATH12K_OBJ
    bash "$REPO/scripts/wsl/mk_ath12k_pkr110.sh"
}

step_prepare_xnu() {
    if [ -d "$XNU_SRC/osfmk" ] && [ -f "$XNU_SRC/bsd/dev/annibale/annibale_modem.c" ]; then
        say "正在将仓库 kernel/ 覆盖层同步到已有 $XNU_SRC"
    elif [ -f "$REPO/vendor/xnu-deps/xnu-12377.121.6-base.tar.xz" ]; then
        say "从仓库内置 vendor/ 解压 Apple xnu-12377.121.6 基础源码树 -> $XNU_SRC"
        rm -rf "$XNU_SRC"
        mkdir -p "$XNU_SRC"
        tar -xJf "$REPO/vendor/xnu-deps/xnu-12377.121.6-base.tar.xz" -C "$XNU_SRC"
    else
        say "正在克隆 Apple xnu-12377.121.6 到 $XNU_SRC"
        rm -rf "$XNU_SRC"
        git clone --depth 1 --branch xnu-12377.121.6 https://github.com/apple-oss-distributions/xnu.git "$XNU_SRC"
        echo 'BUILD/' >> "$XNU_SRC/.git/info/exclude"
        if [ -f "$REPO/kernel/patches/xnu26-pkr110-core.patch" ]; then
            (cd "$XNU_SRC" && git apply --whitespace=nowarn "$REPO/kernel/patches/xnu26-pkr110-core.patch")
        fi
    fi
    # Idempotent positive fsid fix for APFS (a3bce81: prevents negative st_dev / Cocoa 4097)
    if [ -f "$XNU_SRC/bsd/vfs/vfs_conf.c" ] && grep -q '0x61706673' "$XNU_SRC/bsd/vfs/vfs_conf.c"; then
        python3 - "$XNU_SRC/bsd/vfs/vfs_conf.c" <<'PYEOF'
import sys
fp = sys.argv[1]
s = open(fp).read()
s = s.replace('FT_RAMFS   = 0x72616D66,', 'FT_RAMFS   = 24,')
s = s.replace('FT_APFS    = 0x61706673', 'FT_APFS    = 25')
s = s.replace('int fstypenumstart = FT_BINDFS + 1;', 'int fstypenumstart = FT_APFS + 1;')
open(fp, 'w').write(s)
PYEOF
        say "已应用 APFS 正数 fsid 修复 (FT_RAMFS=24, FT_APFS=25)"
    fi
    # Idempotent Wave-56 2-strike background CPUMON thermal guard (nx789j v77)
    if [ -f "$REPO/kernel/patches/cpumon-bg-fatal-w56.patch" ] && [ -f "$XNU_SRC/osfmk/kern/thread.c" ] && ! grep -q 'Wave-56:' "$XNU_SRC/osfmk/kern/thread.c"; then
        if (cd "$XNU_SRC" && git apply --whitespace=nowarn "$REPO/kernel/patches/cpumon-bg-fatal-w56.patch" 2>/dev/null || patch -s --no-backup-if-mismatch -p1 < "$REPO/kernel/patches/cpumon-bg-fatal-w56.patch"); then
            say "已应用 2-strike 后台 CPUMON 温控守护 (cpumon-bg-fatal-w56.patch)"
        else
            say "[警告] cpumon-bg-fatal-w56.patch 应用未成功，跳过"
        fi
    fi
    for sub in bsd config iokit libkern osfmk pexpert; do
        if [ -d "$REPO/kernel/$sub" ]; then
            cp -a "$REPO/kernel/$sub/." "$XNU_SRC/$sub/"
        fi
    done
}

step_usbcdc() {
    echo "[PROGRESS] 93 | usbcdc: 正在编译 Dual-CDC USB 静态库 libPkr110UsbCdc.a..."
    say "正在编译 Dual-CDC USB 静态库 libPkr110UsbCdc.a"
    export XNU_SRC XNUDEPS CCTOOLS XNU_CLANG_DIR
    export USBCDC_DIR="$REPO/usbcdc"
    export USBCDC_OUT_DIR="$XNUDEPS/build/usbcdc"
    local c_rec="$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json"
    if [ ! -f "$c_rec" ]; then
        die "缺少 $c_rec —— 请先执行内核编译以生成 osfmk 编译记录。"
    fi
    python3 "$REPO/scripts/wsl/build_usbcdc_pkr110.py"
    cp -f "$USBCDC_OUT_DIR/libPkr110UsbCdc.a" "$OUT_DIR/libPkr110UsbCdc.a"
    ls -lh "$OUT_DIR/libPkr110UsbCdc.a"
}

step_kernel() {
    step_prepare_xnu
    have_cctools || die "缺少 ARM64 Mach-O cctools ($CCTOOLS)，请先运行 build.cmd -Target deps"
    [ -f "$ATH12K_OBJ" ] || step_ath12k

    export REPO TC_HOST XNU_SRC XNUDEPS SRC_DEPS CCTOOLS THEOS_SDK ATH12K_OBJ USBCDC_LIB JOBS XNU_CLANG_DIR
    local c_rec="$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json"
    if [ ! -f "$USBCDC_LIB" ]; then
        say "冷构建：先编译内核目标文件以生成 startup.o.json，随后构建 libPkr110UsbCdc.a"
        mkdir -p "$(dirname "$USBCDC_LIB")"
        ANNIBALE_OBJECTS="$ATH12K_OBJ" XNU_PASS1_ALLOW_LINK_FAIL=1 bash "$REPO/scripts/wsl/build_xnu26_wsl.sh" build || true
        if [ -f "$c_rec" ]; then
            step_usbcdc
        fi
    fi

    say "正在编译 XNU 12377.121.6 内核（mach.development.bcm2837）"
    echo "[PROGRESS] 78 | 内核: 正在编译 XNU 12377.121.6 (mach.development.bcm2837)..."
    bash "$REPO/scripts/wsl/build_xnu26_wsl.sh" build
    cp -f "$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837" "$OUT_DIR/mach.development.bcm2837"
    ls -lh "$OUT_DIR/mach.development.bcm2837"
    echo "[PROGRESS] 92 | 内核: XNU 编译完成"
}

step_bootimg() {
    echo "[PROGRESS] 95 | 打包镜像: 正在生成 96 MiB AVB 启动镜像..."
    say "正在检查 inputs/ 以打包 96 MiB AVB 启动镜像"
    local fdt="${FDT_PATH:-$INPUTS_DIR/pkr110.fdt}"
    local bootshim="${BOOTSHIM_PATH:-}"
    if [ -z "$bootshim" ] || [ ! -f "$bootshim" ]; then
        for c in "$INPUTS_DIR/BootShim.bin" "$OUT_DIR/BootShim.bin"; do
            if [ -f "$c" ]; then bootshim="$c"; break; fi
        done
    fi

    local ramdisk="${RAMDISK_PATH:-}"
    if [ -z "$ramdisk" ] || [ ! -f "$ramdisk" ]; then
        local rd_cands=("$INPUTS_DIR/ramdisk-pkr110.apfs" "$INPUTS_DIR/root-ramdisk.apfs" "$INPUTS_DIR/root-pkr110.apfs" "$OUT_DIR/ramdisk-pkr110.apfs")
        for c in "${rd_cands[@]}"; do
            if [ -f "$c" ]; then
                local rsz
                rsz="$(stat -c %s "$c")"
                if [ "$rsz" -lt 52428800 ]; then
                    ramdisk="$c"
                    break
                elif [ "$c" = "$INPUTS_DIR/root-pkr110.apfs" ]; then
                    echo "  [提示] $c 体积为 $((rsz / 1048576)) MiB（大于 50 MiB），它是 UFS darwin 系统镜像而非 md0 启动 ramdisk。"
                fi
            fi
        done
    fi

    local flashboot="${FLASHBOOT_PATH:-}"
    if [ -z "$flashboot" ] || [ ! -f "$flashboot" ]; then
        for c in "$INPUTS_DIR/flashboot.apfs" "$OUT_DIR/flashboot.apfs"; do
            if [ -f "$c" ]; then flashboot="$c"; break; fi
        done
    fi

    if [ -z "$ramdisk" ] || [ ! -f "$ramdisk" ] || [ -z "$flashboot" ] || [ ! -f "$flashboot" ]; then
        say "未检测到 ramdisk-pkr110.apfs 或 flashboot.apfs，正在自动组装..."
        step_ramdisk || true
        [ -f "$OUT_DIR/ramdisk-pkr110.apfs" ] && ramdisk="$OUT_DIR/ramdisk-pkr110.apfs"
        [ -f "$OUT_DIR/flashboot.apfs" ] && flashboot="$OUT_DIR/flashboot.apfs"
    fi

    local uefi_fd="${UEFI_FD_PATH:-}"
    if [ -z "$uefi_fd" ] || [ ! -f "$uefi_fd" ]; then
        for c in "$INPUTS_DIR/uefi_fd.bin" "$OUT_DIR/uefi_fd.bin" "$WORK/cache/uefi_fd.bin"; do
            if [ -f "$c" ]; then uefi_fd="$c"; break; fi
        done
    fi
    if { [ -z "$uefi_fd" ] || [ ! -f "$uefi_fd" ]; } && [ ! -f "${BASE_LOADER_IMG:-$INPUTS_DIR/pkr110-boot-loader.img}" ]; then
        if ls "$INPUTS_DIR/phone-pull/partitions"/uefi_*.img >/dev/null 2>&1; then
            say "未检测到 uefi_fd.bin，正在自动从手机 UEFI 分区冷编译 Mu-Silicium..."
            step_uefi || true
            [ -f "$OUT_DIR/uefi_fd.bin" ] && uefi_fd="$OUT_DIR/uefi_fd.bin"
        fi
    fi
    local base_loader="${BASE_LOADER_IMG:-$INPUTS_DIR/pkr110-boot-loader.img}"
    local mkbootimg="${MKBOOTIMG_PATH:-}"
    if [ -z "$mkbootimg" ] || [ ! -f "$mkbootimg" ]; then
        for c in "$REPO/vendor/bootimg-tools/mkbootimg.py" "$K90_KERNEL/prebuilt/uefi/mkbootimg.py"; do
            if [ -f "$c" ]; then mkbootimg="$c"; break; fi
        done
    fi
    local avbtool="${AVBTOOL_PATH:-}"
    if [ -z "$avbtool" ] || [ ! -f "$avbtool" ]; then
        for c in "$REPO/vendor/bootimg-tools/avbtool.py" "$K90_KERNEL/prebuilt/avb/avbtool.py"; do
            if [ -f "$c" ]; then avbtool="$c"; break; fi
        done
    fi
    local kern="$OUT_DIR/mach.development.bcm2837"
    local loader="$OUT_DIR/loader-phone.efi"

    local missing=()
    [ -f "$fdt" ] || missing+=("inputs/pkr110.fdt（可通过 pull-phone.cmd 只读提取）")
    [ -n "$bootshim" ] && [ -f "$bootshim" ] || missing+=("inputs/BootShim.bin（可通过 build.cmd -Target uefi 自动生成）")
    [ -n "$ramdisk" ] && [ -f "$ramdisk" ] || missing+=("inputs/ramdisk-pkr110.apfs（<50 MiB 的 md0 启动 ramdisk，勿与 15 GiB UFS 镜像混淆）")
    [ -n "$flashboot" ] && [ -f "$flashboot" ] || missing+=("inputs/flashboot.apfs")
    if { [ -z "$uefi_fd" ] || [ ! -f "$uefi_fd" ]; } && [ ! -f "$base_loader" ]; then
        missing+=("inputs/uefi_fd.bin 或 inputs/pkr110-boot-loader.img")
    fi
    [ -f "$mkbootimg" ] || missing+=("mkbootimg.py（位于 K90_KERNEL/prebuilt/uefi/）")
    [ -f "$avbtool" ] || missing+=("avbtool.py（位于 K90_KERNEL/prebuilt/avb/）")
    [ -f "$kern" ] || missing+=("out/mach.development.bcm2837")
    [ -f "$loader" ] || missing+=("out/loader-phone.efi")

    if [ "${#missing[@]}" -gt 0 ]; then
        echo "  [跳过] 暂未打包启动镜像（缺少以下设备专有输入文件）："
        for m in "${missing[@]}"; do echo "    - $m"; done
        echo "  请将合法提取的文件放入 inputs/（详见 inputs/README.md），然后执行: build.cmd -Target bootimg"
        return 0
    fi

    echo "  使用 FDT      : $fdt"
    echo "  使用 BootShim : $bootshim"
    echo "  使用 Ramdisk  : $ramdisk"
    echo "  使用 Flashboot: $flashboot"
    local fd_args=()
    if [ -n "$uefi_fd" ] && [ -f "$uefi_fd" ]; then
        echo "  使用 UEFI FD  : $uefi_fd"
        fd_args=(--uefi-fd "$uefi_fd")
    else
        echo "  使用 BaseLoad : $base_loader"
        fd_args=(--base-loader-img "$base_loader")
    fi
    python3 "$REPO/scripts/wsl/pack_boot_stage58i.py" \
        --kernel "$kern" \
        --loader-phone "$loader" \
        --ramdisk "$ramdisk" \
        --flashboot "$flashboot" \
        --fdt "$fdt" \
        --bootshim "$bootshim" \
        "${fd_args[@]}" \
        --mkbootimg "$mkbootimg" \
        --avbtool "$avbtool" \
        --out-dir "$OUT_DIR" \
        --clang "$XNU_CLANG_DIR/clang" \
        ${EXTRA_CMDLINE:+--extra-cmdline "$EXTRA_CMDLINE"}
    printf 'stage58i-clang24-arm64e-v1\n' > "$OUT_DIR/build-abi.ver"
}

step_ramdisk() {
    echo "[PROGRESS] 55 | Ramdisk: 正在组装 32 MiB 启动 ramdisk-pkr110.apfs..."
    say "正在自动组装 32 MiB 启动 ramdisk-pkr110.apfs 与获取 flashboot.apfs"
    local ipsw_dir="${IPSW_UNPACKED_DIR:-$WORK/ipsw-unpacked}"
    local pull_dir="${PHONE_PULL_DIR:-$INPUTS_DIR/phone-pull}"
    local ul_dir="${OUT_DIR}/userland"
    local args=(--repo "$REPO" --work "$WORK" --out-dir "$OUT_DIR" --ipsw-dir "$ipsw_dir" --phone-pull "$pull_dir")
    [ -d "$ul_dir" ] && args+=(--userland-dir "$ul_dir")
    [ "$FORCE_FRESH" = "1" ] && args+=(--force-fresh)
    python3 -u "$REPO/scripts/wsl/build_ramdisk_pkr110.py" "${args[@]}"
    echo "[PROGRESS] 68 | Ramdisk: 32 MiB 启动 ramdisk 与 flashboot.apfs 就绪"
}

step_userland() {
    echo "[PROGRESS] 30 | 用户态: 正在编译 30 个 arm64e iOS 26.6.2 用户态组件..."
    say "正在编译核心 ARM64 iOS 用户态工具与 libmetal_compat.dylib"
    export REPO WORK XNU_CLANG_DIR CCTOOLS THEOS_SDK TC_HOST JOBS FORCE_FRESH NO_APT
    OUT_DIR="$OUT_DIR/userland" bash "$REPO/scripts/wsl/build_userland_pkr110.sh"
}

step_uefi() {
    echo "[PROGRESS] 5 | UEFI: 正在编译 BootShim.bin 与 Mu-Silicium uefi_fd.bin..."
    say "正在编译 BootShim.bin（存在手机 DXE 驱动时同时编译 uefi_fd.bin）"
    export REPO WORK OUT_DIR XNU_CLANG_DIR
    bash "$REPO/scripts/wsl/build_uefi_pkr110.sh" --out-dir "$OUT_DIR"
    if [ -f "$OUT_DIR/BootShim.bin" ] && [ ! -f "$INPUTS_DIR/BootShim.bin" ]; then
        mkdir -p "$INPUTS_DIR"
        cp -f "$OUT_DIR/BootShim.bin" "$INPUTS_DIR/BootShim.bin"
    fi
}

step_ipsw() {
    say "正在检查 inputs/ 中是否存在待解密解包的 .ipsw 文件"
    local ipsw_file="${IPSW_PATH:-}"
    if [ -z "$ipsw_file" ]; then
        ipsw_file="$(find "$INPUTS_DIR" -maxdepth 1 -name '*.ipsw' 2>/dev/null | head -n 1 || true)"
    fi
    if [ -z "$ipsw_file" ] || [ ! -f "$ipsw_file" ]; then
        echo "  [跳过] 在 $INPUTS_DIR 中未找到 .ipsw。请将合法获取的 iOS 26 IPSW 放入该目录，或直接运行 unpack-ipsw.cmd。"
        return 0
    fi
    bash "$REPO/scripts/wsl/unpack_ipsw_pkr110.sh" --ipsw "$ipsw_file" --out "$OUT_DIR/ipsw-unpacked"
}

write_sums_and_export() {
    echo "[PROGRESS] 99 | 导出产物: 正在生成 SHA256SUMS.txt 并复制到 Windows out\\..."
    say "正在生成 SHA256SUMS.txt"
    (
        cd "$OUT_DIR"
        rm -f SHA256SUMS.txt
        shopt -s nullglob
        files=()
        for f in *; do
            [ -f "$f" ] && files+=("$f")
        done
        if [ "${#files[@]}" -gt 0 ]; then
            sha256sum "${files[@]}" > SHA256SUMS.txt
            cat SHA256SUMS.txt
        fi
    )
    if [ -n "$WIN_OUT_DIR" ]; then
        say "正在复制构建产物到 Windows 输出目录: $WIN_OUT_DIR"
        mkdir -p "$WIN_OUT_DIR"
        for f in "$OUT_DIR/"*; do
            [ -f "$f" ] && cp -f "$f" "$WIN_OUT_DIR/"
        done
        if [ -d "$OUT_DIR/userland" ]; then
            mkdir -p "$WIN_OUT_DIR/userland"
            for uf in "$OUT_DIR/userland/"*; do
                [ -f "$uf" ] && cp -f "$uf" "$WIN_OUT_DIR/userland/"
            done
        fi
    fi
    echo "[PROGRESS] 100 | 构建与产物导出完成"
}

case "$TARGET" in
    check)     step_check ;;
    deps)      step_deps; step_check ;;
    xnuloader) step_check; step_xnuloader; write_sums_and_export ;;
    ath12k)    step_check; step_ath12k ;;
    usbcdc)    step_check; step_usbcdc; write_sums_and_export ;;
    kernel)    step_check; step_deps; step_kernel; write_sums_and_export ;;
    userland)  step_check; step_userland; write_sums_and_export ;;
    ramdisk)   step_check; step_ramdisk; write_sums_and_export ;;
    uefi)      step_check; step_uefi; write_sums_and_export ;;
    ipsw)      step_ipsw ;;
    bootimg)   step_bootimg; write_sums_and_export ;;
    all)
        step_check
        step_deps
        step_xnuloader
        step_ath12k
        step_kernel
        if [ -f "$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json" ]; then
            prev_sha=""
            [ -f "$USBCDC_LIB" ] && prev_sha="$(sha256sum "$USBCDC_LIB" | awk '{print $1}')"
            step_usbcdc
            new_sha="$(sha256sum "$USBCDC_LIB" | awk '{print $1}')"
            if [ "$prev_sha" != "$new_sha" ]; then
                say "libPkr110UsbCdc.a 已更新，正在重新链接内核"
                step_kernel
            fi
        fi
        step_bootimg
        write_sums_and_export
        ;;
    full)
        step_check
        step_deps 4
        step_uefi
        step_userland
        step_ramdisk
        step_xnuloader
        step_ath12k
        step_kernel
        if [ -f "$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json" ]; then
            prev_sha=""
            [ -f "$USBCDC_LIB" ] && prev_sha="$(sha256sum "$USBCDC_LIB" | awk '{print $1}')"
            step_usbcdc
            new_sha="$(sha256sum "$USBCDC_LIB" | awk '{print $1}')"
            if [ "$prev_sha" != "$new_sha" ]; then
                say "libPkr110UsbCdc.a 已更新，正在重新链接内核"
                step_kernel
            fi
        fi
        step_bootimg
        write_sums_and_export
        ;;
    *) die "未知构建目标 TARGET=$TARGET" ;;
esac
