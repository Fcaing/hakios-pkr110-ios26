@echo off
chcp 65001 >nul
setlocal
set "SCRIPT=%~dp0scripts\windows\partition-pkr110.ps1"
if not exist "%SCRIPT%" (
    echo [错误] 找不到脚本: %SCRIPT%
    pause
    exit /b 1
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode backup %*
set "RC=%ERRORLEVEL%"
if "%~1"=="" (
    if not "%RC%"=="0" echo [失败] GPT 备份未完成，退出码: %RC%。请检查 Root ADB 与数据线连接。
    pause
)
exit /b %RC%
