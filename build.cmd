@echo off
chcp 65001 >nul
setlocal
set "SCRIPT=%~dp0scripts\windows\build-pkr110.ps1"
if not exist "%SCRIPT%" (
    echo [错误] 找不到构建脚本: %SCRIPT%
    echo [排查] 请确认已完整解压 GitHub 源码 ZIP 包，且路径不含特殊字符。
    pause
    exit /b 1
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" %*
set "RC=%ERRORLEVEL%"
if "%~1"=="" (
    echo.
    if "%RC%"=="0" (
        echo [完成] 构建成功！产物已输出到 "out" 文件夹（含 SHA256SUMS.txt）。
    ) else (
        echo [失败] 构建出错，退出码: %RC%。
        echo [排查] 请查看上方红色提示，或阅读 Documentation\PKR110-iOS26-Guide.pdf 第 4 章报错排查手册。
    )
    pause
)
exit /b %RC%
