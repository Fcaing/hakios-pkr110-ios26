#!/usr/bin/env bash
# build_uefi_pkr110.sh — 为一加 Ace 5 Pro (pkr110) 构建 BootShim.bin（256 字节）
# 并在存在手机 UEFI DXE 驱动时可选构建 Project-Silicium Mu-Silicium (3 MiB uefi_fd.bin)。
#
# 用法：
#   build_uefi_pkr110.sh --bootshim-only [--out-dir 目录]
#   build_uefi_pkr110.sh [--phone-uefi 目录] [--mu-dir 目录] [--out-dir 目录]
#
# BootShim 参数（与参考 BootShim.bin 逐字节校验一致）：
#   REQUIRES_KERNEL_HEADER=1  FD_BASE=0xa7100000  FD_SIZE=0x300000  PAYLOAD_BASE=0xf0000000
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
WORK="${WORK:-$HOME/pkr110-oneclick}"
OUT_DIR="${OUT_DIR:-$WORK/out}"
MU_DIR="${MU_DIR:-$WORK/Mu-Silicium}"
PHONE_UEFI="${PHONE_UEFI:-$REPO/inputs/phone-pull/uefi}"
BOOTSHIM_ONLY=0
FORCE_MU=0

FD_BASE="${FD_BASE:-0xa7100000}"
FD_SIZE="${FD_SIZE:-0x300000}"
PAYLOAD_BASE="${PAYLOAD_BASE:-0xf0000000}"
REQUIRES_KERNEL_HEADER="${REQUIRES_KERNEL_HEADER:-1}"

while [ $# -gt 0 ]; do
    case "$1" in
        --bootshim-only) BOOTSHIM_ONLY=1; shift ;;
        --force-mu)      FORCE_MU=1; shift ;;
        --out-dir)       OUT_DIR="$2"; shift 2 ;;
        --mu-dir)        MU_DIR="$2"; shift 2 ;;
        --phone-uefi)    PHONE_UEFI="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "ERROR: 未知参数: $1" >&2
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
    echo "ERROR: 未找到 clang（请安装 clang / llvm-19）" >&2; exit 1;
}
OBJCOPY="$(pick_tool "${XNU_CLANG_DIR:-}/llvm-objcopy" /usr/lib/llvm-19/bin/llvm-objcopy llvm-objcopy-19 llvm-objcopy aarch64-linux-gnu-objcopy)" || {
    echo "ERROR: 未找到 llvm-objcopy 或 aarch64-linux-gnu-objcopy" >&2; exit 1;
}

echo "=== 正在构建 BootShim.bin (pkr110) ==="
echo "  编译器       : $CLANG"
echo "  OBJCOPY      : $OBJCOPY"
echo "  FD_BASE      : $FD_BASE"
echo "  FD_SIZE      : $FD_SIZE"
echo "  PAYLOAD_BASE : $PAYLOAD_BASE"

BS_SRC="$REPO/uefi/BootShim/BootShim.S"
[ -f "$BS_SRC" ] || { echo "ERROR: 缺失源文件 $BS_SRC" >&2; exit 1; }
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
echo "  已生成 $OUT_DIR/BootShim.bin（${BS_SZ} B，SHA-256=$(sha256sum "$OUT_DIR/BootShim.bin" | awk '{print $1}')）"

if [ "$BOOTSHIM_ONLY" = "1" ]; then
    exit 0
fi

echo "=== 正在检查手机 UEFI DXE 驱动以构建 Mu-Silicium ==="
UEFI_CACHE_VER="pkr110-v2-xnuloader-dxe8"
if [ "$FORCE_MU" != "1" ]; then
    # 显式放入 inputs/uefi_fd.bin 时直接复用
    if [ -f "$REPO/inputs/uefi_fd.bin" ] && [ "$(stat -c %s "$REPO/inputs/uefi_fd.bin")" = "$((0x300000))" ]; then
        cp -f "$REPO/inputs/uefi_fd.bin" "$OUT_DIR/uefi_fd.bin"
        echo "  [复用缓存] 已就绪 3 MiB UEFI FD: $REPO/inputs/uefi_fd.bin -> $OUT_DIR/uefi_fd.bin"
        echo "[PROGRESS] 29 | UEFI: BootShim 与 uefi_fd.bin 就绪（复用缓存）"
        exit 0
    fi
    for cached_fd in "$OUT_DIR/uefi_fd.bin" "$WORK/cache/uefi_fd.bin"; do
        ver_file="$(dirname "$cached_fd")/uefi_fd.ver"
        if [ -f "$cached_fd" ] && [ "$(stat -c %s "$cached_fd")" = "$((0x300000))" ] && [ -f "$ver_file" ] && [ "$(cat "$ver_file" 2>/dev/null)" = "$UEFI_CACHE_VER" ]; then
            if [ "$cached_fd" != "$OUT_DIR/uefi_fd.bin" ]; then
                cp -f "$cached_fd" "$OUT_DIR/uefi_fd.bin"
                cp -f "$ver_file" "$OUT_DIR/uefi_fd.ver"
            fi
            echo "  [复用缓存] 已就绪 3 MiB UEFI FD ($UEFI_CACHE_VER): $cached_fd -> $OUT_DIR/uefi_fd.bin"
            echo "[PROGRESS] 29 | UEFI: BootShim 与 uefi_fd.bin 就绪（复用缓存）"
            exit 0
        fi
    done
fi
if [ ! -d "$PHONE_UEFI/QcomPkg" ] && [ ! -d "$PHONE_UEFI/Binaries/pkr110/QcomPkg" ]; then
    uefi_part=""
    for cand in "$REPO/inputs/phone-pull/partitions"/uefi_*.img; do
        if [ -f "$cand" ]; then uefi_part="$cand"; break; fi
    done
    if [ -n "$uefi_part" ] && [ -f "$REPO/scripts/windows/extract-uefi-drivers.py" ] && [ -d "$REPO/uefi/pkr110Pkg/Include" ]; then
        echo "  检测到已提取的 UEFI 分区镜像: $uefi_part，正在自动提取 DXE 驱动..."
        mkdir -p "$PHONE_UEFI"
        python3 "$REPO/scripts/windows/extract-uefi-drivers.py" \
            --image "$uefi_part" \
            --dxe-inc "$REPO/uefi/pkr110Pkg/Include" \
            --device pkr110 \
            --layout "$PHONE_UEFI" || true
    fi
fi
if [ ! -d "$PHONE_UEFI/QcomPkg" ] && [ ! -d "$PHONE_UEFI/Binaries/pkr110/QcomPkg" ]; then
    echo "  [跳过] 未在 $PHONE_UEFI 找到已提取的手机 UEFI DXE 驱动，跳过 uefi_fd.bin 构建。"
    echo "         如需自行编译 UEFI FD，请先运行 pull-phone.cmd 再使用 scripts/windows/extract-uefi-drivers.py 提取驱动。"
    echo "         BootShim.bin 已准备就绪: $OUT_DIR/BootShim.bin"
    exit 0
fi

echo "=== 正在构建 Mu-Silicium pkr110Pkg -> uefi_fd.bin (3 MiB) ==="
for t in git python3 make; do
    command -v "$t" >/dev/null 2>&1 || { echo "ERROR: 缺少构建工具 $t" >&2; exit 1; }
done

if [ ! -f "$MU_DIR/build_uefi.py" ]; then
    if [ -f "$REPO/vendor/uefi/mu-silicium-pkr110.tar.xz" ]; then
        echo "  从仓库内置 vendor/ 解压 Mu-Silicium -> $MU_DIR（无需联网克隆 GitHub）..."
        rm -rf "$MU_DIR"
        mkdir -p "$MU_DIR"
        tar -xJf "$REPO/vendor/uefi/mu-silicium-pkr110.tar.xz" -C "$MU_DIR"
    else
        echo "  正在浅克隆 Project-Silicium/Mu-Silicium 到 $MU_DIR（跳过全机型 Binaries 库以大幅提速）..."
        rm -rf "$MU_DIR"
        git clone --depth 1 https://github.com/Project-Silicium/Mu-Silicium.git "$MU_DIR"
    fi
fi

if [ -d "$MU_DIR/.git" ]; then
    echo "  正在按需初始化 Mu-Silicium 必需子模块（浅克隆）..."
    for sm in Common/Mu Common/Mu_OEM_Sample Mu_Basecore Silicium-ACPI Silicon/Silicium/OpensslPkg/Library/OpensslLib/openssl; do
        if [ ! -e "$MU_DIR/$sm/.git" ]; then
            git -C "$MU_DIR" submodule update --init --depth 1 --jobs 4 "$sm" || \
                git -C "$MU_DIR" submodule update --init "$sm"
        fi
    done
    # 仅浅克隆编译 pkr110Pkg 所需的 Mu_Basecore 嵌套子模块（避免全量拉取 brotli/googletest/libspdm）
    for nsm in MdePkg/Library/BaseFdtLib/libfdt; do
        if [ ! -e "$MU_DIR/Mu_Basecore/$nsm/.git" ]; then
            git -C "$MU_DIR/Mu_Basecore" submodule update --init --depth 1 "$nsm" || \
                git -C "$MU_DIR/Mu_Basecore" submodule update --init "$nsm"
        fi
    done
fi

rm -rf "$MU_DIR/Platforms/OnePlus/pkr110Pkg" "$MU_DIR/Binaries/pkr110"
mkdir -p "$MU_DIR/Platforms/OnePlus" "$MU_DIR/Binaries"
cp -r "$REPO/uefi/pkr110Pkg" "$MU_DIR/Platforms/OnePlus/pkr110Pkg"
if [ -d "$PHONE_UEFI/Binaries/pkr110" ]; then
    cp -r "$PHONE_UEFI/Binaries/pkr110" "$MU_DIR/Binaries/pkr110"
else
    cp -r "$PHONE_UEFI" "$MU_DIR/Binaries/pkr110"
fi

echo "  正在应用 pkr110 Mu-Silicium 源码补丁与 XnuLoader 覆盖文件..."
python3 "$REPO/scripts/wsl/patch_mu_silicium.py" --mu-dir "$MU_DIR" --overlay "$REPO/uefi/overlay"
echo "  正在应用 8 个 pkr110 高通 DXE 驱动二进制补丁..."
python3 "$REPO/scripts/wsl/patch_pkr110_dxe.py" --binaries "$MU_DIR/Binaries/pkr110"

run_live_logged() {
    local log_file="$1" label="$2" p_start="$3" p_end="$4"
    shift 4
    [ "${1:-}" = "--" ] && shift
    mkdir -p "$(dirname "$log_file")"
    python3 -u - "$log_file" "$label" "$p_start" "$p_end" "$@" <<'PY'
import codecs, os, select, subprocess, sys, time

log_path, label = sys.argv[1], sys.argv[2]
p0, p1 = float(sys.argv[3]), float(sys.argv[4])
cmd = sys.argv[5:]

env = os.environ.copy()
env["PYTHONUNBUFFERED"] = "1"
t0 = time.monotonic()
last_emit = t0
lines_seen = 0
last_key = ""

INTEREST = (
    "[PROGRESS]", "[pip]", "Collecting", "Downloading", "Installing", "Successfully",
    "Requirement already", "PROGRESS", "SECTION", "ERROR", "WARNING", "CRITICAL",
    "Building", "Compiling", "Generating", "Linking", "Updating", "Done", "===",
    "SILICIUM_UEFI",
)
NOISE = ("INFO - if [", "INFO - test -e", "INFO - rm -f", "INFO - mkdir -p")

def emit_prog(pct, msg):
    print(f"[PROGRESS] {int(round(max(0, min(100, pct))))} | {msg}", flush=True)

emit_prog(p0, f"{label}: 正在启动...")
with open(log_path, "wb") as logf:
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0, env=env)
    fd = proc.stdout.fileno()
    dec = codecs.getincrementaldecoder("utf-8")("replace")
    buf = ""
    while True:
        ready, _, _ = select.select([fd], [], [], 2.0)
        now = time.monotonic()
        elapsed = now - t0
        if ready:
            chunk = os.read(fd, 4096)
            if not chunk:
                break
            buf += dec.decode(chunk)
            while "\n" in buf or "\r" in buf:
                i_n = buf.find("\n")
                i_r = buf.find("\r")
                if i_r >= 0 and (i_n < 0 or i_r < i_n):
                    line, buf = buf[:i_r], buf[i_r + (2 if buf[i_r:i_r+2] == "\r\n" else 1):]
                else:
                    line, buf = buf[:i_n], buf[i_n + 1:]
                logf.write((line + "\n").encode("utf-8"))
                logf.flush()
                s = line.strip()
                if not s:
                    continue
                lines_seen += 1
                if any(tok in s for tok in INTEREST) and not any(ns in s for ns in NOISE):
                    short = s if len(s) <= 140 else (s[:137] + "...")
                    print(f"  {short}", flush=True)
                    last_key = s if len(s) <= 48 else (s[:45] + "...")
                    frac = min(0.95, lines_seen / max(lines_seen + 25.0, 40.0))
                    emit_prog(p0 + (p1 - p0) * frac, f"{label}（已耗时 {elapsed:.0f}s）: {last_key}")
                    last_emit = now
        if now - last_emit >= 3.0:
            tail = f" [{last_key}]" if last_key else ""
            emit_prog(p0 + (p1 - p0) * min(0.95, lines_seen / max(lines_seen + 25.0, 40.0)), f"{label}: 执行中（已耗时 {elapsed:.0f}s）{tail}")
            last_emit = now
    rest = buf + dec.decode(b"", final=True)
    if rest.strip():
        logf.write((rest + "\n").encode("utf-8"))
        logf.flush()
        s = rest.strip()
        if any(tok in s for tok in INTEREST) and not any(ns in s for ns in NOISE):
            print(f"  {s[:140]}", flush=True)
    rc = proc.wait()

elapsed = time.monotonic() - t0
emit_prog(p1 if rc == 0 else p0, f"{label}: 结束（用时 {elapsed:.1f}s，退出码 {rc}）")
sys.exit(rc)
PY
}

VENV_SENTINEL="$MU_DIR/.venv/.pkr110-pip-ok"
VENV_OK=0
if [ -f "$VENV_SENTINEL" ] && [ -x "$MU_DIR/.venv/bin/python3" ]; then
    if "$MU_DIR/.venv/bin/python3" -c 'import edk2toolext, edk2toollib, pefile, regex, antlr4, coloredlogs' >/dev/null 2>&1; then
        VENV_OK=1
    fi
fi

if [ "$VENV_OK" != "1" ]; then
    echo "  正在创建 Mu-Silicium Python 虚拟环境并安装依赖（支持国内镜像自动回退 + 实时进度）..."
    rm -rf "$MU_DIR/.venv"
    python3 -m venv "$MU_DIR/.venv"
    PIP_OK=0
    for mirror in \
        "清华镜像源|https://pypi.tuna.tsinghua.edu.cn/simple" \
        "阿里云镜像源|https://mirrors.aliyun.com/pypi/simple" \
        "PyPI 官方源|https://pypi.org/simple"
    do
        m_name="${mirror%%|*}"
        m_url="${mirror#*|}"
        echo "  [pip] 尝试使用 ${m_name}: ${m_url}"
        if run_live_logged "$MU_DIR/pip-pkr110.log" "UEFI: 安装 Python 依赖 ($m_name)" 8 14 -- \
            "$MU_DIR/.venv/bin/pip" install --disable-pip-version-check --progress-bar off \
            --timeout 30 --retries 2 -i "$m_url" -r "$MU_DIR/pip-requirements.txt"; then
            if "$MU_DIR/.venv/bin/python3" -c 'import edk2toolext, edk2toollib, pefile, regex, antlr4, coloredlogs' >/dev/null 2>&1; then
                touch "$VENV_SENTINEL"
                PIP_OK=1
                echo "  [pip] Mu-Silicium Python 依赖安装并校验成功（来源: ${m_name}）！"
                break
            fi
        fi
        echo "  [pip] ${m_name} 安装失败，尝试下一个镜像源..." >&2
    done
    if [ "$PIP_OK" != "1" ]; then
        rm -rf "$MU_DIR/.venv"
        echo "ERROR: Mu-Silicium pip 依赖安装失败（所有镜像源均不可用，日志末尾）：" >&2
        tail -n 30 "$MU_DIR/pip-pkr110.log" >&2 || true
        exit 1
    fi
else
    echo "  [复用缓存] Mu-Silicium Python 虚拟环境及依赖已就绪。"
fi

(
    cd "$MU_DIR"
    LLVM_DIR="$(dirname "$CLANG")"
    export CLANGPDB_AARCH64_PREFIX=aarch64-linux-gnu-
    export CLANG_BIN="$LLVM_DIR/"
    export PATH="$LLVM_DIR:$PATH"
    echo "  正在执行 DeviceBuild.py --update（实时输出 + 心跳保活）..."
    if ! run_live_logged "$MU_DIR/update-pkr110.log" "UEFI: DeviceBuild --update" 14 18 -- \
        "$MU_DIR/.venv/bin/python3" Platforms/OnePlus/pkr110Pkg/DeviceBuild.py --update -t DEBUG; then
        echo "ERROR: Mu-Silicium --update 失败（日志末尾）：" >&2
        tail -n 40 "$MU_DIR/update-pkr110.log" >&2 || true
        exit 1
    fi
    echo "  正在直接执行 DeviceBuild.py TARGET=DEBUG（实时输出 + 心跳保活）..."
    if ! run_live_logged "$MU_DIR/build-pkr110.log" "UEFI: DeviceBuild DEBUG" 18 29 -- \
        "$MU_DIR/.venv/bin/python3" Platforms/OnePlus/pkr110Pkg/DeviceBuild.py \
        TARGET=DEBUG ENABLE_SECUREBOOT=0 \
        FD_BASE="$FD_BASE" FD_SIZE="$FD_SIZE" FD_BLOCKS=0x300 DEVICE_MODEL=0; then
        echo "ERROR: Mu-Silicium DeviceBuild.py 编译失败（日志末尾）：" >&2
        tail -n 40 "$MU_DIR/build-pkr110.log" >&2 || true
        exit 1
    fi
)

FD_OUT="$MU_DIR/Build/pkr110Pkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
if [ ! -f "$FD_OUT" ]; then
    echo "ERROR: 未找到生成的 UEFI FD: $FD_OUT（请查看 $MU_DIR/build-pkr110.log）" >&2
    exit 1
fi
FD_SZ="$(stat -c %s "$FD_OUT")"
if [ "$FD_SZ" != "$((0x300000))" ]; then
    echo "ERROR: UEFI FD 大小异常: $FD_SZ 字节（预期 3145728 字节 / 3 MiB）" >&2
    exit 1
fi
mkdir -p "$WORK/cache"
cp -f "$FD_OUT" "$WORK/cache/uefi_fd.bin"
printf '%s' "$UEFI_CACHE_VER" > "$WORK/cache/uefi_fd.ver"
cp -f "$FD_OUT" "$OUT_DIR/uefi_fd.bin"
printf '%s' "$UEFI_CACHE_VER" > "$OUT_DIR/uefi_fd.ver"
echo "  已生成 $OUT_DIR/uefi_fd.bin（${FD_SZ} B，版本 $UEFI_CACHE_VER，已缓存至 $WORK/cache/uefi_fd.bin）"
echo "[PROGRESS] 29 | UEFI: BootShim 与 uefi_fd.bin 就绪"
