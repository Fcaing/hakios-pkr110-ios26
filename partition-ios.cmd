@echo off
chcp 65001 >nul
setlocal
set "SCRIPT=%~dp0scripts\windows\partition-pkr110.ps1"
if not exist "%SCRIPT%" (
    echo [错误] 找不到脚本: %SCRIPT%
    pause
    exit /b 1
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode partition %*
set "RC=%ERRORLEVEL%"
if "%~1"=="" (
    if not "%RC%"=="0" echo [失败] 分区操作未完成，退出码: %RC%。请勿急于重启，先阅读上方提示！
    pause
)
exit /b %RC%
