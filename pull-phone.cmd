@echo off
chcp 65001 >nul
setlocal
set "SCRIPT=%~dp0scripts\windows\pull-phone.ps1"
if not exist "%SCRIPT%" (
    echo [错误] 找不到脚本: %SCRIPT%
    pause
    exit /b 1
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" %*
set "RC=%ERRORLEVEL%"
if "%~1"=="" (
    if not "%RC%"=="0" echo [失败] 拉取未完成，退出码: %RC%。请检查手机是否已开启 USB 调试并授予 Shell Root 权限。
    pause
)
exit /b %RC%
