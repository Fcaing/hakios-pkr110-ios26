@echo off
setlocal
set "SCRIPT=%~dp0scripts\windows\flash-pkr110.ps1"
if "%~1"=="" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode flash-b
    pause
) else if exist "%~1" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode flash-b -Image "%~1" %2 %3 %4 %5 %6 %7 %8 %9
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode flash-b %*
)
exit /b %ERRORLEVEL%
