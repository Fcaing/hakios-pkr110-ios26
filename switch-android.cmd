@echo off
chcp 65001 >nul
setlocal
set "SCRIPT=%~dp0scripts\windows\flash-pkr110.ps1"
if not exist "%SCRIPT%" (
    echo [错误] 找不到脚本: %SCRIPT%
    pause
    exit /b 1
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode switch-android %*
set "RC=%ERRORLEVEL%"
if "%~1"=="" (
    if not "%RC%"=="0" echo [失败] 切换槽位失败，退出码: %RC%。请确认手机处于 Fastboot 模式。
    pause
)
exit /b %RC%
