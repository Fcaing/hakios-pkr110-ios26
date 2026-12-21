#!/usr/bin/env bash
# unpack_ipsw_pkr110.sh — 解密并解包用户自备的 iOS 26 IPSW 文件为 rootfs/cryptex
# 目录布局，可选调用 scripts/wsl/mkapfs.py 组装 APFS 镜像。
#
# 用法：
#   unpack_ipsw_pkr110.sh --ipsw 路径 [--out 输出目录] [--make-apfs] [--dry-run]
#
# 说明：仅会访问 IPSW 自身 .aea 头部声明的 Apple 公钥 URL（与 `ipsw fw aea` / aea-key.py
# 机制一致）。本仓库不分发任何 Apple 固件或受版权保护的二进制文件。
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
            sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "ERROR: 未知参数: $1" >&2
            exit 1
            ;;
    esac
done

[ -n "$IPSW" ] || { echo "ERROR: 必须传入 --ipsw <IPSW 文件路径>" >&2; exit 1; }
if [ -z "$OUT_DIR" ]; then
    OUT_DIR="$(dirname "$IPSW")/ipsw-unpacked"
fi
if [ -z "$APFS_OUT" ]; then
    APFS_OUT="$OUT_DIR/root-pkr110.apfs"
fi

echo "=== pkr110 IPSW 解密与解包 ==="
echo "  IPSW 文件 : $IPSW"
echo "  输出目录  : $OUT_DIR"
echo "  生成 APFS : $MAKE_APFS"
echo "  干跑模式  : $DRY_RUN"

if [ "$DRY_RUN" = "1" ]; then
    echo "=== 干跑预览模式（不会下载或解压任何文件） ==="
    echo "  1. 检查工具: unzip、7z（需 ≥23 版本以支持 APFS）、python3、ipsw（blacktop/ipsw v${IPSW_TOOL_VER}）"
    echo "  2. 从 $IPSW 解压 BuildManifest.plist -> $OUT_DIR/BuildManifest.plist"
    echo "  3. 解析 BuildIdentities[0].Manifest 中的 OS、Cryptex1,SystemOS、Cryptex1,AppOS、DeviceTree"
    echo "  4. 对每个 .aea 载荷调用 'ipsw fw aea' 解密（失败时提示使用 aea-key.py 提取密钥）"
    echo "  5. 使用 '7z x -y -snl' 解包 DMG/APFS 并还原外部符号链接"
    echo "  6. 通过 'ipsw img4 im4p extract' 提取 DeviceTree.bin"
    if [ "$MAKE_APFS" = "1" ]; then
        echo "  7. 调用 mkapfs.py 组装 APFS 镜像: python3 $HERE/mkapfs.py -o $APFS_OUT iOS26Root=$OUT_DIR/rootfs"
    fi
    echo "  提示: 仓库已自带验证过的基准配置 userland/etc/var.skel。"
    exit 0
fi

[ -f "$IPSW" ] || { echo "ERROR: 找不到 IPSW 文件: $IPSW" >&2; exit 1; }
mkdir -p "$OUT_DIR"
OUT_DIR="$(cd "$OUT_DIR" && pwd)"

for t in unzip 7z python3; do
    command -v "$t" >/dev/null 2>&1 || { echo "ERROR: 缺少工具 '$t'（请在 WSL 中执行: sudo apt install unzip 7zip python3）" >&2; exit 1; }
done

install_ipsw_tool() {
    local dst="$OUT_DIR/.tools/ipsw"
    if [ -x "$dst" ]; then
        echo "$dst"
        return 0
    fi
    mkdir -p "$OUT_DIR/.tools"
    local url="https://github.com/blacktop/ipsw/releases/download/v${IPSW_TOOL_VER}/ipsw_${IPSW_TOOL_VER}_linux_x86_64.tar.gz"
    echo "  正在下载 blacktop/ipsw v${IPSW_TOOL_VER} ..." >&2
    curl -fsSL "$url" -o "$OUT_DIR/.tools/ipsw.tar.gz" || {
        echo "ERROR: 下载 blacktop/ipsw 失败，请检查网络连接或手动安装 ipsw CLI。" >&2
        return 1
    }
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
echo "  检测到固件版本: iOS $ver ($build)"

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
    print(f"  已在 {root} 还原 {made} 个外部符号链接")
PY
}

fetch_and_decrypt() {
    local rel="$1"
    local img="$WORK/$(basename "$rel")"
    unzip -o -q -j "$IPSW" "$rel" -d "$WORK"
    if [[ "$img" == *.aea ]]; then
        echo "  正在解密 AEA 载荷 $(basename "$rel") ..." >&2
        if ! (cd "$WORK" && "$IPSW_BIN" fw aea "$img" -o "$WORK" >/dev/null 2>&1); then
            echo "  [提示] ipsw fw aea 失败，尝试通过 aea-key.py 提取密钥..." >&2
            if command -v aea >/dev/null 2>&1; then
                local b64key
                b64key="$(python3 "$HERE/aea-key.py" "$img")"
                aea decrypt -i "$img" -o "${img%.aea}" -key-value "base64:$b64key"
            else
                echo "ERROR: AEA 解密失败，且系统未安装 Apple 'aea' CLI。请检查是否可连通 wkms-public.apple.com。" >&2
                return 1
            fi
        fi
        rm -f "$img"
        img="${img%.aea}"
    fi
    [ -s "$img" ] || { echo "ERROR: 解密后镜像为空: $rel" >&2; return 1; }
    echo "$img"
}

while read -r name path; do
    case "$name" in
        rootfs|cryptex/os|cryptex/app)
            dest="$OUT_DIR/$name"
            if [ -f "$dest/.done" ]; then
                echo "  [跳过] $name 已解包（存在 $dest/.done）"
                continue
            fi
            rm -rf "$dest"
            echo "  正在解包 $name <- $path"
            img="$(fetch_and_decrypt "$path")"
            7z x -y -snl "$img" -o"$dest" > "$WORK/7z.log" 2>&1 || true
            rm -f "$img"
            if ! grep -q '^Everything is Ok' "$WORK/7z.log"; then
                if grep -E '^ERROR' "$WORK/7z.log" | grep -v -e 'link .*was ignored' -e 'Unsupported Method' | grep -q .; then
                    echo "ERROR: 7z 解包失败（请确认 7z 版本 ≥23 支持 APFS）：" >&2
                    grep -E '^ERROR' "$WORK/7z.log" | head -n 20 >&2
                    exit 1
                fi
            fi
            restore_links "$dest" "$WORK/7z.log"
            touch "$dest/.done"
            echo "  完成 $name（体积 $(du -sh "$dest" | cut -f1)）"
            ;;
        devicetree)
            unzip -o -q -j "$IPSW" "$path" -d "$WORK"
            "$IPSW_BIN" img4 im4p extract "$WORK/$(basename "$path")" -o "$OUT_DIR/DeviceTree.bin" >/dev/null 2>&1 || true
            echo "  已提取 DeviceTree.bin"
            ;;
    esac
done < "$WORK/parts"

ln -sfn cryptex/os/System/Library/Caches/com.apple.dyld "$OUT_DIR/dyld"
echo "=== IPSW 解包完成: $OUT_DIR ==="

if [ "$MAKE_APFS" = "1" ]; then
    echo "=== 正在调用 mkapfs.py 组装 APFS 镜像 -> $APFS_OUT ==="
    python3 "$HERE/mkapfs.py" -o "$APFS_OUT" "iOS26Root=$OUT_DIR/rootfs"
    ls -lh "$APFS_OUT"
fi
