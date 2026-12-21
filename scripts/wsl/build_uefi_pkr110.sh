#!/usr/bin/env bash
# build_uefi_pkr110.sh — Build BootShim.bin (256 B) and optionally Project-Silicium
# Mu-Silicium UEFI firmware volume (3 MiB uefi_fd.bin) for OnePlus Ace 5 Pro (pkr110).
#
# Usage:
#   build_uefi_pkr110.sh --bootshim-only [--out-dir DIR]
#   build_uefi_pkr110.sh [--phone-uefi DIR] [--mu-dir DIR] [--out-dir DIR]
#
# BootShim parameters (verified against reference pkr110 BootShim.bin):
#   REQUIRES_KERNEL_HEADER=1
#   FD_BASE=0xa7100000
#   FD_SIZE=0x300000
#   PAYLOAD_BASE=0xf0000000
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
WORK="${WORK:-$HOME/pkr110-oneclick}"
OUT_DIR="${OUT_DIR:-$WORK/out}"
MU_DIR="${MU_DIR:-$WORK/Mu-Silicium}"
PHONE_UEFI="${PHONE_UEFI:-$REPO/inputs/phone-pull/uefi}"
BOOTSHIM_ONLY=0

FD_BASE="${FD_BASE:-0xa7100000}"
FD_SIZE="${FD_SIZE:-0x300000}"
PAYLOAD_BASE="${PAYLOAD_BASE:-0xf0000000}"
REQUIRES_KERNEL_HEADER="${REQUIRES_KERNEL_HEADER:-1}"

while [ $# -gt 0 ]; do
    case "$1" in
        --bootshim-only) BOOTSHIM_ONLY=1; shift ;;
        --out-dir)       OUT_DIR="$2"; shift 2 ;;
        --mu-dir)        MU_DIR="$2"; shift 2 ;;
        --phone-uefi)    PHONE_UEFI="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "ERROR: Unknown argument: $1" >&2
            exit 1
            ;;
    esac
done

mkdir -p "$OUT_DIR"

pick_tool() {
    for c in "$@"; do
        if [ -x "$c" ]; then echo "$c"; return 0; fi
        if command -v "$c" >/dev/null 2>&1; then command -v "$c"; return 0; fi
    done
    return 1
}

CLANG="$(pick_tool "${XNU_CLANG_DIR:-}/clang" /usr/lib/llvm-19/bin/clang clang-19 clang)" || {
    echo "ERROR: clang not found (install clang / llvm-19)" >&2; exit 1;
}
OBJCOPY="$(pick_tool "${XNU_CLANG_DIR:-}/llvm-objcopy" /usr/lib/llvm-19/bin/llvm-objcopy llvm-objcopy-19 llvm-objcopy aarch64-linux-gnu-objcopy)" || {
    echo "ERROR: llvm-objcopy / aarch64-linux-gnu-objcopy not found" >&2; exit 1;
}

echo "=== Building BootShim.bin (pkr110) ==="
echo "  CC           : $CLANG"
echo "  OBJCOPY      : $OBJCOPY"
echo "  FD_BASE      : $FD_BASE"
echo "  FD_SIZE      : $FD_SIZE"
echo "  PAYLOAD_BASE : $PAYLOAD_BASE"

BS_SRC="$REPO/uefi/BootShim/BootShim.S"
[ -f "$BS_SRC" ] || { echo "ERROR: Missing $BS_SRC" >&2; exit 1; }
BS_WORK="$OUT_DIR/.bootshim-build"
mkdir -p "$BS_WORK"

"$CLANG" --target=aarch64-linux-gnu -c "$BS_SRC" -o "$BS_WORK/BootShim.elf" \
    -DREQUIRES_KERNEL_HEADER="$REQUIRES_KERNEL_HEADER" \
    -DFD_BASE="$FD_BASE" \
    -DFD_SIZE="$FD_SIZE" \
    -DPAYLOAD_BASE="$PAYLOAD_BASE"
"$OBJCOPY" -O binary "$BS_WORK/BootShim.elf" "$OUT_DIR/BootShim.bin"
rm -rf "$BS_WORK"

BS_SZ="$(stat -c %s "$OUT_DIR/BootShim.bin")"
echo "  Built $OUT_DIR/BootShim.bin (${BS_SZ} B, SHA256=$(sha256sum "$OUT_DIR/BootShim.bin" | awk '{print $1}'))"

if [ "$BOOTSHIM_ONLY" = "1" ]; then
    exit 0
fi

echo "=== Checking phone UEFI DXE drivers for Mu-Silicium build ==="
if [ ! -d "$PHONE_UEFI/QcomPkg" ] && [ ! -d "$PHONE_UEFI/Binaries/pkr110/QcomPkg" ]; then
    echo "  [SKIP] Full uefi_fd.bin build skipped: no extracted phone UEFI drivers at $PHONE_UEFI"
    echo "         Run pull-phone.cmd first, then extract DXE drivers with scripts/windows/extract-uefi-drivers.py."
    echo "         BootShim.bin IS ready at $OUT_DIR/BootShim.bin."
    exit 0
fi

echo "=== Building Mu-Silicium pkr110Pkg -> uefi_fd.bin (3 MiB) ==="
for t in git python3 make; do
    command -v "$t" >/dev/null 2>&1 || { echo "ERROR: Missing $t" >&2; exit 1; }
done

if [ ! -d "$MU_DIR/.git" ]; then
    echo "  Cloning Project-Silicium/Mu-Silicium into $MU_DIR (this takes several GB)..."
    git clone --depth 1 --recurse-submodules https://github.com/Project-Silicium/Mu-Silicium.git "$MU_DIR"
fi

rm -rf "$MU_DIR/Platforms/OnePlus/pkr110Pkg" "$MU_DIR/Binaries/pkr110"
mkdir -p "$MU_DIR/Platforms/OnePlus" "$MU_DIR/Binaries"
cp -r "$REPO/uefi/pkr110Pkg" "$MU_DIR/Platforms/OnePlus/pkr110Pkg"
if [ -d "$PHONE_UEFI/Binaries/pkr110" ]; then
    cp -r "$PHONE_UEFI/Binaries/pkr110" "$MU_DIR/Binaries/pkr110"
else
    cp -r "$PHONE_UEFI" "$MU_DIR/Binaries/pkr110"
fi

if [ ! -d "$MU_DIR/.venv" ]; then
    python3 -m venv "$MU_DIR/.venv"
    "$MU_DIR/.venv/bin/pip" install -q --upgrade pip -r "$MU_DIR/pip-requirements.txt"
fi

(
    cd "$MU_DIR"
    export CLANGPDB_AARCH64_PREFIX=aarch64-linux-gnu-
    "$MU_DIR/.venv/bin/python3" Platforms/OnePlus/pkr110Pkg/DeviceBuild.py --update -t DEBUG > "$MU_DIR/update-pkr110.log" 2>&1
    "$MU_DIR/.venv/bin/python3" build_uefi.py -d pkr110 -r DEBUG > "$MU_DIR/build-pkr110.log" 2>&1
)

FD_OUT="$MU_DIR/Build/pkr110Pkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
if [ ! -f "$FD_OUT" ]; then
    echo "ERROR: Expected UEFI FD not found at $FD_OUT (check $MU_DIR/build-pkr110.log)" >&2
    exit 1
fi
FD_SZ="$(stat -c %s "$FD_OUT")"
if [ "$FD_SZ" != "$((0x300000))" ]; then
    echo "ERROR: Unexpected UEFI FD size $FD_SZ (expected 3145728 B)" >&2
    exit 1
fi
cp -f "$FD_OUT" "$OUT_DIR/uefi_fd.bin"
echo "  Built $OUT_DIR/uefi_fd.bin (${FD_SZ} B)"
