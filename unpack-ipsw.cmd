@echo off
setlocal
set "SCRIPT=%~dp0scripts\windows\unpack-ipsw.ps1"
if "%~1"=="" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%"
    pause
) else if exist "%~1" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Ipsw "%~1" %2 %3 %4 %5 %6 %7 %8 %9
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" %*
)
exit /b %ERRORLEVEL%
