@echo off
chcp 65001 >nul
setlocal
set "SCRIPT=%~dp0scripts\windows\partition-pkr110.ps1"
if not exist "%SCRIPT%" (
    echo [错误] 找不到脚本: %SCRIPT%
    pause
    exit /b 1
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode restore %*
set "RC=%ERRORLEVEL%"
if "%~1"=="" (
    if not "%RC%"=="0" echo [失败] 原厂 GPT 还原未完成，退出码: %RC%。请确认 backups\ 路径与 SHA256SUMS.txt 完整。
    pause
)
exit /b %RC%
