#!/usr/bin/env bash
# unpack_ipsw_pkr110.sh — 高速解密并解包用户自备的 iOS 26 IPSW 文件为 rootfs/cryptex
# 目录布局（自动在 WSL2 原生 ext4 中零拷贝直读 + 多线程 AEA 解密 + 多线程 7z 解包，
# 实时输出 [PROGRESS] 百分比/速度/ETA），可选调用 scripts/wsl/mkapfs.py 组装 APFS 镜像。
#
# 用法：
#   unpack_ipsw_pkr110.sh --ipsw 路径 [--out 输出目录] [--wsl-work 目录] [--make-apfs] [--keep-dmg] [--dry-run]
#
# 说明：仅会访问 IPSW 自身 .aea 头部声明的 Apple 公钥 URL（与 `ipsw fw aea` / aea-key.py
# 机制一致）。本仓库不分发任何 Apple 固件或受版权保护的二进制文件。
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IPSW=""
OUT_DIR=""
WSL_WORK="${WSL_WORK:-$HOME/pkr110-oneclick/ipsw-unpacked}"
MAKE_APFS=0
UNPACK_TREE=0
KEEP_DMG=0
DRY_RUN=0
FORCE=0
REUNPACKED=0
APFS_OUT=""
IPSW_TOOL_VER="3.1.594"
export PYTHONUNBUFFERED=1

progress() {
    local pct="$1"; shift
    printf '[PROGRESS] %d | %s\n' "$pct" "$*"
}

while [ $# -gt 0 ]; do
    case "$1" in
        --ipsw)        IPSW="$2"; shift 2 ;;
        --out)         OUT_DIR="$2"; shift 2 ;;
        --wsl-work)    WSL_WORK="$2"; shift 2 ;;
        --make-apfs)   MAKE_APFS=1; shift ;;
        --unpack-tree) UNPACK_TREE=1; shift ;;
        --apfs-out)    APFS_OUT="$2"; shift 2 ;;
        --keep-dmg)    KEEP_DMG=1; shift ;;
        --force)       FORCE=1; shift ;;
        --dry-run)     DRY_RUN=1; shift ;;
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

DMG_ONLY=0
if [ "$MAKE_APFS" = "0" ] && [ "$UNPACK_TREE" = "0" ]; then
    DMG_ONLY=1
    KEEP_DMG=1
fi

if [ -z "$OUT_DIR" ]; then
    if [ -n "$IPSW" ]; then
        OUT_DIR="$(dirname "$IPSW")/ipsw-unpacked"
    else
        OUT_DIR="$WSL_WORK"
    fi
fi

echo "=== pkr110 IPSW 高速解密与解包 ==="
echo "  IPSW 文件 : ${IPSW:-（未指定，尝试沿用本地缓存）}"
echo "  输出目录  : $OUT_DIR"
echo "  运行模式  : $([ "$DMG_ONLY" = "1" ] && echo "高速 DMG 解密模式（推荐，省 ~35 GiB 空间，第 9/10 步直接复用）" || echo "完整目录树解包模式")"
echo "  生成 APFS : $MAKE_APFS"
echo "  保留 DMG  : $KEEP_DMG"
echo "  强制重解  : $FORCE"
echo "  干跑模式  : $DRY_RUN"

if [ "$DRY_RUN" = "1" ]; then
    echo "=== 干跑预览模式（不会下载或解压任何文件） ==="
    echo "  1. 优先使用 fast_aea_decrypt.py（ZIP_STORED 零拷贝直读 + 多线程 AEA 解密 + liblzfse）"
    echo "  2. 若输出位于 /mnt/*，自动在 WSL2 原生 ext4 目录 ($WSL_WORK) 中处理"
    if [ "$DMG_ONLY" = "1" ]; then
        echo "  3. 高速直解 dmgs/{os,systemos,appos}.dmg 并校验 APFS NXSB 魔数（跳过 21 GiB 目录树解包与 14 GiB 单容器 APFS）"
        echo "  4. 直接解析 IM4P 提取 DeviceTree.bin 与 BuildManifest.plist"
    else
        echo "  3. 使用 7z x -y -snl -mmt=on -bsp1 多线程解包 DMG/APFS 并实时输出进度"
        echo "  4. 直接解析 IM4P 提取 DeviceTree.bin（无需下载外部 ipsw CLI）"
        if [ "$MAKE_APFS" = "1" ]; then
            echo "  5. 调用 mkapfs.py 组装 root-pkr110.apfs 并导出到 Windows 输出目录（导出后清理 WSL 重复副本）"
        fi
    fi
    exit 0
fi

mkdir -p "$OUT_DIR"
OUT_DIR="$(cd "$OUT_DIR" && pwd)"

for t in unzip 7z python3; do
    command -v "$t" >/dev/null 2>&1 || { echo "ERROR: 缺少工具 '$t'（请在 WSL 中执行: sudo apt install unzip 7zip python3 liblzfse1 python3-cryptography）" >&2; exit 1; }
done

# 若目标输出在 Windows 挂载盘 (/mnt/c 等)，中间工作与解包目录切到原生 WSL2 ext4 以提速 10x~30x
WIN_EXPORT_DIR=""
if [[ "$OUT_DIR" =~ ^/mnt/[a-zA-Z]/ ]]; then
    STAGE_DIR="$WSL_WORK"
    WIN_EXPORT_DIR="$OUT_DIR"
    echo "  加速目录  : $STAGE_DIR（WSL2 原生 ext4 高速磁盘）"
    echo "  导出目录  : $WIN_EXPORT_DIR"
else
    STAGE_DIR="$OUT_DIR"
fi
mkdir -p "$STAGE_DIR"
STAGE_DIR="$(cd "$STAGE_DIR" && pwd)"

if [ -z "$APFS_OUT" ]; then
    APFS_OUT="$STAGE_DIR/root-pkr110.apfs"
fi

CACHE_DMGS=0
if [ -s "$STAGE_DIR/dmgs/os.dmg" ] && [ -s "$STAGE_DIR/dmgs/systemos.dmg" ] && [ -s "$STAGE_DIR/dmgs/appos.dmg" ] \
   && [ -f "$STAGE_DIR/BuildManifest.plist" ]; then
    CACHE_DMGS=1
fi

CACHE_TREE=0
if [ -f "$STAGE_DIR/.done-rootfs" ] && [ -f "$STAGE_DIR/.done-cryptex_os" ] && [ -f "$STAGE_DIR/.done-cryptex_app" ] \
   && [ -f "$STAGE_DIR/BuildManifest.plist" ] && [ -d "$STAGE_DIR/rootfs" ] \
   && [ -d "$STAGE_DIR/cryptex/os" ] && [ -d "$STAGE_DIR/cryptex/app" ]; then
    CACHE_TREE=1
fi

CACHE_COMPLETE=0
if [ "$DMG_ONLY" = "1" ]; then
    if [ "$CACHE_DMGS" = "1" ] || [ "$CACHE_TREE" = "1" ]; then
        CACHE_COMPLETE=1
    fi
elif [ "$CACHE_TREE" = "1" ]; then
    CACHE_COMPLETE=1
fi

if [ "$FORCE" = "1" ]; then
    echo "  [强制] 正在清理旧解包与 DMG 缓存并重新解密..."
    rm -rf "$STAGE_DIR/rootfs" "$STAGE_DIR/cryptex" "$STAGE_DIR/dmgs" "$STAGE_DIR/DeviceTree.bin" \
           "$STAGE_DIR/BuildManifest.plist" "$STAGE_DIR/.done-"* "$STAGE_DIR/root-pkr110.apfs"
    CACHE_DMGS=0
    CACHE_TREE=0
    CACHE_COMPLETE=0
fi

# 检查 IPSW 身份签名，切换了不同 IPSW 时自动重解
ID_FILE="$STAGE_DIR/.ipsw-id"
if [ -n "$IPSW" ]; then
    [ -f "$IPSW" ] || { echo "ERROR: 找不到 IPSW 文件: $IPSW" >&2; exit 1; }
    IPSW_SIZE="$(stat -c '%s' "$IPSW")"
    IPSW_ID="$(basename "$IPSW")|${IPSW_SIZE}"
    if [ -f "$ID_FILE" ] && [ "$(cat "$ID_FILE" 2>/dev/null || true)" != "$IPSW_ID" ]; then
        echo "  [提示] 检测到 IPSW 文件已变更，清理旧解包与 DMG 缓存..."
        rm -rf "$STAGE_DIR/rootfs" "$STAGE_DIR/cryptex" "$STAGE_DIR/dmgs" "$STAGE_DIR/DeviceTree.bin" \
               "$STAGE_DIR/BuildManifest.plist" "$STAGE_DIR/.done-"* "$STAGE_DIR/root-pkr110.apfs"
        CACHE_DMGS=0
        CACHE_TREE=0
        CACHE_COMPLETE=0
    fi
    printf '%s\n' "$IPSW_ID" > "$ID_FILE"
elif [ "$CACHE_COMPLETE" != "1" ]; then
    echo "ERROR: 必须传入 --ipsw <IPSW 文件路径>（且本地未检测到完整的 DMG 或已解包缓存）" >&2
    exit 1
else
    echo "  [沿用] 未指定新 .ipsw，检测到本地已有完整缓存: $STAGE_DIR"
fi

# 磁盘可用空间预检（避免 WSL2 写满导致 Errno 5 Input/output error / SIGSEGV）
check_free_space_gib() {
    local target_dir="$1" need_gib="$2" reason="$3"
    local avail_bytes
    avail_bytes="$(df -B1 --output=avail "$target_dir" 2>/dev/null | tail -n 1 | tr -d ' \r\n')"
    if [[ "$avail_bytes" =~ ^[0-9]+$ ]]; then
        local avail_gib=$((avail_bytes / 1073741824))
        echo "  磁盘预检  : $target_dir 当前可用约 ${avail_gib} GiB（${reason}建议 ≥${need_gib} GiB）"
        if [ "$avail_gib" -lt "$need_gib" ]; then
            echo "ERROR: 磁盘可用空间不足（可用 ${avail_gib} GiB < 需要 ${need_gib} GiB，原因: ${reason}）！" >&2
            echo "  建议: 清理 Windows/WSL2 空间后重试，或取消勾选「额外组装单容器 APFS」。" >&2
            exit 1
        fi
    fi
}
if [ "$DMG_ONLY" = "1" ] && [ "$CACHE_DMGS" = "0" ] && [ "$CACHE_TREE" = "0" ]; then
    check_free_space_gib "$STAGE_DIR" 16 "解密三容器 DMG"
elif [ "$MAKE_APFS" = "1" ] && { [ "$CACHE_TREE" = "0" ] || [ ! -s "$APFS_OUT" ]; }; then
    check_free_space_gib "$STAGE_DIR" 40 "完整解包并组装单容器 APFS"
elif [ "$UNPACK_TREE" = "1" ] && [ "$CACHE_TREE" = "0" ]; then
    check_free_space_gib "$STAGE_DIR" 28 "完整解包目录树"
fi

# 检测高速 Python 多线程 AEA 解密路径（python3-cryptography + liblzfse1）
FAST_AEA=0
if [ -f "$HERE/fast_aea_decrypt.py" ] && \
   python3 -c 'import cryptography, ctypes, ctypes.util; lib = ctypes.CDLL(ctypes.util.find_library("lzfse") or "liblzfse.so.1"); assert hasattr(lib, "lzfse_decode_buffer")' >/dev/null 2>&1; then
    FAST_AEA=1
    echo "  解密引擎  : fast_aea_decrypt.py（多线程 · 零拷贝直读）"
else
    echo "  解密引擎  : 回退模式 blacktop/ipsw（建议安装 liblzfse1 python3-cryptography 以启用多线程加速）"
fi

install_ipsw_tool() {
    local dst="$STAGE_DIR/.tools/ipsw"
    if [ -x "$dst" ]; then
        echo "$dst"
        return 0
    fi
    mkdir -p "$STAGE_DIR/.tools"
    local url="https://github.com/blacktop/ipsw/releases/download/v${IPSW_TOOL_VER}/ipsw_${IPSW_TOOL_VER}_linux_x86_64.tar.gz"
    echo "  正在下载 blacktop/ipsw v${IPSW_TOOL_VER} ..." >&2
    curl -fsSL "$url" -o "$STAGE_DIR/.tools/ipsw.tar.gz" || {
        echo "ERROR: 下载 blacktop/ipsw 失败，请检查网络连接或安装 liblzfse1 python3-cryptography。" >&2
        return 1
    }
    tar -xzf "$STAGE_DIR/.tools/ipsw.tar.gz" -C "$STAGE_DIR/.tools" ipsw
    rm -f "$STAGE_DIR/.tools/ipsw.tar.gz"
    chmod +x "$dst"
    echo "$dst"
}

IPSW_BIN=""
if [ "$FAST_AEA" != "1" ]; then
    if command -v ipsw >/dev/null 2>&1; then
        IPSW_BIN="$(command -v ipsw)"
    else
        IPSW_BIN="$(install_ipsw_tool)"
    fi
fi

WORK="$STAGE_DIR/unpack.tmp"
mkdir -p "$WORK"
trap 'rm -rf "$WORK"' EXIT

progress 1 "解析 BuildManifest.plist..."
if [ "$CACHE_COMPLETE" != "1" ] || [ ! -s "$STAGE_DIR/BuildManifest.plist" ]; then
    unzip -o -q "$IPSW" BuildManifest.plist -d "$STAGE_DIR"
fi
python3 - "$STAGE_DIR/BuildManifest.plist" > "$WORK/parts" <<'PY'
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

is_apfs_dmg() {
    local f="$1"
    [ -s "$f" ] || return 1
    local sig
    sig="$(dd if="$f" bs=1 skip=32 count=4 2>/dev/null || true)"
    [ "$sig" = "NXSB" ]
}

dmg_name_for_payload() {
    case "$1" in
        rootfs)      echo "os.dmg" ;;
        cryptex/os)  echo "systemos.dmg" ;;
        cryptex/app) echo "appos.dmg" ;;
        *)           echo "$(basename "$2" .aea)" ;;
    esac
}

unpack_payload() {
    local name="$1" rel="$2" p_dec0="$3" p_dec1="$4" p_ex0="$5" p_ex1="$6"
    local done_tag="$STAGE_DIR/.done-${name//\//_}"
    local dest="$STAGE_DIR/$name"

    if [ "$DMG_ONLY" = "1" ]; then
        local out_dmg_name out_dmg base
        out_dmg_name="$(dmg_name_for_payload "$name" "$rel")"
        mkdir -p "$STAGE_DIR/dmgs"
        out_dmg="$STAGE_DIR/dmgs/$out_dmg_name"
        if [ "$FORCE" = "0" ] && is_apfs_dmg "$out_dmg"; then
            echo "  [跳过] $out_dmg_name 已就绪且通过 APFS NXSB 校验"
            progress "$p_dec1" "$out_dmg_name 已缓存，跳过解密"
            return 0
        fi
        rm -f "$out_dmg"
        echo "  正在准备 $name -> dmgs/$out_dmg_name <- $rel"
        REUNPACKED=1
        base="$(basename "$rel")"
        if [[ "$rel" == *.aea ]]; then
            if [ "$FAST_AEA" = "1" ]; then
                python3 -u "$HERE/fast_aea_decrypt.py" decrypt \
                    --ipsw "$IPSW" --member "$rel" -o "$out_dmg" \
                    --progress-start "$p_dec0" --progress-end "$p_dec1" \
                    --label "解密 $out_dmg_name"
            else
                progress "$p_dec0" "提取 $base ..."
                unzip -o -q -j "$IPSW" "$rel" -d "$WORK"
                progress "$(( (p_dec0 + p_dec1) / 2 ))" "调用 ipsw fw aea 解密 $base ..."
                (cd "$WORK" && "$IPSW_BIN" fw aea "$WORK/$base" -o "$WORK" >/dev/null 2>&1) || {
                    echo "ERROR: AEA 解密失败。请安装 liblzfse1 python3-cryptography 或检查 wkms-public.apple.com 连通性。" >&2
                    return 1
                }
                rm -f "$WORK/$base"
                mv -f "$WORK/${base%.aea}" "$out_dmg"
                progress "$p_dec1" "解密 $out_dmg_name 完成"
            fi
        else
            progress "$p_dec0" "提取 $base ..."
            unzip -o -q -j "$IPSW" "$rel" -d "$WORK"
            mv -f "$WORK/$base" "$out_dmg"
            progress "$p_dec1" "提取 $out_dmg_name 完成"
        fi
        if ! is_apfs_dmg "$out_dmg"; then
            echo "ERROR: $out_dmg_name 校验失败（偏移 32 未检测到 APFS NXSB 魔数）！" >&2
            rm -f "$out_dmg"
            return 1
        fi
        echo "  完成 dmgs/$out_dmg_name（体积 $(du -sh "$out_dmg" | cut -f1)，NXSB 校验通过）"
        return 0
    fi

    if [ -f "$done_tag" ] && [ -d "$dest" ]; then
        echo "  [跳过] $name 已解包（存在 $(basename "$done_tag")）"
        progress "$p_ex1" "$name 已缓存，跳过解包"
        return 0
    fi

    rm -rf "$dest"
    mkdir -p "$dest"
    echo "  正在解包 $name <- $rel"
    REUNPACKED=1

    local base img
    base="$(basename "$rel")"
    if [[ "$rel" == *.aea ]]; then
        img="$WORK/${base%.aea}"
        if [ "$FAST_AEA" = "1" ]; then
            python3 -u "$HERE/fast_aea_decrypt.py" decrypt \
                --ipsw "$IPSW" --member "$rel" -o "$img" \
                --progress-start "$p_dec0" --progress-end "$p_dec1" \
                --label "解密 $name"
        else
            progress "$p_dec0" "提取 $base ..."
            unzip -o -q -j "$IPSW" "$rel" -d "$WORK"
            progress "$(( (p_dec0 + p_dec1) / 2 ))" "调用 ipsw fw aea 解密 $base ..."
            (cd "$WORK" && "$IPSW_BIN" fw aea "$WORK/$base" -o "$WORK" >/dev/null 2>&1) || {
                echo "ERROR: AEA 解密失败。请安装 liblzfse1 python3-cryptography 或检查 wkms-public.apple.com 连通性。" >&2
                return 1
            }
            rm -f "$WORK/$base"
            progress "$p_dec1" "解密 $name 完成"
        fi
    else
        img="$WORK/$base"
        progress "$p_dec0" "提取 $base ..."
        unzip -o -q -j "$IPSW" "$rel" -d "$WORK"
        progress "$p_dec1" "提取 $base 完成"
    fi

    [ -s "$img" ] || { echo "ERROR: 解密/提取后镜像为空: $rel" >&2; return 1; }

    local logf="$WORK/7z-${name//\//_}.log"
    local zrc=0
    python3 -u "$HERE/fast_aea_decrypt.py" run-7z \
        --archive "$img" --out "$dest" --log "$logf" \
        --progress-start "$p_ex0" --progress-end "$p_ex1" \
        --label "解包 $name" || zrc=$?

    if [ "$KEEP_DMG" = "1" ]; then
        mkdir -p "$STAGE_DIR/dmgs"
        case "$name" in
            rootfs)      mv -f "$img" "$STAGE_DIR/dmgs/os.dmg" ;;
            cryptex/os)  mv -f "$img" "$STAGE_DIR/dmgs/systemos.dmg" ;;
            cryptex/app) mv -f "$img" "$STAGE_DIR/dmgs/appos.dmg" ;;
            *)           mv -f "$img" "$STAGE_DIR/$(basename "$img")" ;;
        esac
    else
        rm -f "$img"
    fi

    if [ ! -s "$logf" ]; then
        echo "ERROR: 7z 解包未生成日志（run-7z 退出码 $zrc），请检查 fast_aea_decrypt.py 与 7z 环境。" >&2
        exit 1
    fi
    if ! grep -q '^Everything is Ok' "$logf"; then
        if grep -E '^ERROR' "$logf" | grep -v -e 'link .*was ignored' -e 'Unsupported Method' | grep -q .; then
            echo "ERROR: 7z 解包失败（退出码 $zrc，请确认 7z 版本 ≥23 支持 APFS）：" >&2
            grep -E '^ERROR' "$logf" | head -n 20 >&2
            exit 1
        fi
        if { [ "$zrc" -ne 0 ] && ! grep -q -e 'link .*was ignored' -e 'Unsupported Method' "$logf"; } \
           || [ -z "$(ls -A "$dest" 2>/dev/null)" ]; then
            echo "ERROR: 7z 解包异常终止（退出码 $zrc），日志末尾：" >&2
            tail -n 20 "$logf" >&2
            exit 1
        fi
    fi

    restore_links "$dest" "$logf"
    touch "$done_tag"
    echo "  完成 $name（体积 $(du -sh "$dest" | cut -f1)）"
}

# 进度区间分配（确保全局单调递增 0..100）
if [ "$DMG_ONLY" = "1" ]; then
    R_D0=2;  R_D1=62; R_E0=62; R_E1=62
    S_D0=62; S_D1=94; S_E0=94; S_E1=94
    A_D0=94; A_D1=97; A_E0=97; A_E1=97
    APFS_P0=99; APFS_P1=99
    EXP_P0=99; EXP_P1=100
elif [ "$MAKE_APFS" = "1" ]; then
    R_D0=2;  R_D1=32; R_E0=32; R_E1=56
    S_D0=56; S_D1=64; S_E0=64; S_E1=70
    A_D0=70; A_D1=71; A_E0=71; A_E1=72
    APFS_P0=72; APFS_P1=92
    EXP_P0=92; EXP_P1=100
else
    R_D0=2;  R_D1=42; R_E0=42; R_E1=74
    S_D0=74; S_D1=86; S_E0=86; S_E1=97
    A_D0=97; A_D1=98; A_E0=98; A_E1=99
    APFS_P0=99; APFS_P1=99
    EXP_P0=99; EXP_P1=100
fi

T_ALL_START="$(date +%s)"

if [ "$DMG_ONLY" = "1" ] && [ "$CACHE_DMGS" = "0" ] && [ "$CACHE_TREE" = "1" ] && [ "$FORCE" = "0" ]; then
    echo "  [沿用] 检测到本地已有完整解包目录树（无需重复解包）"
    if [ ! -s "$STAGE_DIR/DeviceTree.bin" ] && [ -n "$IPSW" ]; then
        dt_path="$(awk '$1=="devicetree"{print $2; exit}' "$WORK/parts")"
        if [ -n "$dt_path" ]; then
            if [ "$FAST_AEA" = "1" ]; then
                python3 -u "$HERE/fast_aea_decrypt.py" extract-im4p --ipsw "$IPSW" --member "$dt_path" -o "$STAGE_DIR/DeviceTree.bin"
            else
                unzip -o -q -j "$IPSW" "$dt_path" -d "$WORK"
                "$IPSW_BIN" img4 im4p extract "$WORK/$(basename "$dt_path")" -o "$STAGE_DIR/DeviceTree.bin" >/dev/null 2>&1 || true
            fi
        fi
    fi
else
while read -r name path; do
    case "$name" in
        rootfs)
            unpack_payload "$name" "$path" "$R_D0" "$R_D1" "$R_E0" "$R_E1"
            ;;
        cryptex/os)
            unpack_payload "$name" "$path" "$S_D0" "$S_D1" "$S_E0" "$S_E1"
            ;;
        cryptex/app)
            unpack_payload "$name" "$path" "$A_D0" "$A_D1" "$A_E0" "$A_E1"
            ;;
        devicetree)
            if [ "$CACHE_COMPLETE" = "1" ] && [ -s "$STAGE_DIR/DeviceTree.bin" ]; then
                echo "  [沿用] DeviceTree.bin 已存在"
            elif [ -n "$IPSW" ]; then
                if [ "$FAST_AEA" = "1" ]; then
                    python3 -u "$HERE/fast_aea_decrypt.py" extract-im4p \
                        --ipsw "$IPSW" --member "$path" -o "$STAGE_DIR/DeviceTree.bin"
                else
                    unzip -o -q -j "$IPSW" "$path" -d "$WORK"
                    "$IPSW_BIN" img4 im4p extract "$WORK/$(basename "$path")" -o "$STAGE_DIR/DeviceTree.bin" >/dev/null 2>&1 || true
                    echo "  已提取 DeviceTree.bin"
                fi
            fi
            ;;
    esac
done < "$WORK/parts"
fi

if [ "$DMG_ONLY" = "0" ] && [ -d "$STAGE_DIR/cryptex/os" ]; then
    ln -sfn cryptex/os/System/Library/Caches/com.apple.dyld "$STAGE_DIR/dyld"
fi
if [ -s "$STAGE_DIR/dmgs/os.dmg" ] && [ -s "$STAGE_DIR/dmgs/systemos.dmg" ] && [ -s "$STAGE_DIR/dmgs/appos.dmg" ]; then
    touch "$STAGE_DIR/.done-dmgs"
fi
if [ "$DMG_ONLY" = "1" ]; then
    echo "=== IPSW 高速 DMG 解密完成（WSL 原生目录）: $STAGE_DIR/dmgs ==="
else
    echo "=== IPSW 解包完成（WSL 原生目录）: $STAGE_DIR ==="
fi

if [ "$MAKE_APFS" = "1" ]; then
    if [ "$FORCE" = "0" ] && [ "$REUNPACKED" = "0" ] && [ -s "$APFS_OUT" ]; then
        echo "  [沿用] 检测到本地已有组装好的 APFS 镜像: $APFS_OUT（跳过 mkapfs.py）"
        progress "$APFS_P1" "已沿用本地 APFS 镜像"
    else
        echo "=== 正在调用 mkapfs.py 组装 APFS 镜像 -> $APFS_OUT ==="
        if ! python3 -u "$HERE/mkapfs.py" --progress-range "$APFS_P0" "$APFS_P1" -o "$APFS_OUT" "iOS26Root=$STAGE_DIR/rootfs"; then
            rm -f "$APFS_OUT"
            exit 1
        fi
    fi
    ls -lh "$APFS_OUT"
fi

if [ -n "$WIN_EXPORT_DIR" ]; then
    if [ -s "$STAGE_DIR/BuildManifest.plist" ] && { [ ! -s "$WIN_EXPORT_DIR/BuildManifest.plist" ] || [ "$REUNPACKED" = "1" ] || [ "$FORCE" = "1" ]; }; then
        cp -f "$STAGE_DIR/BuildManifest.plist" "$WIN_EXPORT_DIR/BuildManifest.plist"
    fi
    if [ -s "$STAGE_DIR/DeviceTree.bin" ] && { [ ! -s "$WIN_EXPORT_DIR/DeviceTree.bin" ] || [ "$REUNPACKED" = "1" ] || [ "$FORCE" = "1" ]; }; then
        cp -f "$STAGE_DIR/DeviceTree.bin" "$WIN_EXPORT_DIR/DeviceTree.bin"
    fi
    cat > "$WIN_EXPORT_DIR/UNPACK_LOCATION.txt" <<EOF
wsl_stage_dir=$STAGE_DIR
ipsw=${IPSW:-cached}
ios_version=$ver ($build)
dmg_only=$DMG_ONLY
apfs_generated=$MAKE_APFS
EOF
    if [ "$MAKE_APFS" = "1" ] && [ -f "$APFS_OUT" ]; then
        SRC_SZ="$(stat -c '%s' "$APFS_OUT")"
        DST_SZ=0
        [ -f "$WIN_EXPORT_DIR/root-pkr110.apfs" ] && DST_SZ="$(stat -c '%s' "$WIN_EXPORT_DIR/root-pkr110.apfs")"
        if [ "$FORCE" = "0" ] && [ "$REUNPACKED" = "0" ] && [ "$DST_SZ" = "$SRC_SZ" ]; then
            echo "  [沿用] Windows 输出目录已有同名同大小 root-pkr110.apfs，跳过重复拷贝"
            progress 100 "已沿用本地解包缓存与 root-pkr110.apfs"
        else
            python3 -u "$HERE/fast_aea_decrypt.py" copy-file "$APFS_OUT" "$WIN_EXPORT_DIR/root-pkr110.apfs" \
                --progress-start "$EXP_P0" --progress-end "$EXP_P1" --label "导出 root-pkr110.apfs"
            if [ -s "$WIN_EXPORT_DIR/root-pkr110.apfs" ] && [ "$(stat -c '%s' "$WIN_EXPORT_DIR/root-pkr110.apfs")" = "$SRC_SZ" ]; then
                echo "  [清理] 已成功导出至 Windows，删除 WSL 侧重复副本以释放约 $((SRC_SZ / 1048576)) MiB 空间"
                rm -f "$APFS_OUT"
            fi
        fi
    elif [ "$DMG_ONLY" = "1" ] && [ "$CACHE_DMGS" = "0" ] && [ "$CACHE_TREE" = "1" ] && [ "$FORCE" = "0" ]; then
        progress 100 "已沿用本地解包缓存"
    elif [ "$DMG_ONLY" = "1" ]; then
        progress 100 "解密完成（dmgs/os,systemos,appos.dmg 已就绪，第 9/10 步将直接复用）"
    else
        progress 100 "全部解包完成（高速目录: $STAGE_DIR）"
    fi
else
    if [ "$DMG_ONLY" = "1" ] && [ "$CACHE_DMGS" = "0" ] && [ "$CACHE_TREE" = "1" ] && [ "$FORCE" = "0" ]; then
        progress 100 "已沿用本地解包缓存"
    elif [ "$DMG_ONLY" = "1" ]; then
        progress 100 "解密完成（dmgs/os,systemos,appos.dmg 已就绪，第 9/10 步将直接复用）"
    else
        progress 100 "全部解包完成（输出目录: $STAGE_DIR）"
    fi
fi

T_ALL_END="$(date +%s)"
echo "=== 总耗时: $((T_ALL_END - T_ALL_START)) 秒 ==="
