@echo off
setlocal
set "SCRIPT=%~dp0scripts\windows\build-pkr110.ps1"
if not exist "%SCRIPT%" (
    echo [ERROR] Missing %SCRIPT%
    pause
    exit /b 1
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" %*
set "RC=%ERRORLEVEL%"
if "%~1"=="" (
    echo.
    if "%RC%"=="0" (
        echo [OK] Build finished. Artifacts are in the "out" folder.
    ) else (
        echo [ERROR] Build failed with exit code %RC%.
    )
    pause
)
exit /b %RC%
