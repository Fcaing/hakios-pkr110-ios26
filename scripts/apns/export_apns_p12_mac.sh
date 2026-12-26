#!/usr/bin/env bash
# export_apns_p12_mac.sh -- 在您自己的 Mac / macOS 虚拟机上导出 APNs 推送证书 (apns_identity.p12)
# 适配自 ios-hyper tools/ios-hyper/appleid/export_appleid_creds_mac.sh 与 nx789j scripts/apns/
# 严禁提交或分享生成的 apns_identity.p12 / apns_identity.pass。
set -euo pipefail

OUT_DIR="${HOME}/.local/share/pkr110-apns"
while [ $# -gt 0 ]; do
  case "$1" in
    --out-dir) OUT_DIR="${2:-}"; shift 2 ;;
    -h|--help)
      echo "用法: $0 [--out-dir DIR]"
      exit 0
      ;;
    *) echo "未知参数: $1" >&2; exit 2 ;;
  esac
done

if [ "$(uname -s)" != "Darwin" ]; then
  echo "错误: 此脚本必须在 macOS (您自己的 Mac 或 macOS 虚拟机) 上运行。" >&2
  exit 1
fi

mkdir -p "$OUT_DIR"
chmod 700 "$OUT_DIR"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MINT_SCRIPT=""
for cand in \
  "$SCRIPT_DIR/mint_macos_apns_identity.sh" \
  "$SCRIPT_DIR/../hackintosh-kit/apns/mint_macos_apns_identity.sh"; do
  if [ -f "$cand" ]; then
    MINT_SCRIPT="$cand"
    break
  fi
done

if [ -n "$MINT_SCRIPT" ]; then
  echo "=== 使用 mint_macos_apns_identity.sh 签发独立 apns_identity.p12 ==="
  bash "$MINT_SCRIPT" --out-dir "$OUT_DIR"
elif [ -f "$SCRIPT_DIR/macos_apns_probe.py" ]; then
  echo "=== 未找到 mint_macos_apns_identity.sh，回退运行只读探测 macos_apns_probe.py ==="
  sudo python3 "$SCRIPT_DIR/macos_apns_probe.py"
  echo "提示: 若已关闭 SIP 并有 mint_macos_apns_identity.sh，请放入 $SCRIPT_DIR 后重试。" >&2
  exit 1
else
  echo "错误: 未找到 mint_macos_apns_identity.sh 或 macos_apns_probe.py。" >&2
  exit 1
fi

if [ -f "$OUT_DIR/apns_identity.p12" ]; then
  chmod 600 "$OUT_DIR/apns_identity.p12"
  echo "OK: 已导出 $OUT_DIR/apns_identity.p12 ($(wc -c < "$OUT_DIR/apns_identity.p12") bytes)"
  echo "Windows 导入命令:"
  echo "  python scripts/windows/hot.py push <本地>\\apns_identity.p12 /private/var/hakios_sapd/apns_identity.p12"
  echo "  python scripts/windows/hot.py push <本地>\\apns_identity.p12 /private/var/mobile/Library/ApplePushService/apns_identity.p12"
  echo "  (若有密码文件): python scripts/windows/hot.py push <本地>\\apns_identity.pass /private/var/hakios_sapd/apns_identity.pass"
  echo "  python scripts/windows/hot.py run /annibale/bin/pkr_store_ctl apns-status"
fi
