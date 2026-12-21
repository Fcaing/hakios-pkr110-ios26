#!/usr/bin/env bash
# build_f2fs_shrink.sh — 编译并自检用于 TWRP 在线无损缩容的静态 AArch64 f2fs-shrink 工具
set -euo pipefail

REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
OUT_DIR="${OUT_DIR:-$REPO/out/tools}"
SRC="$REPO/scripts/wsl/f2fs_shrink.c"

[ -f "$SRC" ] || { echo "ERROR: 缺失源文件 $SRC" >&2; exit 1; }
mkdir -p "$OUT_DIR"

HOST_CC="${HOST_CC:-gcc}"
CROSS_CC="${CROSS_CC:-aarch64-linux-gnu-gcc}"

command -v "$HOST_CC" >/dev/null 2>&1 || { echo "ERROR: 未找到主机编译器 $HOST_CC" >&2; exit 1; }
command -v "$CROSS_CC" >/dev/null 2>&1 || { echo "ERROR: 未找到交叉编译器 $CROSS_CC（请安装 gcc-aarch64-linux-gnu）" >&2; exit 1; }

TEST_BIN="$OUT_DIR/.f2fs-shrink-selftest"
OUT_BIN="$OUT_DIR/f2fs-shrink"

echo "=== 1. 运行主机端 F2FS 段对齐自检 ==="
"$HOST_CC" -O2 -Wall -Wextra -Werror -DF2FS_SELF_TEST_ONLY "$SRC" -o "$TEST_BIN"
"$TEST_BIN" self-test
rm -f "$TEST_BIN"

echo "=== 2. 编译静态 AArch64 ELF (TWRP Recovery 专用) ==="
"$CROSS_CC" -static -O2 -Wall -Wextra -Werror "$SRC" -o "$OUT_BIN"

python3 - "$OUT_BIN" <<'PY'
import pathlib, struct, sys
p = pathlib.Path(sys.argv[1])
b = p.read_bytes()[:20]
assert b[:4] == b"\x7fELF" and b[4] == 2 and b[5] == 1, f"非 64 位小端 ELF: {b[:8]!r}"
e_machine = struct.unpack_from("<H", b, 18)[0]
assert e_machine == 183, f"非 AArch64 ELF (e_machine={e_machine})"
print(f"OK: {p} ({p.stat().st_size} B, ELF64 AArch64 static)")
PY
