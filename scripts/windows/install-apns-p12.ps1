param(
    [Parameter(Mandatory = $true)]
    [string]$P12Path,
    [string]$PassPath = "",
    [string]$Port = "COM5"
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path -LiteralPath $P12Path -PathType Leaf)) {
    throw "找不到 apns_identity.p12 文件: $P12Path"
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$HotPy = Join-Path $RepoRoot "refs\nx789j-hakios-ios26\scripts\host\hot.py"
if (-not (Test-Path -LiteralPath $HotPy)) {
    $AltHot = "C:\Users\Administrator\Documents\deepseek-harness\default-workspace\hakios-pkr110-handoff\refs\nx789j-hakios-ios26\scripts\host\hot.py"
    if (Test-Path -LiteralPath $AltHot) { $HotPy = $AltHot }
}
if (-not (Test-Path -LiteralPath $HotPy)) {
    throw "未找到 hot.py: $HotPy"
}

$Size = (Get-Item -LiteralPath $P12Path).Length
Write-Host "=== 正在推送 APNs 身份证书 ($Size bytes) 至 $Port ==="
Write-Host "安全提示: 本脚本不会打印私钥、密码或完整 Token。"

python $HotPy --port $Port push $P12Path "/private/var/hakios_sapd/apns_identity.p12" --mode 0640
if ($LASTEXITCODE -ne 0) { throw "推送到 /private/var/hakios_sapd/apns_identity.p12 失败" }

python $HotPy --port $Port push $P12Path "/private/var/mobile/Library/ApplePushService/apns_identity.p12" --mode 0640
if ($LASTEXITCODE -ne 0) { throw "推送到 /private/var/mobile/Library/ApplePushService/apns_identity.p12 失败" }

if ($PassPath -ne "") {
    if (-not (Test-Path -LiteralPath $PassPath -PathType Leaf)) {
        throw "找不到密码文件: $PassPath"
    }
    python $HotPy --port $Port push $PassPath "/private/var/hakios_sapd/apns_identity.pass" --mode 0640
    if ($LASTEXITCODE -ne 0) { throw "推送到 /private/var/hakios_sapd/apns_identity.pass 失败" }
    python $HotPy --port $Port push $PassPath "/private/var/mobile/Library/ApplePushService/apns_identity.pass" --mode 0640
    if ($LASTEXITCODE -ne 0) { throw "推送到 /private/var/mobile/Library/ApplePushService/apns_identity.pass 失败" }
}

Write-Host "=== 校验机内文件状态 ==="
python $HotPy --port $Port stat "/private/var/hakios_sapd/apns_identity.p12"
python $HotPy --port $Port stat "/private/var/mobile/Library/ApplePushService/apns_identity.p12"

Write-Host "=== 重启 apsd（通过 respring 或重启生效）==="
Write-Host "提示: 推送完成后可执行: python `"$HotPy`" --port $Port run /annibale/bin/pkr_store_ctl status"
Write-Host "      如 p12_present 仍为 0，请重新 RAM-boot 或在机内杀掉 apsd 让 launchd 自动拉起。"
