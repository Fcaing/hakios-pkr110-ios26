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
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode flash-b
    set "RC=%ERRORLEVEL%"
    if not "%RC%"=="0" echo [失败] 刷入 boot_b 未完成，退出码: %RC%。原厂 boot_a 未被修改。
    pause
    exit /b %RC%
) else if exist "%~1" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode flash-b -Image "%~1" %2 %3 %4 %5 %6 %7 %8 %9
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode flash-b %*
)
exit /b %ERRORLEVEL%
