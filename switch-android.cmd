@echo off
setlocal
set "SCRIPT=%~dp0scripts\windows\flash-pkr110.ps1"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode switch-android %*
if "%~1"=="" pause
exit /b %ERRORLEVEL%
