#!/usr/bin/env bash
# Zero-cache dependency bootstrapper for building PKR110 XNU 12377.121.6 on Ubuntu/WSL2.
# Fetches pinned open-source dependencies, builds host tools (mig/tcsh/unifdef),
# fetches MacOSX13.3/26.5 Kernel.framework headers, iPhoneOS16.5.sdk, and ARM64 Mach-O cctools.
set -euo pipefail

WORK="${WORK:-$HOME/pkr110-oneclick}"
SRC_DEPS="${SRC_DEPS:-$WORK/xnu-12377-deps}"
THEOS_SDK="${THEOS_SDK:-$WORK/theos/sdks/iPhoneOS16.5.sdk}"
CCTOOLS_DIR="${CCTOOLS_DIR:-$WORK/cctools-theos}"
CCTOOLS="${CCTOOLS:-}"
FORCE_FRESH="${FORCE_FRESH:-0}"
NO_APT="${NO_APT:-0}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 8)}"

MACOS13_URL="https://github.com/joseluisq/macosx-sdks/releases/download/13.3/MacOSX13.3.sdk.tar.xz"
MACOS13_SHA256="518e35eae6039b3f64e8025f4525c1c43786cc5cf39459d609852faf091e34be"
MACOS26_URL="https://github.com/socheatsok78/macos-sdks/releases/download/rolling/MacOSX26.5.sdk.tar.xz"
MACOS26_SHA256="e3dfe99521e8587b1eb820c5d8e21fa3721e629c8fe61e9ea4a89315ae249190"

log() { echo "deps: $*"; }
die() { echo "ERROR: deps: $*" >&2; exit 1; }

if [ "$NO_APT" != "1" ] && command -v apt-get >/dev/null 2>&1; then
    log "Ensuring Ubuntu build packages are installed..."
    SUDO=""
    [ "$(id -u)" -ne 0 ] && command -v sudo >/dev/null 2>&1 && SUDO="sudo"
    $SUDO apt-get update -qq
    $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        clang-19 lld-19 llvm-19 python3 make autoconf automake bison flex gawk m4 tcsh unifdef \
        perl git curl rsync tar xz-utils zlib1g-dev patch build-essential ca-certificates \
        || $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        clang lld llvm python3 make autoconf automake bison flex gawk m4 tcsh unifdef \
        perl git curl rsync tar xz-utils zlib1g-dev patch build-essential ca-certificates
fi

mkdir -p "$SRC_DEPS/stage1/host/bin"

fetch_commit() {
    local dest="$1" url="$2" commit="$3"
    if [ "$FORCE_FRESH" != "1" ] && [ -d "$dest/.git" ] && [ "$(git -C "$dest" rev-parse -q --verify HEAD 2>/dev/null || true)" = "$commit" ]; then
        return 0
    fi
    log "Fetching $(basename "$dest") @ ${commit:0:10}"
    rm -rf "$dest"
    git init -q "$dest"
    git -C "$dest" remote add origin "$url"
    git -C "$dest" fetch -q --depth 1 origin "$commit" || die "Failed to fetch $commit from $url"
    git -C "$dest" -c advice.detachedHead=false checkout -q FETCH_HEAD
}

fetch_commit "$SRC_DEPS/AvailabilityVersions" https://github.com/apple-oss-distributions/AvailabilityVersions.git 5d9baee345b3bc72b26c71adc65f94f2d5e9ced2
fetch_commit "$SRC_DEPS/libdispatch"          https://github.com/apple-oss-distributions/libdispatch.git          a641558f447659d90ad002ef0ee6f0212273fbfc
fetch_commit "$SRC_DEPS/libpthread"           https://github.com/apple-oss-distributions/libpthread.git           a6c70ca0e544347a0377babf748f831577ec24f9

# Host tool: mig / migcom (Apple's does not build on glibc; markmentovai port does)
if [ ! -x "$SRC_DEPS/stage1/host/bin/mig" ] || [ ! -x "$SRC_DEPS/stage1/host/bin/migcom" ]; then
    fetch_commit "$SRC_DEPS/mm_bootstrap_cmds" https://github.com/markmentovai/bootstrap_cmds f337e600741638896fb6056ce87c6479f74b89a3
    log "Building mig & migcom..."
    (
        cd "$SRC_DEPS/mm_bootstrap_cmds"
        autoreconf --install
        sh configure --prefix="$SRC_DEPS/stage1/host"
        make -j"$JOBS"
        make install
    ) > "$SRC_DEPS/mig-build.log" 2>&1 || die "mig build failed, see $SRC_DEPS/mig-build.log"
fi

# Host tool: tcsh (XNU doconf uses csh)
if [ ! -x "$SRC_DEPS/stage1/host/bin/tcsh" ]; then
    if command -v tcsh >/dev/null 2>&1; then
        ln -sfn "$(command -v tcsh)" "$SRC_DEPS/stage1/host/bin/tcsh"
    else
        fetch_commit "$SRC_DEPS/tcsh" https://github.com/tcsh-org/tcsh.git b7db07931546178c4cb2542b5fc850c483628ed5
        log "Building tcsh..."
        (cd "$SRC_DEPS/tcsh" && ./configure --prefix="$SRC_DEPS/stage1/host" && make -j"$JOBS") > "$SRC_DEPS/tcsh-build.log" 2>&1 \
            || die "tcsh build failed, see $SRC_DEPS/tcsh-build.log"
        cp -f "$SRC_DEPS/tcsh/tcsh" "$SRC_DEPS/stage1/host/bin/tcsh"
    fi
fi

# Host tool: unifdef
if [ ! -x "$SRC_DEPS/stage1/host/bin/unifdef" ]; then
    if command -v unifdef >/dev/null 2>&1; then
        ln -sfn "$(command -v unifdef)" "$SRC_DEPS/stage1/host/bin/unifdef"
    else
        fetch_commit "$SRC_DEPS/unifdef" https://github.com/fanf2/unifdef.git 08d12cd3059fe072929ea001ad9833f5487fd355
        log "Building unifdef..."
        [ -f "$SRC_DEPS/unifdef/version.h" ] || \
            printf '"@(#) $Version: unifdef-2.12 $\\n"\n"@(#) $Date: 2020-11-06 11:22:51 +0000 $\\n"\n' > "$SRC_DEPS/unifdef/version.h"
        cc -std=gnu11 -O2 -w -o "$SRC_DEPS/stage1/host/bin/unifdef" "$SRC_DEPS/unifdef/unifdef.c"
    fi
fi

# MacOSX13.3.sdk Kernel.framework headers
if [ ! -d "$SRC_DEPS/MacOSX13.3.sdk/System/Library/Frameworks/Kernel.framework/Headers/DriverKit" ]; then
    log "Downloading MacOSX13.3.sdk (Kernel.framework headers only)..."
    curl -L --fail --retry 3 -o "$SRC_DEPS/macos13.tar.xz" "$MACOS13_URL" || die "Download failed: $MACOS13_URL"
    echo "$MACOS13_SHA256  $SRC_DEPS/macos13.tar.xz" | sha256sum -c --quiet || die "SHA-256 mismatch for MacOSX13.3.sdk"
    tar -C "$SRC_DEPS" -xJf "$SRC_DEPS/macos13.tar.xz" --wildcards '*MacOSX13.3.sdk/System/Library/Frameworks/Kernel.framework*'
    rm -f "$SRC_DEPS/macos13.tar.xz"
fi

# MacOSX26.5.sdk Kernel.framework headers (DriverKit iig output for xnu-12377)
if [ ! -d "$SRC_DEPS/MacOSX26.5.sdk/System/Library/Frameworks/Kernel.framework/Headers/DriverKit" ]; then
    log "Downloading MacOSX26.5.sdk (Kernel.framework headers only)..."
    curl -L --fail --retry 3 -o "$SRC_DEPS/macos26.tar.xz" "$MACOS26_URL" || die "Download failed: $MACOS26_URL"
    echo "$MACOS26_SHA256  $SRC_DEPS/macos26.tar.xz" | sha256sum -c --quiet || die "SHA-256 mismatch for MacOSX26.5.sdk"
    tar -C "$SRC_DEPS" -xJf "$SRC_DEPS/macos26.tar.xz" --wildcards '*MacOSX26.5.sdk/System/Library/Frameworks/Kernel.framework*'
    rm -f "$SRC_DEPS/macos26.tar.xz"
fi

# iPhoneOS16.5.sdk
if [ ! -d "$THEOS_SDK/usr/include" ]; then
    log "Fetching iPhoneOS16.5.sdk from theos/sdks..."
    mkdir -p "$(dirname "$THEOS_SDK")"
    tmp_sdks="$WORK/theos-sdks-tmp"
    rm -rf "$tmp_sdks"
    git clone --depth 1 https://github.com/theos/sdks.git "$tmp_sdks"
    mv "$tmp_sdks/iPhoneOS16.5.sdk" "$THEOS_SDK"
    rm -rf "$tmp_sdks"
fi

# ARM64 Mach-O cctools (ld64, libtool, nm, strip, otool, etc.)
have_cctools() {
    local d="$1"
    [ -x "$d/aarch64-apple-darwin-ld" ] || [ -x "$d/ld" ]
}

if [ "$FORCE_FRESH" != "1" ]; then
    for cand in "$CCTOOLS" /opt/arm64e-tools/bin "${THEOS:-$HOME/theos}/toolchain/linux/iphone/bin" "$CCTOOLS_DIR/linux/iphone/bin"; do
        if [ -n "$cand" ] && have_cctools "$cand"; then
            log "Using existing cctools at $cand"
            exit 0
        fi
    done
fi

if ! have_cctools "$CCTOOLS_DIR/linux/iphone/bin"; then
    log "Downloading prebuilt Linux x86_64 ARM64 Mach-O toolchain from theos/toolchains..."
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
    [ -n "$tc_url" ] || die "Could not find Linux x86_64 toolchain asset at github.com/theos/toolchains. Install theos Linux toolchain and set CCTOOLS=..."
    tc_arc="$WORK/theos-toolchain.tar"
    curl -L --fail --retry 3 -o "$tc_arc" "$tc_url" || die "Failed to download $tc_url"
    case "$tc_url" in
        *.tar.xz)  tar -xJf "$tc_arc" -C "$CCTOOLS_DIR" ;;
        *.tar.gz)  tar -xzf "$tc_arc" -C "$CCTOOLS_DIR" ;;
        *.tar.zst) tar --zstd -xf "$tc_arc" -C "$CCTOOLS_DIR" ;;
        *)         tar -xf "$tc_arc" -C "$CCTOOLS_DIR" ;;
    esac
    rm -f "$tc_arc"
    log "Extracted toolchain into $CCTOOLS_DIR"
fi

log "All XNU dependencies ready."
