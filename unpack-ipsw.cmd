@echo off
chcp 65001 >nul
setlocal
set "SCRIPT=%~dp0scripts\windows\unpack-ipsw.ps1"
if not exist "%SCRIPT%" (
    echo [错误] 找不到脚本: %SCRIPT%
    pause
    exit /b 1
)
if "%~1"=="" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%"
    set "RC=%ERRORLEVEL%"
    if not "%RC%"=="0" echo [失败] IPSW 解密/解包出错，退出码: %RC%。请确认 inputs\ 中已放入合法的 .ipsw 文件。
    pause
    exit /b %RC%
) else if exist "%~1" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Ipsw "%~1" %2 %3 %4 %5 %6 %7 %8 %9
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" %*
)
exit /b %ERRORLEVEL%
