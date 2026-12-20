#!/usr/bin/env bash
set -euo pipefail

export XNU_SRC=/root/k90-port/xnu26-pkr110
export XNUDEPS=/root/k90-port/xnu26-deps
SRC_DEPS=/root/xnu-12377-hakios-deps
CCTOOLS=/opt/arm64e-tools/bin
export LD_LIBRARY_PATH=/opt/arm64e-tools/lib:${LD_LIBRARY_PATH:-}
export XNU_SDK_VERSION=16.5
export XNU_SDK_PATH=$XNUDEPS/sdk/iPhoneOS16.5.xnu.sdk
export XNU_PLATFORM_PATH=$XNUDEPS/sdk/Platforms/iPhoneOS.platform
export XNU_CLANG_DIR=$(cat "$SRC_DEPS/host/clang-dir" 2>/dev/null || echo /usr/lib/llvm-19/bin)
[ -x "$XNU_CLANG_DIR/clang" ] || XNU_CLANG_DIR=/usr/bin
export XNU_ARCH=arm64
JOBS=8

echo "=== Setting up $XNUDEPS (using real cctools ld64-957.1 + clang from $XNU_CLANG_DIR) ==="
mkdir -p "$XNUDEPS/host/bin" "$XNUDEPS/build/firehose" "$XNUDEPS/build/pthread" "$XNUDEPS/sdk/Platforms/iPhoneOS.platform"
echo "$XNU_CLANG_DIR" > "$XNUDEPS/host/clang-dir"

for d in AvailabilityVersions libdispatch libpthread MacOSX13.3.sdk MacOSX26.5.sdk hostinc iig-impl; do
    ln -sfn "$SRC_DEPS/$d" "$XNUDEPS/$d"
done

# Copy wrappers directly into $XNUDEPS/host/bin so dirname "$0" resolves inside $XNUDEPS
for t in codesign install plutil sw_vers xcrun; do
    cp -f "/root/hakios/kernel/deps/host/bin/$t" "$XNUDEPS/host/bin/$t"
    chmod +x "$XNUDEPS/host/bin/$t"
done
cp -f /root/hakios/kernel/host/iig "$XNUDEPS/host/bin/iig"
cp -f /root/hakios/kernel/host/xnu-clang "$XNUDEPS/host/bin/xnu-clang"
chmod +x "$XNUDEPS/host/bin/iig" "$XNUDEPS/host/bin/xnu-clang"
ln -sfn xnu-clang "$XNUDEPS/host/bin/xnu-clang++"

# Host build tools
for t in mig migcom tcsh unifdef unzbm; do
    ln -sfn "$SRC_DEPS/stage1/host/bin/$t" "$XNUDEPS/host/bin/$t"
done
ln -sfn "$(command -v gawk)" "$XNUDEPS/host/bin/awk"
ln -sfn tcsh "$XNUDEPS/host/bin/csh"

# Real cctools-port ld64-957.1 + Mach-O tools!
for t in nm otool strip lipo libtool nmedit ctf_insert codesign_allocate install_name_tool; do
    ln -sfn "$CCTOOLS/aarch64-apple-darwin-$t" "$XNUDEPS/host/bin/$t"
done
# Wrap ld64 so LD_LIBRARY_PATH=/opt/arm64e-tools/lib is always present even inside subshells
cat > "$XNUDEPS/host/bin/ld64" << 'EOF'
#!/bin/bash
export LD_LIBRARY_PATH=/opt/arm64e-tools/lib:${LD_LIBRARY_PATH:-}
exec /opt/arm64e-tools/bin/aarch64-apple-darwin-ld "$@"
EOF
chmod +x "$XNUDEPS/host/bin/ld64"
rm -f "$XNUDEPS/host/bin/ld"

# SDK copy (symlink farm from theos iPhoneOS16.5.sdk)
if [ ! -d "$XNU_SDK_PATH/usr/include" ]; then
    rm -rf "$XNU_SDK_PATH"
    cp -rs /root/theos/sdks/iPhoneOS16.5.sdk "$XNU_SDK_PATH"
fi
SL="$XNU_SDK_PATH/usr/local"
mkdir -p "$SL/include/kernel/os" "$SL/include/os" "$SL/lib/kernel" "$SL/libexec"
cp -f "$XNUDEPS/AvailabilityVersions/availability.pl" "$SL/libexec/availability.pl"
chmod +x "$SL/libexec/availability.pl"
{ "$XNUDEPS/host/bin/unifdef" -DOS_FIREHOSE_SPI=1 -DKERNEL=1 "$XNUDEPS/libdispatch/os/firehose_buffer_private.h" || [ $? -eq 1 ]; } > "$SL/include/kernel/os/firehose_buffer_private.h"
cp -f "$XNUDEPS/libdispatch/src/firehose/firehose_types.defs" "$SL/include/kernel/os/firehose_types.defs"

export PATH="$XNUDEPS/host/bin:$XNU_CLANG_DIR:$PATH"
export KERNEL_BUILD_DATE="Wed Dec 02 17:20:00 CST 2026"
export KERNEL_BUILDER="pkr110"
export KERNEL_BUILD_OBJROOT="xnu12377-pkr110/BUILD/obj/DEVELOPMENT_ARM64_BCM2837"
export RC_DARWIN_KERNEL_VERSION="25.6.0"

xnumake() {
    HOST_CC="$XNU_CLANG_DIR/clang -include $XNUDEPS/hostinc/hostcompat.h -I$XNUDEPS/hostinc -Wno-unused-command-line-argument -Wno-error=implicit-function-declaration"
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
        ANNIBALE_OBJECTS="${ANNIBALE_OBJECTS:-/root/k90-port/hackios-xnu-kernel/xnu-deps/build/ath12k/out/ath12k.o /root/k90-port/xnu26-deps/build/usbcdc/libPkr110UsbCdc.a}" \
        CC=xnu-clang CXX=xnu-clang++ LOGCOLORS=n \
        "$@")
}

LIB="$SL/lib/kernel"
if [ ! -f "$LIB/.pkr110-built" ]; then
    rm -f "$LIB/libfirehose_kernel.a" "$LIB/libpthread_kext.a"
    echo "=== Exporting headers ==="
    xnumake -j"$JOBS" exporthdrs > "$XNUDEPS/exporthdrs.log" 2>&1
    E="$XNU_SRC/BUILD/obj/EXPORT_HDRS"
    echo "=== Building libfirehose_kernel.a ==="
    xnu-clang -arch arm64 -c -Os -mkernel -nostdinc -fno-builtin \
        -DKERNEL=1 -DKERNEL_PRIVATE=1 -DPRIVATE=1 -D__DARWIN_64_BIT_INO_T=1 \
        -DDISPATCH_USE_DTRACE=0 -DOS_ATOMIC_CONFIG_MEMORY_ORDER_DEPENDENCY=1 \
        -DOS_ATOMIC_CONFIG_STARVATION_FREE_ONLY=0 -DOS_FIREHOSE_SPI=1 -DARM64_BOARD_CONFIG_BCM2837 \
        -I"$XNUDEPS/libdispatch" -I"$XNUDEPS/libdispatch/src" -I"$XNUDEPS/libdispatch/src/firehose" \
        -I"$E/osfmk" -I"$E/bsd" -I"$E/libkern" -I"$E/pexpert" -I"$E/iokit" -I"$E/security" \
        -I"$XNU_SRC/libkern/firehose" -I"$E/libkern/os" -I"$XNU_SRC/EXTERNAL_HEADERS" \
        -I"$SL/include/kernel" -I/root/hakios/kernel/deps/build/pthread/inc \
        -o "$XNUDEPS/build/firehose/firehose_buffer.o" "$XNUDEPS/libdispatch/src/firehose/firehose_buffer.c"
    libtool -static -o "$LIB/libfirehose_kernel.a" "$XNUDEPS/build/firehose/firehose_buffer.o"
    echo "=== Building libpthread_kext.a ==="
    P="$XNUDEPS/libpthread"
    for f in kern_init kern_support kern_synch; do
        xnu-clang -arch arm64 -c -Os -mkernel -nostdinc -fno-builtin -fno-common -Wno-int-conversion \
            -DKERNEL=1 -DKERNEL_PRIVATE=1 -DPRIVATE=1 -D__PTHREAD_EXPOSE_INTERNALS__=1 -Dpthread_kern=pthread_kext_kern \
            -Dcurrent_uthread=pthread_kext_current_uthread -D__DARWIN_64_BIT_INO_T=1 -DARM64_BOARD_CONFIG_BCM2837 \
            -I/root/hakios/kernel/deps/build/pthread/inc -I"$P" -I"$E/osfmk" -I"$E/bsd" -I"$E/libkern" -I"$E/pexpert" -I"$E/iokit" -I"$E/security" \
            -I"$XNU_SRC/EXTERNAL_HEADERS" -I"$P/include" -I"$P/private" \
            -o "$XNUDEPS/build/pthread/pthread_$f.o" "$P/kern/$f.c"
    done
    libtool -static -o "$LIB/libpthread_kext.a" \
        "$XNUDEPS/build/pthread/pthread_kern_init.o" \
        "$XNUDEPS/build/pthread/pthread_kern_support.o" \
        "$XNUDEPS/build/pthread/pthread_kern_synch.o"
    touch "$LIB/.pkr110-built"
fi

echo "=== Building K90 XNU 12377.121.6 kernel (jobs=$JOBS) ==="
xnumake -j"$JOBS" "$@" 2>&1 | tee "$XNUDEPS/build.log"
ls -la "$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837"
