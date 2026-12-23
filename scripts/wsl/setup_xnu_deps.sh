#!/usr/bin/env bash
# 一加 Ace 5 Pro (pkr110) XNU 12377.121.6 零缓存开源依赖初始化脚本（Ubuntu/WSL2）
# 自动拉取固定提交版本的开源依赖，编译主机工具 (mig/tcsh/unifdef)，
# 下载 MacOSX13.3/26.5 Kernel.framework 头文件、iPhoneOS16.5.sdk 与 ARM64 Mach-O cctools。
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
WORK="${WORK:-$HOME/pkr110-oneclick}"
SRC_DEPS="${SRC_DEPS:-$WORK/xnu-12377-deps}"
THEOS_SDK="${THEOS_SDK:-$WORK/theos/sdks/iPhoneOS16.5.sdk}"
CCTOOLS_DIR="${CCTOOLS_DIR:-$WORK/cctools-theos}"
CCTOOLS="${CCTOOLS:-}"
FORCE_FRESH="${FORCE_FRESH:-0}"
NO_APT="${NO_APT:-0}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 8)}"
VENDOR_XNU="$REPO/vendor/xnu-deps"

MACOS13_URL="https://github.com/joseluisq/macosx-sdks/releases/download/13.3/MacOSX13.3.sdk.tar.xz"
MACOS13_SHA256="518e35eae6039b3f64e8025f4525c1c43786cc5cf39459d609852faf091e34be"
MACOS26_URL="https://github.com/socheatsok78/macos-sdks/releases/download/rolling/MacOSX26.5.sdk.tar.xz"
MACOS26_SHA256="e3dfe99521e8587b1eb820c5d8e21fa3721e629c8fe61e9ea4a89315ae249190"

log() { echo "依赖准备: $*"; }
die() { echo "ERROR: 依赖准备: $*" >&2; exit 1; }

apt_deps_ok() {
    { command -v clang-19 >/dev/null 2>&1 || command -v clang >/dev/null 2>&1; } && \
    { command -v lld-19 >/dev/null 2>&1 || command -v lld >/dev/null 2>&1; } && \
    command -v python3 >/dev/null 2>&1 && \
    command -v make >/dev/null 2>&1 && \
    command -v bison >/dev/null 2>&1 && \
    command -v flex >/dev/null 2>&1 && \
    command -v gawk >/dev/null 2>&1 && \
    command -v tcsh >/dev/null 2>&1 && \
    command -v unifdef >/dev/null 2>&1 && \
    command -v nasm >/dev/null 2>&1 && \
    command -v iasl >/dev/null 2>&1 && \
    command -v mono >/dev/null 2>&1 && \
    command -v 7z >/dev/null 2>&1 && \
    command -v unzip >/dev/null 2>&1 && \
    command -v g++ >/dev/null 2>&1 && \
    command -v perl >/dev/null 2>&1 && \
    command -v m4 >/dev/null 2>&1 && \
    command -v patch >/dev/null 2>&1 && \
    test -f /usr/include/zlib.h && \
    test -f /usr/include/uuid/uuid.h && \
    command -v aarch64-linux-gnu-gcc >/dev/null 2>&1 && \
    test -f /usr/aarch64-linux-gnu/include/bits/wordsize.h && \
    { ldconfig -p 2>/dev/null | grep -q 'libplist-2.0.so.4' || test -e /usr/lib/x86_64-linux-gnu/libplist-2.0.so.4; } && \
    { ldconfig -p 2>/dev/null | grep -q 'liblzfse.so.1' || test -e /usr/lib/x86_64-linux-gnu/liblzfse.so.1; } && \
    python3 -c 'import cryptography, ensurepip' >/dev/null 2>&1
}

if [ "$NO_APT" != "1" ] && command -v apt-get >/dev/null 2>&1; then
    if [ "$FORCE_FRESH" != "1" ] && apt_deps_ok; then
        log "Ubuntu 编译依赖包已齐全，跳过 apt-get（如需重装请加 -ForceFresh）"
    else
        log "正在检查并安装 Ubuntu 编译依赖包..."
        SUDO=""
        [ "$(id -u)" -ne 0 ] && command -v sudo >/dev/null 2>&1 && SUDO="sudo"
        $SUDO apt-get update -qq
        $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
            clang-19 lld-19 llvm-19 python3 python3-venv python3-pip make autoconf automake bison flex gawk m4 tcsh unifdef \
            perl git curl rsync tar xz-utils zlib1g-dev uuid-dev nasm acpica-tools mono-runtime patch build-essential ca-certificates \
            7zip unzip liblzfse1 libplist-2.0-4 python3-cryptography gcc-aarch64-linux-gnu libc6-dev-arm64-cross \
            || $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
            clang lld llvm python3 python3-venv python3-pip make autoconf automake bison flex gawk m4 tcsh unifdef \
            perl git curl rsync tar xz-utils zlib1g-dev uuid-dev nasm acpica-tools mono-runtime patch build-essential ca-certificates \
            7zip unzip liblzfse1 libplist-2.0-4 python3-cryptography gcc-aarch64-linux-gnu libc6-dev-arm64-cross
    fi
fi

mkdir -p "$SRC_DEPS/stage1/host/bin"

fetch_commit() {
    local dest="$1" url="$2" commit="$3"
    if [ "$FORCE_FRESH" != "1" ] && [ -d "$dest/.git" ] && [ "$(git -C "$dest" rev-parse -q --verify HEAD 2>/dev/null || true)" = "$commit" ]; then
        return 0
    fi
    log "正在拉取 $(basename "$dest") @ ${commit:0:10}"
    rm -rf "$dest"
    git init -q "$dest"
    git -C "$dest" remote add origin "$url"
    git -C "$dest" fetch -q --depth 1 origin "$commit" || die "无法从 $url 拉取提交 $commit（请检查网络/代理）"
    git -C "$dest" -c advice.detachedHead=false checkout -q FETCH_HEAD
}

if [ -f "$VENDOR_XNU/xnu-12377-src-deps.tar.xz" ] && { [ "$FORCE_FRESH" = "1" ] || [ ! -d "$SRC_DEPS/libdispatch" ] || [ ! -x "$SRC_DEPS/stage1/host/bin/mig" ]; }; then
    log "从仓库内置 vendor/ 解压 XNU 基础源码依赖与 mig/unifdef..."
    tar -xJf "$VENDOR_XNU/xnu-12377-src-deps.tar.xz" -C "$SRC_DEPS"
    chmod +x "$SRC_DEPS/stage1/host/bin/"* 2>/dev/null || true
fi

if [ ! -d "$SRC_DEPS/AvailabilityVersions" ]; then
    fetch_commit "$SRC_DEPS/AvailabilityVersions" https://github.com/apple-oss-distributions/AvailabilityVersions.git 5d9baee345b3bc72b26c71adc65f94f2d5e9ced2
fi
if [ ! -d "$SRC_DEPS/libdispatch" ]; then
    fetch_commit "$SRC_DEPS/libdispatch"          https://github.com/apple-oss-distributions/libdispatch.git          a641558f447659d90ad002ef0ee6f0212273fbfc
fi
if [ ! -d "$SRC_DEPS/libpthread" ]; then
    fetch_commit "$SRC_DEPS/libpthread"           https://github.com/apple-oss-distributions/libpthread.git           a6c70ca0e544347a0377babf748f831577ec24f9
fi

if [ ! -x "$SRC_DEPS/stage1/host/bin/mig" ] || [ ! -x "$SRC_DEPS/stage1/host/bin/migcom" ]; then
    fetch_commit "$SRC_DEPS/mm_bootstrap_cmds" https://github.com/markmentovai/bootstrap_cmds f337e600741638896fb6056ce87c6479f74b89a3
    log "正在编译 mig 与 migcom..."
    (
        cd "$SRC_DEPS/mm_bootstrap_cmds"
        autoreconf --install
        sh configure --prefix="$SRC_DEPS/stage1/host"
        make -j"$JOBS"
        make install
    ) > "$SRC_DEPS/mig-build.log" 2>&1 || die "mig 编译失败，详见日志 $SRC_DEPS/mig-build.log"
fi

if [ ! -x "$SRC_DEPS/stage1/host/bin/tcsh" ]; then
    if command -v tcsh >/dev/null 2>&1; then
        ln -sfn "$(command -v tcsh)" "$SRC_DEPS/stage1/host/bin/tcsh"
    else
        fetch_commit "$SRC_DEPS/tcsh" https://github.com/tcsh-org/tcsh.git b7db07931546178c4cb2542b5fc850c483628ed5
        log "正在编译 tcsh..."
        (cd "$SRC_DEPS/tcsh" && ./configure --prefix="$SRC_DEPS/stage1/host" && make -j"$JOBS") > "$SRC_DEPS/tcsh-build.log" 2>&1 \
            || die "tcsh 编译失败，详见日志 $SRC_DEPS/tcsh-build.log"
        cp -f "$SRC_DEPS/tcsh/tcsh" "$SRC_DEPS/stage1/host/bin/tcsh"
    fi
fi

if [ ! -x "$SRC_DEPS/stage1/host/bin/unifdef" ]; then
    if command -v unifdef >/dev/null 2>&1; then
        ln -sfn "$(command -v unifdef)" "$SRC_DEPS/stage1/host/bin/unifdef"
    else
        fetch_commit "$SRC_DEPS/unifdef" https://github.com/fanf2/unifdef.git 08d12cd3059fe072929ea001ad9833f5487fd355
        log "正在编译 unifdef..."
        [ -f "$SRC_DEPS/unifdef/version.h" ] || \
            printf '"@(#) $Version: unifdef-2.12 $\\n"\n"@(#) $Date: 2020-11-06 11:22:51 +0000 $\\n"\n' > "$SRC_DEPS/unifdef/version.h"
        cc -std=gnu11 -O2 -w -o "$SRC_DEPS/stage1/host/bin/unifdef" "$SRC_DEPS/unifdef/unifdef.c"
    fi
fi

if [ ! -d "$SRC_DEPS/MacOSX13.3.sdk/System/Library/Frameworks/Kernel.framework/Headers/DriverKit" ] || [ ! -d "$SRC_DEPS/MacOSX26.5.sdk/System/Library/Frameworks/Kernel.framework/Headers/DriverKit" ]; then
    if [ -f "$VENDOR_XNU/macos-kernel-headers.tar.xz" ]; then
        log "从仓库内置 vendor/ 解压 macOS Kernel.framework 头文件 (13.3 + 26.5)..."
        tar -xJf "$VENDOR_XNU/macos-kernel-headers.tar.xz" -C "$SRC_DEPS"
    fi
fi
if [ ! -d "$SRC_DEPS/MacOSX13.3.sdk/System/Library/Frameworks/Kernel.framework/Headers/DriverKit" ]; then
    log "正在下载 MacOSX13.3.sdk（仅解压 Kernel.framework 头文件）..."
    curl -L --fail --retry 3 -o "$SRC_DEPS/macos13.tar.xz" "$MACOS13_URL" || die "下载失败: $MACOS13_URL（请检查网络/代理）"
    echo "$MACOS13_SHA256  $SRC_DEPS/macos13.tar.xz" | sha256sum -c --quiet || die "MacOSX13.3.sdk SHA-256 校验不匹配，文件可能损坏或被拦截"
    tar -C "$SRC_DEPS" -xJf "$SRC_DEPS/macos13.tar.xz" --wildcards '*MacOSX13.3.sdk/System/Library/Frameworks/Kernel.framework*'
    rm -f "$SRC_DEPS/macos13.tar.xz"
fi

if [ ! -d "$SRC_DEPS/MacOSX26.5.sdk/System/Library/Frameworks/Kernel.framework/Headers/DriverKit" ]; then
    log "正在下载 MacOSX26.5.sdk（仅解压 Kernel.framework 头文件）..."
    curl -L --fail --retry 3 -o "$SRC_DEPS/macos26.tar.xz" "$MACOS26_URL" || die "下载失败: $MACOS26_URL（请检查网络/代理）"
    echo "$MACOS26_SHA256  $SRC_DEPS/macos26.tar.xz" | sha256sum -c --quiet || die "MacOSX26.5.sdk SHA-256 校验不匹配，文件可能损坏或被拦截"
    tar -C "$SRC_DEPS" -xJf "$SRC_DEPS/macos26.tar.xz" --wildcards '*MacOSX26.5.sdk/System/Library/Frameworks/Kernel.framework*'
    rm -f "$SRC_DEPS/macos26.tar.xz"
fi

if [ ! -d "$THEOS_SDK/usr/include" ]; then
    mkdir -p "$(dirname "$THEOS_SDK")"
    if [ -f "$VENDOR_XNU/iPhoneOS16.5.sdk.tar.xz" ]; then
        log "从仓库内置 vendor/ 解压 iPhoneOS16.5.sdk..."
        tar -xJf "$VENDOR_XNU/iPhoneOS16.5.sdk.tar.xz" -C "$(dirname "$THEOS_SDK")"
    else
        log "正在从 theos/sdks 拉取 iPhoneOS16.5.sdk..."
        tmp_sdks="$WORK/theos-sdks-tmp"
        rm -rf "$tmp_sdks"
        git clone --depth 1 https://github.com/theos/sdks.git "$tmp_sdks"
        mv "$tmp_sdks/iPhoneOS16.5.sdk" "$THEOS_SDK"
        rm -rf "$tmp_sdks"
    fi
fi

have_cctools() {
    local d="$1"
    [ -x "$d/aarch64-apple-darwin-ld" ] || [ -x "$d/ld" ]
}

CLANG24_DIR="${CLANG24_DIR:-$WORK/clang24}"
NEED_CCTOOLS=1
if [ "$FORCE_FRESH" != "1" ]; then
    for cand in "$CCTOOLS" /opt/arm64e-tools/bin "${THEOS:-$HOME/theos}/toolchain/linux/iphone/bin" "$CCTOOLS_DIR/arm64e-tools/bin" "$CCTOOLS_DIR/linux/iphone/bin"; do
        if [ -n "$cand" ] && have_cctools "$cand"; then
            log "复用已有 cctools 工具链: $cand"
            NEED_CCTOOLS=0
            break
        fi
    done
fi

if [ "$NEED_CCTOOLS" = "1" ] && ! have_cctools "$CCTOOLS_DIR/arm64e-tools/bin" && [ -f "$VENDOR_XNU/arm64e-tools-linux-x86_64.tar.xz" ]; then
    log "从仓库内置 vendor/ 解压 ARM64E Mach-O 工具链 (cctools + ldid)..."
    mkdir -p "$CCTOOLS_DIR"
    tar -xJf "$VENDOR_XNU/arm64e-tools-linux-x86_64.tar.xz" -C "$CCTOOLS_DIR"
    log "已解压 cctools 工具链到 $CCTOOLS_DIR/arm64e-tools/bin"
fi

if [ "$NEED_CCTOOLS" = "1" ] && ! have_cctools "$CCTOOLS_DIR/arm64e-tools/bin" && ! have_cctools "$CCTOOLS_DIR/linux/iphone/bin"; then
    log "正在从 theos/toolchains 下载预编译 Linux x86_64 ARM64 Mach-O 工具链..."
    mkdir -p "$CCTOOLS_DIR"
    tc_url=$(python3 - <<'PY'
import json, urllib.request
req = urllib.request.Request(
    "https://api.github.com/repos/theos/toolchains/releases/latest",
    headers={"User-Agent": "hakios-pkr110-builder"},
)
with urllib.request.urlopen(req, timeout=20) as r:
    rel = json.loads(r.read().decode("utf-8"))
assets = rel.get("assets", [])
cands = [
    a["browser_download_url"] for a in assets
    if a["name"].endswith((".tar.xz", ".tar.gz", ".tar.zst"))
    and "linux" in a["name"].lower()
    and ("x86_64" in a["name"].lower() or "amd64" in a["name"].lower())
]
if not cands:
    cands = [a["browser_download_url"] for a in assets if "linux" in a["name"].lower() and "iphone" in a["name"].lower()]
print(cands[0] if cands else "")
PY
    ) || tc_url=""
    [ -n "$tc_url" ] || die "未能从 github.com/theos/toolchains 获取 Linux x86_64 工具链（可能受 GitHub API 限流影响，请手动安装后设置 CCTOOLS=...）"
    tc_arc="$WORK/theos-toolchain.tar"
    curl -L --fail --retry 3 -o "$tc_arc" "$tc_url" || die "下载工具链失败: $tc_url"
    case "$tc_url" in
        *.tar.xz)  tar -xJf "$tc_arc" -C "$CCTOOLS_DIR" ;;
        *.tar.gz)  tar -xzf "$tc_arc" -C "$CCTOOLS_DIR" ;;
        *.tar.zst) tar --zstd -xf "$tc_arc" -C "$CCTOOLS_DIR" ;;
        *)         tar -xf "$tc_arc" -C "$CCTOOLS_DIR" ;;
    esac
    rm -f "$tc_arc"
    log "已解压 cctools 工具链到 $CCTOOLS_DIR"
fi

if [ ! -x "$CLANG24_DIR/bin/clang-24" ] && [ -f "$VENDOR_XNU/clang24-arm64e-linux-x86_64.tar.xz" ]; then
    log "从仓库内置 vendor/ 解压 arm64e PAC 用户态编译器 (clang-24)..."
    mkdir -p "$WORK"
    tar -xJf "$VENDOR_XNU/clang24-arm64e-linux-x86_64.tar.xz" -C "$WORK"
    chmod +x "$CLANG24_DIR/bin/clang-24" 2>/dev/null || true
    log "已解压 clang-24 到 $CLANG24_DIR/bin/clang-24"
fi

log "全部 XNU 编译依赖已准备就绪。"
