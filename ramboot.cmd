@echo off
chcp 65001 >nul
setlocal
set "SCRIPT=%~dp0scripts\windows\flash-pkr110.ps1"
if not exist "%SCRIPT%" (
    echo [错误] 找不到脚本: %SCRIPT%
    pause
    exit /b 1
)
if "%~1"=="" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode ramboot
    set "RC=%ERRORLEVEL%"
    if not "%RC%"=="0" echo [失败] RAM-boot 启动失败，退出码: %RC%。请确认手机处于 ABL Fastboot 模式。
    pause
    exit /b %RC%
) else if exist "%~1" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode ramboot -Image "%~1" %2 %3 %4 %5 %6 %7 %8 %9
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode ramboot %*
)
exit /b %ERRORLEVEL%
