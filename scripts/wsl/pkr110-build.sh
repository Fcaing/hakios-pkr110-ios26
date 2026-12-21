#!/usr/bin/env bash
# Zero-cache capable WSL orchestrator for OnePlus Ace 5 Pro (pkr110) iOS 26.6.2 source ZIP builds.
# Env vars: REPO, WORK, TARGET (all|check|deps|xnuloader|ath12k|usbcdc|kernel|userland|uefi|ipsw|bootimg),
#           OUT_DIR, WIN_OUT_DIR, JOBS, NO_APT (0|1), FORCE_FRESH (0|1).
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
    echo "$1"
}

export XNUDEPS="${XNUDEPS:-$(pick_dir "${XNUDEPS:-}" /root/k90-port/xnu26-deps "$WORK/xnu26-deps")}"
export SRC_DEPS="${SRC_DEPS:-$(pick_dir "${SRC_DEPS:-}" /root/xnu-12377-hakios-deps "$WORK/xnu-12377-deps")}"
export CCTOOLS="${CCTOOLS:-$(pick_dir "${CCTOOLS:-}" /opt/arm64e-tools/bin "$HOME/theos/toolchain/linux/iphone/bin" "$WORK/cctools-theos/linux/iphone/bin")}"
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

say() { echo; echo "=== pkr110-build: $*"; }
die() { echo "ERROR: pkr110-build: $*" >&2; exit 1; }
have_cctools() { [ -x "$CCTOOLS/aarch64-apple-darwin-ld" ] || [ -x "$CCTOOLS/ld" ]; }

step_check() {
    say "check (REPO=$REPO, WORK=$WORK, TARGET=$TARGET, JOBS=$JOBS, FORCE_FRESH=$FORCE_FRESH)"
    echo "  XNU_CLANG_DIR = $XNU_CLANG_DIR"
    echo "  TC_HOST       = $TC_HOST ($( [ -d "$TC_HOST/bin" ] && echo OK || echo MISSING ))"
    echo "  WIFI_LX       = $REPO/wifi/lx ($( [ -d "$REPO/wifi/lx" ] && echo OK || echo MISSING ))"
    echo "  XNU_SRC       = $XNU_SRC ($( [ -d "$XNU_SRC/osfmk" ] && echo OK || echo WILL_FETCH ))"
    echo "  XNUDEPS       = $XNUDEPS ($( [ -d "$XNUDEPS" ] && echo OK || echo WILL_CREATE ))"
    echo "  SRC_DEPS      = $SRC_DEPS ($( [ -d "$SRC_DEPS/libdispatch" ] && echo OK || echo WILL_FETCH ))"
    echo "  CCTOOLS       = $CCTOOLS ($( have_cctools && echo OK || echo WILL_FETCH ))"
    echo "  THEOS_SDK     = $THEOS_SDK ($( [ -d "$THEOS_SDK/usr/include" ] && echo OK || echo WILL_FETCH ))"
    echo "  K90_KERNEL    = $K90_KERNEL ($( [ -d "$K90_KERNEL/prebuilt" ] && echo OK || echo WILL_FETCH ))"
    echo "  ATH12K_OBJ    = $ATH12K_OBJ ($( [ -f "$ATH12K_OBJ" ] && echo OK || echo WILL_BUILD ))"
    echo "  USBCDC_LIB    = $USBCDC_LIB ($( [ -f "$USBCDC_LIB" ] && echo OK || echo WILL_BUILD ))"
}

step_deps() {
    say "Bootstrapping open-source build dependencies (setup_xnu_deps.sh)"
    export WORK SRC_DEPS THEOS_SDK CCTOOLS FORCE_FRESH NO_APT JOBS
    bash "$REPO/scripts/wsl/setup_xnu_deps.sh"
    if [ ! -d "$K90_KERNEL/prebuilt" ]; then
        say "Cloning hackios-xnu-kernel (for mkbootimg.py/avbtool.py) into $K90_KERNEL"
        git clone --depth 1 https://github.com/iola1999/hackios-xnu-kernel.git "$K90_KERNEL"
    fi
    if ! have_cctools && [ -x "$WORK/cctools-theos/linux/iphone/bin/ld" ]; then
        export CCTOOLS="$WORK/cctools-theos/linux/iphone/bin"
    fi
}

step_xnuloader() {
    say "Building xnuloader (loader.efi & loader-phone.efi)"
    local shim_bin="$WORK/xl-bin"
    mkdir -p "$shim_bin"
    local c_bin="$XNU_CLANG_DIR/clang"
    [ -x "$c_bin" ] || c_bin="$(command -v clang-19 || command -v clang)"
    local l_bin="$XNU_CLANG_DIR/lld-link"
    [ -x "$l_bin" ] || l_bin="$(command -v lld-link-19 || command -v lld-link)"
    [ -x "$c_bin" ] || die "clang not found for xnuloader"
    [ -x "$l_bin" ] || die "lld-link not found for xnuloader"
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
        say "ath12k.o already present at $ATH12K_OBJ"
        return 0
    fi
    say "Building QCC2072 ath12k.o from Linux 7.0.14 + 12 .peach overlays + FreeBSD 15.1 LinuxKPI"
    export REPO WORK XNUDEPS CCTOOLS XNU_CLANG_DIR JOBS ATH12K_OBJ
    bash "$REPO/scripts/wsl/mk_ath12k_pkr110.sh"
}

step_prepare_xnu() {
    if [ -d "$XNU_SRC/osfmk" ] && [ -f "$XNU_SRC/bsd/dev/annibale/annibale_modem.c" ]; then
        say "Syncing repo kernel/ overlay into existing $XNU_SRC"
    else
        say "Cloning Apple xnu-12377.121.6 into $XNU_SRC"
        rm -rf "$XNU_SRC"
        git clone --depth 1 --branch xnu-12377.121.6 https://github.com/apple-oss-distributions/xnu.git "$XNU_SRC"
        echo 'BUILD/' >> "$XNU_SRC/.git/info/exclude"
        if [ -f "$REPO/kernel/patches/xnu26-pkr110-core.patch" ]; then
            (cd "$XNU_SRC" && git apply --whitespace=nowarn "$REPO/kernel/patches/xnu26-pkr110-core.patch")
        fi
    fi
    for sub in bsd config iokit libkern osfmk pexpert; do
        if [ -d "$REPO/kernel/$sub" ]; then
            cp -a "$REPO/kernel/$sub/." "$XNU_SRC/$sub/"
        fi
    done
}

step_usbcdc() {
    say "Building libPkr110UsbCdc.a from repo usbcdc/"
    export XNU_SRC XNUDEPS CCTOOLS XNU_CLANG_DIR
    export USBCDC_DIR="$REPO/usbcdc"
    export USBCDC_OUT_DIR="$XNUDEPS/build/usbcdc"
    local c_rec="$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json"
    if [ ! -f "$c_rec" ]; then
        die "Missing $c_rec — run kernel build first so osfmk compile record exists."
    fi
    python3 "$REPO/scripts/wsl/build_usbcdc_pkr110.py"
    cp -f "$USBCDC_OUT_DIR/libPkr110UsbCdc.a" "$OUT_DIR/libPkr110UsbCdc.a"
    ls -lh "$OUT_DIR/libPkr110UsbCdc.a"
}

step_kernel() {
    step_prepare_xnu
    have_cctools || die "Missing ARM64 Mach-O cctools at $CCTOOLS (run build.cmd -Target deps)"
    [ -f "$ATH12K_OBJ" ] || step_ath12k

    export REPO TC_HOST XNU_SRC XNUDEPS SRC_DEPS CCTOOLS THEOS_SDK ATH12K_OBJ USBCDC_LIB JOBS XNU_CLANG_DIR
    local c_rec="$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json"
    if [ ! -f "$USBCDC_LIB" ]; then
        say "Cold build: compiling kernel objects first to generate startup.o.json"
        mkdir -p "$(dirname "$USBCDC_LIB")"
        ANNIBALE_OBJECTS="$ATH12K_OBJ" bash "$REPO/scripts/wsl/build_xnu26_wsl.sh" build || true
        if [ -f "$c_rec" ]; then
            step_usbcdc
        fi
    fi

    say "Building XNU 12377.121.6 kernel (mach.development.bcm2837)"
    bash "$REPO/scripts/wsl/build_xnu26_wsl.sh" build
    cp -f "$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837" "$OUT_DIR/mach.development.bcm2837"
    ls -lh "$OUT_DIR/mach.development.bcm2837"
}

step_bootimg() {
    say "Checking inputs/ for 96 MiB AVB boot image packing"
    local fdt="${FDT_PATH:-$INPUTS_DIR/pkr110.fdt}"
    local bootshim="${BOOTSHIM_PATH:-$INPUTS_DIR/BootShim.bin}"
    local ramdisk="${RAMDISK_PATH:-$INPUTS_DIR/root-pkr110.apfs}"
    local flashboot="${FLASHBOOT_PATH:-$INPUTS_DIR/flashboot.apfs}"
    local uefi_fd="${UEFI_FD_PATH:-$INPUTS_DIR/uefi_fd.bin}"
    local base_loader="${BASE_LOADER_IMG:-$INPUTS_DIR/pkr110-boot-loader.img}"
    local mkbootimg="${MKBOOTIMG_PATH:-$K90_KERNEL/prebuilt/uefi/mkbootimg.py}"
    local avbtool="${AVBTOOL_PATH:-$K90_KERNEL/prebuilt/avb/avbtool.py}"
    local kern="$OUT_DIR/mach.development.bcm2837"
    local loader="$OUT_DIR/loader-phone.efi"

    local missing=()
    [ -f "$fdt" ] || missing+=("inputs/pkr110.fdt")
    [ -f "$bootshim" ] || missing+=("inputs/BootShim.bin")
    [ -f "$ramdisk" ] || missing+=("inputs/root-pkr110.apfs")
    [ -f "$flashboot" ] || missing+=("inputs/flashboot.apfs")
    if [ ! -f "$uefi_fd" ] && [ ! -f "$base_loader" ]; then
        missing+=("inputs/uefi_fd.bin OR inputs/pkr110-boot-loader.img")
    fi
    [ -f "$mkbootimg" ] || missing+=("mkbootimg.py (in K90_KERNEL/prebuilt/uefi/)")
    [ -f "$avbtool" ] || missing+=("avbtool.py (in K90_KERNEL/prebuilt/avb/)")
    [ -f "$kern" ] || missing+=("out/mach.development.bcm2837")
    [ -f "$loader" ] || missing+=("out/loader-phone.efi")

    if [ "${#missing[@]}" -gt 0 ]; then
        echo "  [SKIP] Boot image packing skipped (missing device-specific inputs):"
        for m in "${missing[@]}"; do echo "    - $m"; done
        echo "  Place your extracted files in inputs/ (see inputs/README.md) and run: build.cmd -Target bootimg"
        return 0
    fi

    local fd_args=()
    if [ -f "$uefi_fd" ]; then
        fd_args=(--uefi-fd "$uefi_fd")
    else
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
}

step_userland() {
    say "Building core ARM64 iOS userland binaries & libmetal_compat.dylib"
    export REPO WORK XNU_CLANG_DIR CCTOOLS THEOS_SDK TC_HOST
    OUT_DIR="$OUT_DIR/userland" bash "$REPO/scripts/wsl/build_userland_pkr110.sh"
}

step_uefi() {
    say "Building BootShim.bin (and uefi_fd.bin if phone DXE drivers exist)"
    export REPO WORK OUT_DIR XNU_CLANG_DIR
    bash "$REPO/scripts/wsl/build_uefi_pkr110.sh" --out-dir "$OUT_DIR"
    if [ -f "$OUT_DIR/BootShim.bin" ] && [ ! -f "$INPUTS_DIR/BootShim.bin" ]; then
        mkdir -p "$INPUTS_DIR"
        cp -f "$OUT_DIR/BootShim.bin" "$INPUTS_DIR/BootShim.bin"
    fi
}

step_ipsw() {
    say "Checking inputs/ for .ipsw to decrypt & unpack"
    local ipsw_file="${IPSW_PATH:-}"
    if [ -z "$ipsw_file" ]; then
        ipsw_file="$(find "$INPUTS_DIR" -maxdepth 1 -name '*.ipsw' 2>/dev/null | head -n 1 || true)"
    fi
    if [ -z "$ipsw_file" ] || [ ! -f "$ipsw_file" ]; then
        echo "  [SKIP] No .ipsw found in $INPUTS_DIR. Place your iOS 26 IPSW there or run unpack-ipsw.cmd."
        return 0
    fi
    bash "$REPO/scripts/wsl/unpack_ipsw_pkr110.sh" --ipsw "$ipsw_file" --out "$OUT_DIR/ipsw-unpacked"
}

write_sums_and_export() {
    say "Writing SHA256SUMS.txt"
    (
        cd "$OUT_DIR"
        rm -f SHA256SUMS.txt
        shopt -s nullglob
        files=(*)
        if [ "${#files[@]}" -gt 0 ]; then
            sha256sum "${files[@]}" > SHA256SUMS.txt
            cat SHA256SUMS.txt
        fi
    )
    if [ -n "$WIN_OUT_DIR" ]; then
        say "Copying artifacts to Windows output dir: $WIN_OUT_DIR"
        mkdir -p "$WIN_OUT_DIR"
        cp -f "$OUT_DIR/"* "$WIN_OUT_DIR/" 2>/dev/null || true
    fi
}

case "$TARGET" in
    check)     step_check ;;
    deps)      step_deps; step_check ;;
    xnuloader) step_check; step_xnuloader; write_sums_and_export ;;
    ath12k)    step_check; step_ath12k ;;
    usbcdc)    step_check; step_usbcdc; write_sums_and_export ;;
    kernel)    step_check; step_deps; step_kernel; write_sums_and_export ;;
    userland)  step_check; step_userland; write_sums_and_export ;;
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
                say "libPkr110UsbCdc.a updated; relinking kernel"
                step_kernel
            fi
        fi
        step_bootimg
        write_sums_and_export
        ;;
    *) die "Unknown TARGET=$TARGET" ;;
esac
