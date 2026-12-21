@echo off
setlocal
set "SCRIPT=%~dp0scripts\windows\flash-pkr110.ps1"
if "%~1"=="" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode ramboot
    pause
) else if exist "%~1" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode ramboot -Image "%~1" %2 %3 %4 %5 %6 %7 %8 %9
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode ramboot %*
)
exit /b %ERRORLEVEL%
