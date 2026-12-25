#!/usr/bin/env bash
# Linux/WSL-native builder for QCC2072 ath12k.o (Linux 7.0.14 + 12 .peach overlays + FreeBSD 15.1 LinuxKPI + wifi/lx).
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
WORK="${WORK:-$HOME/pkr110-oneclick}"
B="${ATH12K_BUILD_DIR:-$WORK/ath12k-build}"
OUT_OBJ="${ATH12K_OBJ:-$B/out/ath12k.o}"
XNUDEPS="${XNUDEPS:-$WORK/xnu26-deps}"
CACHE_DIR="${ATH12K_CACHE_DIR:-}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 8)}"

if [ -z "${XNU_CLANG_DIR:-}" ]; then
    if [ -x /usr/lib/llvm-19/bin/clang ]; then
        XNU_CLANG_DIR=/usr/lib/llvm-19/bin
    elif command -v clang-19 >/dev/null 2>&1; then
        XNU_CLANG_DIR="$(dirname "$(command -v clang-19)")"
    else
        XNU_CLANG_DIR="$(dirname "$(command -v clang)")"
    fi
fi

CCTOOLS="${CCTOOLS:-}"
LD64="$XNUDEPS/host/bin/ld64"
NM_BIN="$XNUDEPS/host/bin/nm"
if [ ! -x "$LD64" ] && [ -n "$CCTOOLS" ]; then
    if [ -x "$CCTOOLS/aarch64-apple-darwin-ld" ]; then
        LD64="$CCTOOLS/aarch64-apple-darwin-ld"
        NM_BIN="$CCTOOLS/aarch64-apple-darwin-nm"
    elif [ -x "$CCTOOLS/ld" ]; then
        LD64="$CCTOOLS/ld"
        NM_BIN="$CCTOOLS/nm"
    fi
fi
[ -x "$LD64" ] || { echo "ERROR: mk_ath12k: ld64 not found ($LD64)" >&2; exit 1; }
[ -x "$NM_BIN" ] || { echo "ERROR: mk_ath12k: nm not found ($NM_BIN)" >&2; exit 1; }
LD64_LIB="$(cd "$(dirname "$LD64")/.." && pwd)/lib"
CCTOOLS_LIB_DIR=""
[ -n "$CCTOOLS" ] && CCTOOLS_LIB_DIR="$(cd "$(dirname "$CCTOOLS")" 2>/dev/null && pwd || true)/lib"
export LD_LIBRARY_PATH="${LD64_LIB}${CCTOOLS_LIB_DIR:+:$CCTOOLS_LIB_DIR}:/opt/arm64e-tools/lib:${LD_LIBRARY_PATH:-}"

download_with_mirrors() {
    local dest="$1" expected_sha="$2" label="$3"
    shift 3
    for url in "$@"; do
        echo "[PROGRESS] 72 | ath12k: 正在下载 ${label} (${url##*//})..."
        echo "mk_ath12k: downloading ${label} from ${url} ..."
        rm -f "$dest"
        if python3 -u - "$url" "$dest" "$label" <<'PY'
import hashlib, os, sys, time, urllib.request
url, dest, label = sys.argv[1], sys.argv[2], sys.argv[3]
req = urllib.request.Request(url, headers={"User-Agent": "curl/8.5"})
t0 = time.monotonic()
last_emit = t0
last_pct = -5
dl = 0
with urllib.request.urlopen(req, timeout=20) as resp, open(dest, "wb") as f:
    tot = int(resp.headers.get("Content-Length") or 0)
    while True:
        chunk = resp.read(262144)
        if not chunk:
            break
        f.write(chunk)
        dl += len(chunk)
        now = time.monotonic()
        pct = int(dl * 100 / tot) if tot > 0 else 0
        if (tot > 0 and pct - last_pct >= 5) or (now - last_emit >= 3.0):
            spd = dl / max(now - t0, 0.001) / 1048576.0
            if tot > 0:
                print(f"[PROGRESS] 72 | ath12k: 下载 {label} {pct}% ({dl/1048576:.1f}/{tot/1048576:.1f} MB, {spd:.1f} MB/s)", flush=True)
            else:
                print(f"[PROGRESS] 72 | ath12k: 下载 {label} {dl/1048576:.1f} MB ({spd:.1f} MB/s)", flush=True)
            last_emit = now
            last_pct = pct
PY
        then
            if echo "$expected_sha  $dest" | sha256sum -c --quiet; then
                echo "mk_ath12k: downloaded & verified ${label}"
                return 0
            fi
            echo "mk_ath12k: SHA-256 mismatch from ${url}, trying next mirror..." >&2
            rm -f "$dest"
        else
            echo "mk_ath12k: failed to download from ${url}, trying next mirror..." >&2
            rm -f "$dest"
        fi
    done
    echo "ERROR: mk_ath12k: all mirrors failed for ${label}" >&2
    exit 1
}

VERSION=7.0.14
SHA256=de9999b784d2293f00d39c62d8f92a08ab8a54bc4e80ffd250a0c09cb07a0f98
FREEBSD=15.1
FREEBSD_SHA256=cf5762da53fd52e1eaf0f9ceee9bf58cbe314c821031d0d9ffa76823185a89e1
ATH=drivers/net/wireless/ath

W="$REPO/wifi/lx"
PEACH_DIR="$REPO/kernel/patches/ath12k"
K="$REPO/kernel/bsd/sys"

[ -d "$W" ] || { echo "ERROR: missing $W" >&2; exit 1; }
[ -d "$PEACH_DIR" ] || { echo "ERROR: missing $PEACH_DIR" >&2; exit 1; }
[ -f "$K/annibale_lx.h" ] && [ -f "$K/annibale_qmi.h" ] || { echo "ERROR: missing $K/annibale_{lx,qmi}.h" >&2; exit 1; }

mkdir -p "$B"
cd "$B"
VENDOR_ATH12K="$REPO/vendor/ath12k-deps/ath12k-src-deps.tar.xz"

# Fetch or reuse Linux 7.0.14 ath12k source
if [ "$(cat src/.release 2>/dev/null || true)" != "$VERSION $SHA256 peach-rxfix" ]; then
    rm -rf src unpacked
    if [ -f "$VENDOR_ATH12K" ]; then
        echo "[PROGRESS] 72 | ath12k: 从仓库内置 vendor/ 解压 Linux $VERSION 驱动源码..."
        echo "mk_ath12k: 从仓库内置 vendor/ 解压 Linux $VERSION ath12k 源码（无需下载 150 MB 源码包）..."
        tar -xJf "$VENDOR_ATH12K" -C "$B" src/ath12k
    else
        tar_path="$B/linux-$VERSION.tar.xz"
        if [ ! -f "$tar_path" ] && [ -n "$CACHE_DIR" ] && [ -f "$CACHE_DIR/linux-$VERSION.tar.xz" ]; then
            ln -sf "$CACHE_DIR/linux-$VERSION.tar.xz" "$tar_path"
        fi
        if [ ! -f "$tar_path" ]; then
            download_with_mirrors "$tar_path" "$SHA256" "linux-$VERSION.tar.xz" \
                "https://mirrors.tuna.tsinghua.edu.cn/kernel/v${VERSION%%.*}.x/linux-$VERSION.tar.xz" \
                "https://mirrors.ustc.edu.cn/kernel.org/linux/kernel/v${VERSION%%.*}.x/linux-$VERSION.tar.xz" \
                "https://cdn.kernel.org/pub/linux/kernel/v${VERSION%%.*}.x/linux-$VERSION.tar.xz"
        fi
        echo "$SHA256  $tar_path" | sha256sum -c --quiet
        mkdir unpacked
        tar xJf "$tar_path" -C unpacked --strip-components=1 "linux-$VERSION/$ATH/ath12k"
        mkdir src
        mv "unpacked/$ATH/ath12k" src/ath12k
        rm -rf unpacked
    fi

    # Apply the 12 QCC2072 .peach replacement files
    for p in "$PEACH_DIR"/*.peach; do
        base="$(basename "$p" .peach)"
        case "$base" in
            ath12k-wifi7-*) dst="src/ath12k/wifi7/${base#ath12k-wifi7-}" ;;
            ath12k-*)       dst="src/ath12k/${base#ath12k-}" ;;
            *) echo "ERROR: unknown peach file $base" >&2; exit 1 ;;
        esac
        cp -f "$p" "$dst"
    done
    echo "mk_ath12k: applied $(ls -1 "$PEACH_DIR"/*.peach | wc -l) QCC2072 .peach overlays"
    for xp in "$PEACH_DIR"/*.patch; do
        if [ -f "$xp" ]; then
            echo "mk_ath12k: applying $(basename "$xp") ..."
            if ! patch -s --no-backup-if-mismatch -d src/ath12k -p1 < "$xp"; then
                echo "mk_ath12k: WARNING $(basename "$xp") skipped (already applied or context mismatch)" >&2
            fi
        fi
    done
    echo "$VERSION $SHA256 peach-rxfix" > src/.release
fi

# Fetch or reuse FreeBSD 15.1 LinuxKPI headers
FSYS="compat/linuxkpi sys arm64/include net net80211 netinet netinet6 vm kern tools libkern ddb
	security fs/pseudofs crypto opencrypto geom bsm isa cam rpc xdr x86/include ofed/include
	dev/pci dev/ofw dev/fdt dev/acpica dev/usb dev/iicbus dev/backlight
	contrib/ck/include contrib/dev/acpica/include contrib/libnv"
PATCHES=$(cat "$W"/patches/*.patch 2>/dev/null | sha256sum | cut -d' ' -f1)
if [ "$(cat freebsd/.release 2>/dev/null || true)" != "$FREEBSD $FREEBSD_SHA256 $PATCHES" ]; then
    rm -rf freebsd gen obj
    if [ -f "$VENDOR_ATH12K" ]; then
        echo "[PROGRESS] 73 | ath12k: 从仓库内置 vendor/ 解压 FreeBSD $FREEBSD LinuxKPI 头文件..."
        echo "mk_ath12k: 从仓库内置 vendor/ 解压 FreeBSD $FREEBSD LinuxKPI 头文件（无需下载 242 MB 源码包）..."
        tar -xJf "$VENDOR_ATH12K" -C "$B" freebsd
    else
        fb_tar="$B/freebsd-$FREEBSD-src.txz"
        if [ ! -f "$fb_tar" ] && [ -n "$CACHE_DIR" ] && [ -f "$CACHE_DIR/freebsd-$FREEBSD-src.txz" ]; then
            ln -sf "$CACHE_DIR/freebsd-$FREEBSD-src.txz" "$fb_tar"
        fi
        if [ ! -f "$fb_tar" ]; then
            download_with_mirrors "$fb_tar" "$FREEBSD_SHA256" "freebsd-$FREEBSD-src.txz" \
                "https://mirrors.aliyun.com/freebsd/releases/amd64/$FREEBSD-RELEASE/src.txz" \
                "https://mirrors.ustc.edu.cn/freebsd/releases/amd64/amd64/$FREEBSD-RELEASE/src.txz" \
                "https://mirrors.nju.edu.cn/freebsd/releases/amd64/$FREEBSD-RELEASE/src.txz" \
                "https://download.freebsd.org/releases/amd64/$FREEBSD-RELEASE/src.txz"
        fi
        echo "$FREEBSD_SHA256  $fb_tar" | sha256sum -c --quiet
        mkdir freebsd
        tar xJf "$fb_tar" -C freebsd --strip-components=2 usr/src/COPYRIGHT $(for d in $FSYS; do echo "usr/src/sys/$d"; done)
    fi
    for p in "$W"/patches/*.patch; do
        [ -f "$p" ] && patch -s --no-backup-if-mismatch -d freebsd -p1 < "$p"
    done
    echo "$FREEBSD $FREEBSD_SHA256 $PATCHES" > freebsd/.release
fi
S="$B/freebsd/sys"

if [ ! -d gen ]; then
    mkdir gen
    (
        cd gen
        ln -sfn "$S/arm64/include" machine
        for m in kern/device_if.m kern/bus_if.m dev/pci/pci_if.m dev/pci/pci_iov_if.m dev/pci/pcib_if.m \
            dev/iicbus/iicbus_if.m dev/iicbus/iicbb_if.m dev/backlight/backlight_if.m dev/usb/usb_if.m \
            dev/ofw/ofw_bus_if.m; do
            awk -f "$S/tools/makeobjops.awk" "$S/$m" -h
        done
        for o in h p q; do awk -f "$S/tools/vnode_if.awk" "$S/kern/vnode_if.src" "-$o"; done
        for o in $(grep -rhoE "opt_[a-z0-9_]+\.h" "$S" | sort -u) lkpi_iic_if.h; do : > "$o"; done
        printf '#define INET 1\n#define INET6 1\n' > opt_inet.h
        printf '#define INET6 1\n' > opt_inet6.h
        printf '#define SMP 1\n' > opt_global.h
    )
fi

DRIVER="core hal wmi mac reg htc qmi dp dp_tx dp_rx dp_htt dp_peer ce peer dbring dp_mon fw p2p
	wifi7/core wifi7/wmi wifi7/mhi wifi7/ce wifi7/hw wifi7/hal_tx wifi7/hal_rx wifi7/dp_rx wifi7/dp_tx
	wifi7/dp wifi7/dp_mon wifi7/hal wifi7/hal_qcn9274 wifi7/hal_wcn7850 wifi7/hal_qcc2072"
CC="$XNU_CLANG_DIR/clang -target arm64-apple-ios16.5"
CFLAGS="-mkernel -mgeneral-regs-only -fno-builtin -fno-common -ffreestanding -fno-strict-aliasing
	-funsigned-char -nostdinc -std=gnu17 -O2 -g -w -ferror-limit=0 -ffile-prefix-map=$REPO/=
	-D__FreeBSD__=15 -D_KERNEL -DKLD_MODULE -DHAVE_KERNEL_OPTION_HEADERS -include opt_global.h
	-I$W/include -Igen -I$S -I$S/contrib/ck/include
	-I$S/compat/linuxkpi/common/include -I$S/compat/linuxkpi/dummy/include
	-include $S/compat/linuxkpi/common/include/linux/kconfig.h -DLINUXKPI_VERSION=70000"
DFLAGS="-Isrc/ath12k -Isrc -include $W/include/lx_prelude.h -include $W/ath12k/lx_ath12k.h -DCONFIG_ATH12K_DEBUG
	-DLX_POOL_MB=72u -DLX_RINGS_MB=40u -DLX_ALIGN_NATURAL
	-DKBUILD_MODNAME=\"ath12k\"
	-DLX_ANNIBALE_LX_H=\"$K/annibale_lx.h\" -DLX_ANNIBALE_QMI_H=\"$K/annibale_qmi.h\""

mkdir -p obj "$(dirname "$OUT_OBJ")" out
rm -f obj/*.err

compile() {
    local src="$1" obj="$2"; shift 2
    $CC $CFLAGS "$@" -MMD -MF "$obj.d" -c "$src" -o "$obj" 2> "$obj.err" || rm -f "$obj"
}

job_count=0
run_compile() {
    compile "$@" &
    job_count=$((job_count + 1))
    if [ "$job_count" -ge "$JOBS" ]; then
        wait
        job_count=0
    fi
}

echo "[PROGRESS] 74 | ath12k: 正在并行编译 Wi-Fi 7 驱动目标文件 (JOBS=$JOBS)..."
OBJECTS=""
for f in $DRIVER; do
    o="obj/ath12k_$(echo "$f" | tr / _).o"
    OBJECTS="$OBJECTS $o"
    run_compile "src/ath12k/$f.c" "$o" $DFLAGS
done
for f in "$W"/src/*.c "$W"/ath12k/*.c; do
    o="obj/$(basename "$(dirname "$f")")_$(basename "$f" .c).o"
    OBJECTS="$OBJECTS $o"
    run_compile "$f" "$o" $DFLAGS -I"$W/src"
done
wait
echo "[PROGRESS] 76 | ath12k: 正在链接 ath12k.o..."

bad=
for f in obj/*.err; do
    if [ -s "$f" ] && [ ! -f "${f%.err}" ]; then
        echo "--- $(basename "$f" .o.err)"
        grep -m6 -A3 "error:" "$f" || head -n 10 "$f"
        bad=1
    fi
done
[ -z "$bad" ] || exit 1

KERNEL="memcmp memcpy memmove memset strcmp strncmp strlen strchr strrchr strlcpy strlcat bzero
	snprintf vsnprintf __stack_chk_fail __stack_chk_guard"
"$LD64" -r -arch arm64 $OBJECTS -o out/all.o 2> out/ld.err || { cat out/ld.err; exit 1; }
"$NM_BIN" -u -j out/all.o | sed 's/^_//' | sort > out/undefined.txt
: > out/stubs.txt
: > out/stubs.s
missing=
for s in $(cat out/undefined.txt); do
    case " $(echo $KERNEL) " in *" $s "*) continue ;; esac
    case "$s" in
        lx_os_*|qmi_*|annibale_qmi_*|section\$*) continue ;;
        ath12k_*|__ath12k_*) ;;
        *) echo "mk_ath12k: nothing defines $s" >&2; missing=1; continue ;;
    esac
    echo "$s" >> out/stubs.txt
    printf '\t.globl _%s\n_%s:\n\tadrp x0, 1f@PAGE\n\tadd x0, x0, 1f@PAGEOFF\n\tb _lx_stub\n\t.cstring\n1:\t.asciz "%s"\n\t.text\n\t.p2align 2\n' \
        "$s" "$s" "$s" >> out/stubs.s
done
[ -z "$missing" ] || exit 1
$CC -c out/stubs.s -o out/stubs.o
printf '_lx_prepare\n_lx_start\n_lx_stop\n_lx_transmit\n' > out/exported.txt
"$LD64" -r -arch arm64 -exported_symbols_list out/exported.txt out/all.o out/stubs.o -o "$OUT_OBJ" 2> out/ld.err \
    || { cat out/ld.err; exit 1; }
rm -f out/all.o
echo "mk_ath12k: BUILT $OUT_OBJ ($(stat -c%s "$OUT_OBJ") B, $(wc -l < out/stubs.txt) stubs)"
