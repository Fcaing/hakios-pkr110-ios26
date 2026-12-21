#!/usr/bin/env bash
set -euo pipefail

export XNU_SRC="${XNU_SRC:-/root/k90-port/xnu26-pkr110}"
export XNUDEPS="${XNUDEPS:-/root/k90-port/xnu26-deps}"
SRC_DEPS="${SRC_DEPS:-/root/xnu-12377-hakios-deps}"
CCTOOLS="${CCTOOLS:-/opt/arm64e-tools/bin}"
CCTOOLS_LIB="${CCTOOLS_LIB:-$(dirname "$CCTOOLS")/lib}"
HAKIOS_DIR="${HAKIOS_DIR:-/root/hakios}"
THEOS_SDK="${THEOS_SDK:-/root/theos/sdks/iPhoneOS16.5.sdk}"
export LD_LIBRARY_PATH="${CCTOOLS_LIB}:${LD_LIBRARY_PATH:-}"
export XNU_SDK_VERSION="${XNU_SDK_VERSION:-16.5}"
export XNU_SDK_PATH="${XNU_SDK_PATH:-$XNUDEPS/sdk/iPhoneOS16.5.xnu.sdk}"
export XNU_PLATFORM_PATH="${XNU_PLATFORM_PATH:-$XNUDEPS/sdk/Platforms/iPhoneOS.platform}"
if [ -z "${XNU_CLANG_DIR:-}" ]; then
    XNU_CLANG_DIR=$(cat "$SRC_DEPS/host/clang-dir" 2>/dev/null || echo /usr/lib/llvm-19/bin)
fi
[ -x "$XNU_CLANG_DIR/clang" ] || XNU_CLANG_DIR=/usr/bin
export XNU_CLANG_DIR
export XNU_ARCH=arm64
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 8)}"
ATH12K_OBJ="${ATH12K_OBJ:-/root/k90-port/hackios-xnu-kernel/xnu-deps/build/ath12k/out/ath12k.o}"
USBCDC_LIB="${USBCDC_LIB:-$XNUDEPS/build/usbcdc/libPkr110UsbCdc.a}"

echo "=== Setting up $XNUDEPS (clang=$XNU_CLANG_DIR, cctools=$CCTOOLS, jobs=$JOBS) ==="
mkdir -p "$XNUDEPS/host/bin" "$XNUDEPS/build/firehose" "$XNUDEPS/build/pthread" "$XNUDEPS/sdk/Platforms/iPhoneOS.platform"
echo "$XNU_CLANG_DIR" > "$XNUDEPS/host/clang-dir"

for d in AvailabilityVersions libdispatch libpthread MacOSX13.3.sdk MacOSX26.5.sdk hostinc iig-impl; do
    if [ -e "$SRC_DEPS/$d" ]; then
        ln -sfn "$SRC_DEPS/$d" "$XNUDEPS/$d"
    fi
done

if [ -d "$HAKIOS_DIR/kernel/deps/host/bin" ]; then
    for t in codesign install plutil sw_vers xcrun; do
        cp -f "$HAKIOS_DIR/kernel/deps/host/bin/$t" "$XNUDEPS/host/bin/$t"
        chmod +x "$XNUDEPS/host/bin/$t"
    done
fi
if [ -d "$HAKIOS_DIR/kernel/host" ]; then
    cp -f "$HAKIOS_DIR/kernel/host/iig" "$XNUDEPS/host/bin/iig"
    cp -f "$HAKIOS_DIR/kernel/host/xnu-clang" "$XNUDEPS/host/bin/xnu-clang"
    chmod +x "$XNUDEPS/host/bin/iig" "$XNUDEPS/host/bin/xnu-clang"
    ln -sfn xnu-clang "$XNUDEPS/host/bin/xnu-clang++"
fi

# Host build tools
for t in mig migcom tcsh unifdef unzbm; do
    if [ -e "$SRC_DEPS/stage1/host/bin/$t" ]; then
        ln -sfn "$SRC_DEPS/stage1/host/bin/$t" "$XNUDEPS/host/bin/$t"
    fi
done
command -v gawk >/dev/null 2>&1 && ln -sfn "$(command -v gawk)" "$XNUDEPS/host/bin/awk"
[ -e "$XNUDEPS/host/bin/tcsh" ] && ln -sfn tcsh "$XNUDEPS/host/bin/csh"

# cctools-port ld64 + Mach-O tools
for t in nm otool strip lipo libtool nmedit ctf_insert codesign_allocate install_name_tool; do
    if [ -e "$CCTOOLS/aarch64-apple-darwin-$t" ]; then
        ln -sfn "$CCTOOLS/aarch64-apple-darwin-$t" "$XNUDEPS/host/bin/$t"
    fi
done
cat > "$XNUDEPS/host/bin/ld64" <<EOF
#!/bin/bash
export LD_LIBRARY_PATH="${CCTOOLS_LIB}:\${LD_LIBRARY_PATH:-}"
exec "${CCTOOLS}/aarch64-apple-darwin-ld" "\$@"
EOF
chmod +x "$XNUDEPS/host/bin/ld64"
rm -f "$XNUDEPS/host/bin/ld"

# SDK copy (symlink farm from theos iPhoneOS16.5.sdk)
if [ ! -d "$XNU_SDK_PATH/usr/include" ]; then
    [ -d "$THEOS_SDK" ] || { echo "ERROR: missing THEOS_SDK at $THEOS_SDK" >&2; exit 1; }
    rm -rf "$XNU_SDK_PATH"
    cp -rs "$THEOS_SDK" "$XNU_SDK_PATH"
fi
SL="$XNU_SDK_PATH/usr/local"
mkdir -p "$SL/include/kernel/os" "$SL/include/os" "$SL/lib/kernel" "$SL/libexec"
if [ -f "$XNUDEPS/AvailabilityVersions/availability.pl" ]; then
    cp -f "$XNUDEPS/AvailabilityVersions/availability.pl" "$SL/libexec/availability.pl"
    chmod +x "$SL/libexec/availability.pl"
fi
if [ -f "$XNUDEPS/libdispatch/os/firehose_buffer_private.h" ]; then
    { "$XNUDEPS/host/bin/unifdef" -DOS_FIREHOSE_SPI=1 -DKERNEL=1 "$XNUDEPS/libdispatch/os/firehose_buffer_private.h" || [ $? -eq 1 ]; } > "$SL/include/kernel/os/firehose_buffer_private.h"
    cp -f "$XNUDEPS/libdispatch/src/firehose/firehose_types.defs" "$SL/include/kernel/os/firehose_types.defs"
fi

export PATH="$XNUDEPS/host/bin:$XNU_CLANG_DIR:$PATH"
export KERNEL_BUILD_DATE="${KERNEL_BUILD_DATE:-Wed Dec 02 17:20:00 CST 2026}"
export KERNEL_BUILDER="${KERNEL_BUILDER:-pkr110}"
export KERNEL_BUILD_OBJROOT="${KERNEL_BUILD_OBJROOT:-xnu12377-pkr110/BUILD/obj/DEVELOPMENT_ARM64_BCM2837}"
export RC_DARWIN_KERNEL_VERSION="${RC_DARWIN_KERNEL_VERSION:-25.6.0}"

xnumake() {
    HOST_CC="$XNU_CLANG_DIR/clang -include $XNUDEPS/hostinc/hostcompat.h -I$XNUDEPS/hostinc -Wno-unused-command-line-argument -Wno-error=implicit-function-declaration"
    local ann_objs="${ANNIBALE_OBJECTS:-$ATH12K_OBJ $USBCDC_LIB}"
    (cd "$XNU_SRC" && make \
        DEFAULT_TARGET=build \
        SDKROOT=iphoneos \
        ARCH_CONFIGS=ARM64 \
        MACHINE_CONFIGS=BCM2837 \
        KERNEL_CONFIGS=DEVELOPMENT \
        ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG=arm64 \
        RC_DARWIN_KERNEL_VERSION="$RC_DARWIN_KERNEL_VERSION" \
        RC_NONARCH_CFLAGS="-ffile-prefix-map=$XNU_SRC/= -Wno-reserved-identifier -Wno-reserved-macro-identifier -DXNU_QCOM_USB_DEBUG=1" \
        BUILD_WERROR=0 BUILD_LTO=0 DO_CTFMERGE=0 BUILD_DSYM=0 \
        PLUTIL=plutil \
        KEXT_CREATE_SYMBOL_SET=/usr/bin/true \
        HOST_CC="$HOST_CC" \
        HOST_FLEX=flex HOST_BISON=bison HOST_GM4=m4 \
        ANNIBALE_OBJECTS="$ann_objs" \
        CC=xnu-clang CXX=xnu-clang++ LOGCOLORS=n \
        "$@")
}

LIB="$SL/lib/kernel"
if [ ! -f "$LIB/.pkr110-built" ]; then
    rm -f "$LIB/libfirehose_kernel.a" "$LIB/libpthread_kext.a"
    echo "=== Exporting headers ==="
    xnumake -j"$JOBS" exporthdrs > "$XNUDEPS/exporthdrs.log" 2>&1
    E="$XNU_SRC/BUILD/obj/EXPORT_HDRS"
    PTHREAD_INC="${PTHREAD_INC:-$HAKIOS_DIR/kernel/deps/build/pthread/inc}"
    echo "=== Building libfirehose_kernel.a ==="
    xnu-clang -arch arm64 -c -Os -mkernel -nostdinc -fno-builtin \
        -DKERNEL=1 -DKERNEL_PRIVATE=1 -DPRIVATE=1 -D__DARWIN_64_BIT_INO_T=1 \
        -DDISPATCH_USE_DTRACE=0 -DOS_ATOMIC_CONFIG_MEMORY_ORDER_DEPENDENCY=1 \
        -DOS_ATOMIC_CONFIG_STARVATION_FREE_ONLY=0 -DOS_FIREHOSE_SPI=1 -DARM64_BOARD_CONFIG_BCM2837 \
        -I"$XNUDEPS/libdispatch" -I"$XNUDEPS/libdispatch/src" -I"$XNUDEPS/libdispatch/src/firehose" \
        -I"$E/osfmk" -I"$E/bsd" -I"$E/libkern" -I"$E/pexpert" -I"$E/iokit" -I"$E/security" \
        -I"$XNU_SRC/libkern/firehose" -I"$E/libkern/os" -I"$XNU_SRC/EXTERNAL_HEADERS" \
        -I"$SL/include/kernel" -I"$PTHREAD_INC" \
        -o "$XNUDEPS/build/firehose/firehose_buffer.o" "$XNUDEPS/libdispatch/src/firehose/firehose_buffer.c"
    libtool -static -o "$LIB/libfirehose_kernel.a" "$XNUDEPS/build/firehose/firehose_buffer.o"
    echo "=== Building libpthread_kext.a ==="
    P="$XNUDEPS/libpthread"
    for f in kern_init kern_support kern_synch; do
        xnu-clang -arch arm64 -c -Os -mkernel -nostdinc -fno-builtin -fno-common -Wno-int-conversion \
            -DKERNEL=1 -DKERNEL_PRIVATE=1 -DPRIVATE=1 -D__PTHREAD_EXPOSE_INTERNALS__=1 -Dpthread_kern=pthread_kext_kern \
            -Dcurrent_uthread=pthread_kext_current_uthread -D__DARWIN_64_BIT_INO_T=1 -DARM64_BOARD_CONFIG_BCM2837 \
            -I"$PTHREAD_INC" -I"$P" -I"$E/osfmk" -I"$E/bsd" -I"$E/libkern" -I"$E/pexpert" -I"$E/iokit" -I"$E/security" \
            -I"$XNU_SRC/EXTERNAL_HEADERS" -I"$P/include" -I"$P/private" \
            -o "$XNUDEPS/build/pthread/pthread_$f.o" "$P/kern/$f.c"
    done
    libtool -static -o "$LIB/libpthread_kext.a" \
        "$XNUDEPS/build/pthread/pthread_kern_init.o" \
        "$XNUDEPS/build/pthread/pthread_kern_support.o" \
        "$XNUDEPS/build/pthread/pthread_kern_synch.o"
    touch "$LIB/.pkr110-built"
fi

echo "=== Building PKR110 XNU 12377.121.6 kernel (jobs=$JOBS) ==="
xnumake -j"$JOBS" "$@" 2>&1 | tee "$XNUDEPS/build.log"
ls -la "$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837"
