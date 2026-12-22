#!/bin/bash
# ============================================================================
# PKR110 FairPlay 一键提取 (macOS)
# 用途：在一台已登录 Mac App Store 的 Mac 上，一键导出本机 FairPlay enrollment，
#       从已安装的 iPhone/iPad 应用中取 SINF，配合 SIDB + 硬件 MAC 推导出
#       手机端 App Store 自动解密所需的 16 字节 credential，并整理到桌面文件夹。
#
# 用法：
#   双击本文件（Finder 中右键 -> 打开），或终端执行：
#     bash "PKR110-Mac一键提取.command"
#   指定已安装的 iOS 应用：
#     FP_APP="/Applications/某应用.app" bash "PKR110-Mac一键提取.command"
#   强制执行完整 unfairplay setup（额外生成 model/recovery 材料，较慢）：
#     FP_FULL_SETUP=1 bash "PKR110-Mac一键提取.command"
# ============================================================================
set -u

VERSION="1.0"
HERE="$(cd "$(dirname "$0")" && pwd)"
BIN="$HERE/bin"
TS="$(date +%Y%m%d-%H%M%S)"
DESK="$HOME/Desktop"
mkdir -p "$DESK" 2>/dev/null || true

LOG="$(mktemp "${TMPDIR:-/tmp}/pkr110-extract.XXXXXX.log")"
STAGE=""
SUDO_PID=""
SUCCESS=0
FULL_SETUP="${FP_FULL_SETUP:-0}"
APP_ARG="${FP_APP:-}"

if stat -f %z "$0" >/dev/null 2>&1; then STAT_BSD=1; else STAT_BSD=0; fi
file_size() { if [ "$STAT_BSD" = "1" ]; then stat -f %z "$1"; else stat -c %s "$1"; fi; }
file_mtime() { if [ "$STAT_BSD" = "1" ]; then stat -f %m "$1"; else stat -c %Y "$1"; fi; }

log() { printf '%s\n' "$*" | tee -a "$LOG" >&2; }

cleanup() {
    if [ -n "$SUDO_PID" ]; then kill "$SUDO_PID" 2>/dev/null || true; fi
    if [ "$SUCCESS" != "1" ]; then
        if [ -n "$STAGE" ] && [ -d "$STAGE" ]; then
            cp "$LOG" "$DESK/PKR110提取失败-$TS.log" 2>/dev/null || true
            rm -rf "$STAGE" 2>/dev/null || true
        fi
    fi
}
trap cleanup EXIT

die() {
    log ""
    log "❌ 失败：$*"
    log "详细日志：$DESK/PKR110提取失败-$TS.log"
    exit 1
}

find_inner_app() {
    local outer="$1" w inner
    if [ -d "$outer/Wrapper" ]; then
        for inner in "$outer/Wrapper"/*.app; do
            if [ -d "$inner" ]; then printf '%s\n' "$inner"; return 0; fi
        done
    fi
    printf '%s\n' "$outer"
}

app_is_ios_with_sinf() {
    local outer="$1" inner count bid
    inner="$(find_inner_app "$outer")"
    [ -d "$inner/SC_Info" ] || return 1
    count="$(find "$inner/SC_Info" -maxdepth 1 -type f -name '*.sinf' 2>/dev/null | wc -l | tr -d ' ')"
    [ "$count" = "1" ] || return 1
    if [ -f "$inner/Info.plist" ]; then
        bid="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$inner/Info.plist" 2>/dev/null || true)"
        case "$bid" in com.apple.*) return 1 ;; esac
    fi
    return 0
}

list_candidate_apps() {
    local dir outer
    for dir in "$HOME/Applications" "/Applications"; do
        [ -d "$dir" ] || continue
        for outer in "$dir"/*.app; do
            [ -d "$outer" ] || continue
            if app_is_ios_with_sinf "$outer"; then printf '%s\n' "$outer"; fi
        done
    done
}

choose_app() {
    local cands outer inner t latest="" latest_t=0
    cands="$(list_candidate_apps)"
    [ -n "$cands" ] || return 1
    while IFS= read -r outer; do
        [ -n "$outer" ] || continue
        inner="$(find_inner_app "$outer")"
        t="$(file_mtime "$inner" 2>/dev/null || echo 0)"
        if [ "$t" -gt "$latest_t" ]; then latest="$outer"; latest_t="$t"; fi
    done <<EOF
$cands
EOF
    [ -n "$latest" ] || latest="$(printf '%s\n' "$cands" | head -1)"
    printf '%s\n' "$latest"
}

hex_at() { xxd -p -s "$1" -l "$2" "$3" | tr -d '\n'; }

sha256_file() {
    if command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | awk '{print $1}'
    else sha256sum "$1" | awk '{print $1}'; fi
}

json_escape() { printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' | tr '\n' ' '; }

copy_if_exists() {
    local src="$1" dst="$2"
    if [ -f "$src" ]; then cp "$src" "$dst" 2>/dev/null && chmod 600 "$dst" 2>/dev/null || true; fi
}

clear 2>/dev/null || true
log "=============================================================="
log " PKR110 FairPlay 一键提取 v$VERSION (macOS)"
log "=============================================================="
log "本工具只在本机读取 FairPlay 状态并推导 credential，不上传任何数据。"
log ""

ARCH="$(uname -m)"
if [ "$ARCH" = "arm64" ]; then
    UFSFX="darwin-arm64"; PROBESFX="darwin-arm64"
else
    UFSFX="darwin-amd64"; PROBESFX="darwin-amd64"
    log "⚠️ 检测到非 Apple 芯片 Mac ($ARCH)：推荐使用 M 系列 Mac；若 probe 失败请换 Apple 芯片 Mac 重试。"
fi
UF="${FP_UF_BIN:-$BIN/unfairplay-$UFSFX}"
PROBE="${FP_PROBE_BIN:-$BIN/probe_arm64e-$PROBESFX}"

if command -v xattr >/dev/null 2>&1; then
    xattr -dr com.apple.quarantine "$HERE" >/dev/null 2>&1 || true
fi
[ -f "$UF" ] || die "找不到 $UF（请确认整个「Mac端-一键提取」文件夹完整解压，不要只拷本文件）"
[ -f "$PROBE" ] || die "找不到 $PROBE（请确认整个「Mac端-一键提取」文件夹完整解压）"
chmod +x "$UF" "$PROBE" 2>/dev/null || true
[ -x "$UF" ] || die "无法执行 $UF"
[ -x "$PROBE" ] || die "无法执行 $PROBE"

log "[1/6] 请求管理员权限（导出 FairPlay enrollment / 运行 unfairplay 需要）..."
sudo -v || die "未获得管理员权限（需要输入这台 Mac 的登录密码）"
( while true; do sudo -n true 2>/dev/null || exit 0; sleep 30; done ) >/dev/null 2>&1 &
SUDO_PID=$!

STAGE="$(mktemp -d "$DESK/.pkr110-extract.XXXXXX")" || die "无法在桌面创建临时目录"
chmod 700 "$STAGE" 2>/dev/null || true

# ---------- 2. 选择已安装的 iOS/iPadOS 应用 ----------
ALL_CANDS="$(list_candidate_apps || true)"
if [ -n "$APP_ARG" ]; then
    APP="$APP_ARG"
    [ -d "$APP" ] || die "FP_APP 指向的路径不存在：$APP"
    app_is_ios_with_sinf "$APP" || die "指定的应用不是带唯一根 SINF 的 iOS/iPadOS 应用：$APP"
else
    APP="$(choose_app || true)"
fi

if [ -z "$APP" ] || [ ! -d "$APP" ]; then
    log "[2/6] 找不到已安装的 iPhone/iPad 应用。"
    log "      请先在 Mac 的 App Store 中切到「iPhone 与 iPad App」标签，下载任意一个应用并打开一次，"
    log "      再重新运行本工具。"
    die "没有可用的已安装 iOS/iPadOS 应用"
fi

INNER="$(find_inner_app "$APP")"
SINF_SRC="$(find "$INNER/SC_Info" -maxdepth 1 -type f -name '*.sinf' 2>/dev/null | head -1)"
[ -n "$SINF_SRC" ] && [ -f "$SINF_SRC" ] || die "在 $INNER/SC_Info 中找不到 .sinf"

log "[2/6] 使用的 iOS 应用：$APP"
if [ -n "$ALL_CANDS" ] && [ "$(printf '%s\n' "$ALL_CANDS" | wc -l | tr -d ' ')" -gt 1 ]; then
    log "      （检测到多个候选；默认选最近修改的，可用 FP_APP=... 指定其它应用）"
fi
log "      SINF：$SINF_SRC"

# ---------- 3. export-enrollment ----------
log "[3/6] 导出本机 FairPlay enrollment（需要几秒）..."
if ! sudo -n "$UF" export-enrollment --output "$STAGE/enrollment.snapshot" > "$STAGE/export-enrollment.json" 2> "$STAGE/export-enrollment.err"; then
    cat "$STAGE/export-enrollment.err" >> "$LOG" 2>/dev/null || true
    die "unfairplay export-enrollment 失败：请确认这台 Mac 已登录 Mac App Store，并下载/打开过任意 iPhone/iPad 应用；也可能是 macOS 版本暂不支持。详情见日志。"
fi
SNAP="$STAGE/enrollment.snapshot"
[ -s "$SNAP" ] || die "export-enrollment 未生成 enrollment.snapshot"
chmod 600 "$SNAP" 2>/dev/null || true
[ "$(dd if="$SNAP" bs=1 count=7 2>/dev/null)" = "UFENRS1" ] || die "enrollment.snapshot 文件头异常（可能导出不完整）"

MAC_HEX="$(hex_at 16 6 "$SNAP")"
P_LEN=$((16#$(hex_at 22 2 "$SNAP")))
B_LEN=$((16#$(hex_at 24 2 "$SNAP")))
SIDB_LEN=$((16#$(hex_at 26 4 "$SNAP") + 0))
case "$SIDB_LEN" in ''|*[!0-9]*) die "解析 snapshot SIDB 长度失败" ;; esac
SIDB_OFF=$((30 + P_LEN + B_LEN))
[ "${#MAC_HEX}" -eq 12 ] || die "解析硬件 MAC 失败：$MAC_HEX"
dd if="$SNAP" of="$STAGE/SC Info.sidb" bs=1 skip="$SIDB_OFF" count="$SIDB_LEN" 2>/dev/null || true
[ -s "$STAGE/SC Info.sidb" ] || die "从 snapshot 拆出 SC Info.sidb 失败"
ACTUAL_SIDB_SIZE="$(file_size "$STAGE/SC Info.sidb")"
[ "$ACTUAL_SIDB_SIZE" = "$SIDB_LEN" ] || die "SC Info.sidb 大小不符（$ACTUAL_SIDB_SIZE != $SIDB_LEN）"
[ "$(hex_at 0 4 "$STAGE/SC Info.sidb")" = "0007000b" ] || die "SC Info.sidb 版本头异常"
chmod 600 "$STAGE/SC Info.sidb" 2>/dev/null || true
log "      hardware MAC=$MAC_HEX，SIDB=$SIDB_LEN B"

# ---------- 4/5. probe：直接 SINF 快路径，失败则完整 setup ----------
cp "$SINF_SRC" "$STAGE/App.sinf" || die "复制 SINF 失败"
chmod 600 "$STAGE/App.sinf" 2>/dev/null || true

run_probe() {
    rm -f "$STAGE/cred.bin"
    "$PROBE" --sinf "$STAGE/App.sinf" --sidb "$STAGE/SC Info.sidb" --mac "$MAC_HEX" --out "$STAGE/cred.bin" > "$STAGE/probe.log" 2>&1
}

NEED_FULL="$FULL_SETUP"
FAST_OK=0
log "[4/6] 推导 16 字节 credential（probe）..."
if [ "$NEED_FULL" != "1" ]; then
    if run_probe && grep -q 'PASS! selector=' "$STAGE/probe.log" && [ -s "$STAGE/cred.bin" ]; then
        FAST_OK=1
        log "      直接读取已安装应用的 SINF 成功，跳过耗时的完整 setup。"
    else
        log "      直接路径未通过，自动改用 unfairplay setup 完整提取（约 1-3 分钟）..."
        NEED_FULL="1"
    fi
fi

if [ "$NEED_FULL" = "1" ]; then
    log "[5/6] 运行 unfairplay setup --app \"$APP\" --keep-work（较慢，请耐心等待）..."
    touch "$STAGE/.setup_start"
    if ! sudo -n "$UF" setup --app "$APP" --keep-work --model-dir "$STAGE/model" > "$STAGE/unfairplay-setup.json" 2> "$STAGE/unfairplay-setup.err"; then
        tail -n 30 "$STAGE/unfairplay-setup.err" >> "$LOG" 2>/dev/null || true
        run_probe || true
        cat "$STAGE/probe.log" >> "$LOG" 2>/dev/null || true
        die "unfairplay setup 失败。常见原因：该应用没有在 Mac 上打开过一次；或 Mac App Store 账号不是下载该应用的账号。请查看日志。"
    fi
    WORKDIR="$(tr '\n' ' ' < "$STAGE/unfairplay-setup.json" | sed -nE 's/.*"work_directory"[[:space:]]*:[[:space:]]*"([^"]+)".*/\1/p')"
    if [ -z "$WORKDIR" ] || [ ! -d "$WORKDIR" ]; then
        WORKDIR="$(find /tmp -maxdepth 1 -type d -name 'unfairplay-setup-*' -newer "$STAGE/.setup_start" 2>/dev/null | head -1)"
    fi
    if [ -z "$WORKDIR" ] || [ ! -f "$WORKDIR/capture/ipa/App.sinf" ]; then
        die "unfairplay setup 已结束，但找不到 work_directory/capture/ipa/App.sinf"
    fi
    cp "$WORKDIR/capture/ipa/App.sinf" "$STAGE/App.sinf" || die "复制 capture/ipa/App.sinf 失败"
    chmod 600 "$STAGE/App.sinf" 2>/dev/null || true
    mkdir -p "$STAGE/materials"
    copy_if_exists "$WORKDIR/capture/manifest.json" "$STAGE/materials/capture-manifest.json"
    copy_if_exists "$WORKDIR/capture/app/Info.plist" "$STAGE/materials/App-Info.plist"
    copy_if_exists "$WORKDIR/capture/hardware/iomac.bin" "$STAGE/materials/iomac.bin"
    copy_if_exists "$WORKDIR/recovery/fairplay-enrollment.bin" "$STAGE/materials/fairplay-enrollment.bin"
    copy_if_exists "$WORKDIR/recovery/canonical-input.json" "$STAGE/materials/canonical-input.json"
    copy_if_exists "$WORKDIR/recovery/recovery-report.json" "$STAGE/materials/recovery-report.json"
    copy_if_exists "$WORKDIR/recovery/App.decrypted.json" "$STAGE/materials/App.decrypted.json"
    if [ "$FAST_OK" != "1" ]; then
        log "      使用 capture/ipa/App.sinf 再次运行 probe..."
        if ! run_probe || ! grep -q 'PASS! selector=' "$STAGE/probe.log" || [ ! -s "$STAGE/cred.bin" ]; then
            cat "$STAGE/probe.log" >> "$LOG" 2>/dev/null || true
            die "probe 推导 credential 失败（0 hits）。请确认该 iOS 应用是用这台 Mac 上当前登录的 Apple 账号下载的；可换一个应用后用 FP_APP=... 重试。"
        fi
    fi
fi

# ---------- 6. 整理输出 ----------
PASS_LINE="$(grep -m1 'PASS! selector=' "$STAGE/probe.log" 2>/dev/null || true)"
[ -n "$PASS_LINE" ] || die "probe.log 中没有 PASS 行"
SELPAIR="$(printf '%s\n' "$PASS_LINE" | sed -nE 's/.*selector=([0-9a-fA-F]+):([0-9a-fA-F]+).*/\1 \2/p')"
SEL_USER="$(printf '%s\n' "$SELPAIR" | awk '{print $1}' | tr 'A-F' 'a-f')"
SEL_KEY="$(printf '%s\n' "$SELPAIR" | awk '{print $2}' | tr 'A-F' 'a-f')"
[ "${#SEL_USER}" -eq 8 ] && [ "${#SEL_KEY}" -eq 8 ] || die "解析 selector 失败：$SELPAIR"
SELECTOR="${SEL_USER}:${SEL_KEY}"
CRED_FILE="${SEL_USER}_${SEL_KEY}.cred"
CRED_BYTES="$(file_size "$STAGE/cred.bin")"
[ "$CRED_BYTES" = "16" ] || die "推导出的 credential 不是 16 字节（$CRED_BYTES）"
mv "$STAGE/cred.bin" "$STAGE/$CRED_FILE"
chmod 600 "$STAGE/$CRED_FILE" 2>/dev/null || true

CRED_SHA="$(sha256_file "$STAGE/$CRED_FILE")"
CRED_SHA8="$(printf '%s' "$CRED_SHA" | cut -c1-8)"
MK_SHA8="$(printf '%s\n' "$PASS_LINE" | sed -nE 's/.*mk_sha8=([0-9a-fA-F]+).*/\1/p')"
SNAP_SHA="$(sha256_file "$SNAP")"
SIDB_SHA="$(sha256_file "$STAGE/SC Info.sidb")"
SINF_SHA="$(sha256_file "$STAGE/App.sinf")"
HOST="$(hostname 2>/dev/null || echo unknown)"
NOW="$(date '+%Y-%m-%d %H:%M:%S %z')"
APP_ESC="$(json_escape "$APP")"
HOST_ESC="$(json_escape "$HOST")"

FULL_JSON="false"; [ "$NEED_FULL" = "1" ] && FULL_JSON="true"
cat > "$STAGE/manifest.json" <<EOF
{
  "schema": "pkr110-fairplay-extract/v1",
  "tool_version": "$VERSION",
  "created_at": "$NOW",
  "hostname": "$HOST_ESC",
  "mac_arch": "$ARCH",
  "hardware_mac_hex": "$MAC_HEX",
  "app_path": "$APP_ESC",
  "selector": "$SELECTOR",
  "cred_file": "$CRED_FILE",
  "cred_bytes": 16,
  "cred_sha256": "$CRED_SHA",
  "cred_sha8": "$CRED_SHA8",
  "probe_mk_sha8": "$MK_SHA8",
  "sinf_file": "App.sinf",
  "sinf_sha256": "$SINF_SHA",
  "sidb_file": "SC Info.sidb",
  "sidb_bytes": $SIDB_LEN,
  "sidb_sha256": "$SIDB_SHA",
  "enrollment_snapshot": "enrollment.snapshot",
  "enrollment_snapshot_sha256": "$SNAP_SHA",
  "full_setup_used": $FULL_JSON,
  "note": "cred 只对这台 Mac 的 enrollment 与同一个 Apple ID 有效；手机端需登录同一 Apple ID。"
}
EOF
chmod 600 "$STAGE/manifest.json" 2>/dev/null || true

cat > "$STAGE/README.txt" <<EOF
PKR110 App Store 自动解密材料（由 Mac 一键提取工具生成）
============================================================
生成时间：$NOW
Selector：$SELECTOR
硬件 MAC：$MAC_HEX

【核心文件】
  $CRED_FILE
      16 字节 FairPlay credential（手机端导入用）
      sha256：$CRED_SHA

【留档 / 重新推导用材料】
  enrollment.snapshot     Mac 本机 enrollment 快照（含 SIDB + 硬件身份，0600，勿外泄）
  SC Info.sidb            从 snapshot 拆出的 SIDB
  App.sinf                已安装 iOS 应用的个性化 SINF
  manifest.json           本次提取的元数据与校验值

【手机端一键安装】
  1. 把这个文件夹拷到 Windows 电脑（桌面任意位置均可）。
  2. 手机开机进入 iOS，USB 数据线插在 hotd 数据口。
  3. 双击「Windows端-一键安装\拖入Mac提取文件夹-一键安装.bat」，
     或直接把本文件夹拖到该 .bat 图标上。
  4. 脚本会自动：探测 COM 口 -> 开启 anisette relay -> 推送并导入 credential ->
     触发 watcher 扫描 -> doctor 校验。看到 AUTO_DECRYPT_OK 即完成。

【重要】
  * 手机登录的 Apple ID 必须与这台 Mac 的 App Store 账号一致。
  * 该 credential 绑定这台 Mac 的 enrollment，换 Mac 或换 Apple ID 需重新提取。
  * 重启手机后若 App Store 应用又闪退：再双击一次「拖入Mac提取文件夹-一键安装.bat」即可，
    不需要重跑 Mac 提取。
  * 请勿把本文件夹发给别人：其中 credential 与 SIDB 属于你的私人账号状态。
EOF
chmod 600 "$STAGE/README.txt" 2>/dev/null || true

cp "$LOG" "$STAGE/run.log" 2>/dev/null || true
rm -f "$STAGE/.setup_start" 2>/dev/null || true
for f in probe.log export-enrollment.json export-enrollment.err unfairplay-setup.json unfairplay-setup.err run.log; do
    [ -f "$STAGE/$f" ] && chmod 600 "$STAGE/$f" 2>/dev/null || true
done

FINAL="$DESK/PKR110自动解密-${SEL_USER}_${SEL_KEY}-${TS}"
mv "$STAGE" "$FINAL" || die "无法把结果移动到桌面：$FINAL"
STAGE=""
SUCCESS=1

log ""
log "=============================================================="
log "✅ 提取完成"
log "=============================================================="
log "输出文件夹：$FINAL"
log "核心凭证  ：$CRED_FILE（16 B, sha256 前8位 $CRED_SHA8）"
log "Selector  ：$SELECTOR"
log ""
log "下一步：把整个文件夹拷到 Windows，拖到"
log "  「Windows端-一键安装/拖入Mac提取文件夹-一键安装.bat」上即可。"
log ""
if command -v open >/dev/null 2>&1; then open "$FINAL" >/dev/null 2>&1 || true; fi
exit 0