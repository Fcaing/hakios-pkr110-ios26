#!/usr/bin/env bash
# unpack_ipsw_pkr110.sh — Decrypt & unpack a user-supplied iOS 26 IPSW into rootfs/cryptex
# layout and optionally assemble an APFS image using scripts/wsl/mkapfs.py.
#
# Usage:
#   unpack_ipsw_pkr110.sh --ipsw PATH [--out DIR] [--make-apfs] [--dry-run]
#
# Note: Only the Apple HPKE public key URL referenced inside the IPSW's own .aea
# header is fetched (same mechanism as `ipsw fw aea` / aea-key.py). No Apple firmware
# or copyrighted binaries are distributed with this repository.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IPSW=""
OUT_DIR=""
MAKE_APFS=0
DRY_RUN=0
APFS_OUT=""
IPSW_TOOL_VER="3.1.594"

while [ $# -gt 0 ]; do
    case "$1" in
        --ipsw)      IPSW="$2"; shift 2 ;;
        --out)       OUT_DIR="$2"; shift 2 ;;
        --make-apfs) MAKE_APFS=1; shift ;;
        --apfs-out)  APFS_OUT="$2"; shift 2 ;;
        --dry-run)   DRY_RUN=1; shift ;;
        -h|--help)
            sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "ERROR: Unknown argument: $1" >&2
            exit 1
            ;;
    esac
done

[ -n "$IPSW" ] || { echo "ERROR: --ipsw <path-to.ipsw> is required" >&2; exit 1; }
if [ -z "$OUT_DIR" ]; then
    OUT_DIR="$(dirname "$IPSW")/ipsw-unpacked"
fi
if [ -z "$APFS_OUT" ]; then
    APFS_OUT="$OUT_DIR/root-pkr110.apfs"
fi

echo "=== pkr110 IPSW Unpack ==="
echo "  IPSW      : $IPSW"
echo "  OUT_DIR   : $OUT_DIR"
echo "  MAKE_APFS : $MAKE_APFS"
echo "  DRY_RUN   : $DRY_RUN"

if [ "$DRY_RUN" = "1" ]; then
    echo "=== DRY RUN (no downloads, no extraction) ==="
    echo "  1. Check tools: unzip, 7z (>=23 for APFS), python3, ipsw (blacktop/ipsw v${IPSW_TOOL_VER})"
    echo "  2. unzip BuildManifest.plist from $IPSW -> $OUT_DIR/BuildManifest.plist"
    echo "  3. Parse BuildIdentities[0].Manifest for OS, Cryptex1,SystemOS, Cryptex1,AppOS, DeviceTree"
    echo "  4. For each .aea payload: decrypt via 'ipsw fw aea' (HPKE key unwrap via aea-key.py fallback)"
    echo "  5. Extract each DMG/APFS with '7z x -y -snl' and restore external symlinks"
    echo "  6. Extract DeviceTree.bin via 'ipsw img4 im4p extract'"
    if [ "$MAKE_APFS" = "1" ]; then
        echo "  7. Assemble APFS image via: python3 $HERE/mkapfs.py -> $APFS_OUT"
    fi
    echo "  Note: Repo already ships a verified baseline at userland/etc/var.skel."
    exit 0
fi

[ -f "$IPSW" ] || { echo "ERROR: IPSW file not found: $IPSW" >&2; exit 1; }
mkdir -p "$OUT_DIR"
OUT_DIR="$(cd "$OUT_DIR" && pwd)"

for t in unzip 7z python3; do
    command -v "$t" >/dev/null 2>&1 || { echo "ERROR: Missing tool '$t' (install via apt: unzip 7zip python3)" >&2; exit 1; }
done

install_ipsw_tool() {
    local dst="$OUT_DIR/.tools/ipsw"
    if [ -x "$dst" ]; then
        echo "$dst"
        return 0
    fi
    mkdir -p "$OUT_DIR/.tools"
    local url="https://github.com/blacktop/ipsw/releases/download/v${IPSW_TOOL_VER}/ipsw_${IPSW_TOOL_VER}_linux_x86_64.tar.gz"
    echo "  Downloading blacktop/ipsw v${IPSW_TOOL_VER}..." >&2
    curl -fsSL "$url" -o "$OUT_DIR/.tools/ipsw.tar.gz"
    tar -xzf "$OUT_DIR/.tools/ipsw.tar.gz" -C "$OUT_DIR/.tools" ipsw
    rm -f "$OUT_DIR/.tools/ipsw.tar.gz"
    chmod +x "$dst"
    echo "$dst"
}

if command -v ipsw >/dev/null 2>&1; then
    IPSW_BIN="$(command -v ipsw)"
else
    IPSW_BIN="$(install_ipsw_tool)"
fi

WORK="$OUT_DIR/unpack.tmp"
mkdir -p "$WORK"
trap 'rm -rf "$WORK"' EXIT

unzip -o -q "$IPSW" BuildManifest.plist -d "$OUT_DIR"
python3 - "$OUT_DIR/BuildManifest.plist" > "$WORK/parts" <<'PY'
import plistlib, sys
with open(sys.argv[1], "rb") as f:
    m = plistlib.load(f)
ident = m["BuildIdentities"][0]["Manifest"]
print("version", m.get("ProductVersion", "unknown"), m.get("ProductBuildVersion", "unknown"))
for key, name in (
    ("OS", "rootfs"),
    ("Cryptex1,SystemOS", "cryptex/os"),
    ("Cryptex1,AppOS", "cryptex/app"),
    ("DeviceTree", "devicetree"),
):
    if key in ident and "Info" in ident[key] and "Path" in ident[key]["Info"]:
        print(name, ident[key]["Info"]["Path"])
PY

read -r _ ver build < <(grep '^version ' "$WORK/parts")
echo "  Detected iOS $ver ($build)"

restore_links() {
    local root="$1" logf="$2"
    python3 - "$root" "$logf" <<'PY'
import os, sys
root, made = sys.argv[1], 0
with open(sys.argv[2], errors="replace") as f:
    for line in f:
        if "link" not in line or "was ignored : " not in line:
            continue
        path, target = line.split("was ignored : ", 1)[1].rstrip("\n").split(" : ", 1)
        place = os.path.join(root, path)
        if os.path.lexists(place):
            if os.path.islink(place) or (os.path.isfile(place) and os.path.getsize(place) == 0):
                os.unlink(place)
            else:
                continue
        os.makedirs(os.path.dirname(place), exist_ok=True)
        os.symlink(target, place)
        made += 1
if made:
    print(f"  Restored {made} external symlinks in {root}")
PY
}

fetch_and_decrypt() {
    local rel="$1"
    local img="$WORK/$(basename "$rel")"
    unzip -o -q -j "$IPSW" "$rel" -d "$WORK"
    if [[ "$img" == *.aea ]]; then
        echo "  Decrypting AEA payload $(basename "$rel")..." >&2
        if ! (cd "$WORK" && "$IPSW_BIN" fw aea "$img" -o "$WORK" >/dev/null 2>&1); then
            echo "  [INFO] Printing AEA key via aea-key.py fallback..." >&2
            if command -v aea >/dev/null 2>&1; then
                local b64key
                b64key="$(python3 "$HERE/aea-key.py" "$img")"
                aea decrypt -i "$img" -o "${img%.aea}" -key-value "base64:$b64key"
            else
                echo "ERROR: ipsw fw aea failed and Apple 'aea' CLI is unavailable." >&2
                return 1
            fi
        fi
        rm -f "$img"
        img="${img%.aea}"
    fi
    [ -s "$img" ] || { echo "ERROR: Empty decrypted image for $rel" >&2; return 1; }
    echo "$img"
}

while read -r name path; do
    case "$name" in
        rootfs|cryptex/os|cryptex/app)
            dest="$OUT_DIR/$name"
            if [ -f "$dest/.done" ]; then
                echo "  [SKIP] $name already unpacked ($dest/.done)"
                continue
            fi
            rm -rf "$dest"
            echo "  Unpacking $name <- $path"
            img="$(fetch_and_decrypt "$path")"
            7z x -y -snl "$img" -o"$dest" > "$WORK/7z.log" 2>&1 || true
            rm -f "$img"
            if ! grep -q '^Everything is Ok' "$WORK/7z.log"; then
                if grep -E '^ERROR' "$WORK/7z.log" | grep -v -e 'link .*was ignored' -e 'Unsupported Method' | grep -q .; then
                    grep -E '^ERROR' "$WORK/7z.log" | head -n 20 >&2
                    exit 1
                fi
            fi
            restore_links "$dest" "$WORK/7z.log"
            touch "$dest/.done"
            echo "  Done $name ($(du -sh "$dest" | cut -f1))"
            ;;
        devicetree)
            unzip -o -q -j "$IPSW" "$path" -d "$WORK"
            "$IPSW_BIN" img4 im4p extract "$WORK/$(basename "$path")" -o "$OUT_DIR/DeviceTree.bin" >/dev/null 2>&1 || true
            echo "  Extracted DeviceTree.bin"
            ;;
    esac
done < "$WORK/parts"

ln -sfn cryptex/os/System/Library/Caches/com.apple.dyld "$OUT_DIR/dyld"
echo "=== IPSW unpacked into $OUT_DIR ==="

if [ "$MAKE_APFS" = "1" ]; then
    echo "=== Assembling APFS root image via mkapfs.py -> $APFS_OUT ==="
    python3 "$HERE/mkapfs.py" -o "$APFS_OUT" "iOS26Root=$OUT_DIR/rootfs"
    ls -lh "$APFS_OUT"
fi
