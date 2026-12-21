@echo off
setlocal
set "SCRIPT=%~dp0scripts\windows\partition-pkr110.ps1"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Mode partition %*
if "%~1"=="" pause
exit /b %ERRORLEVEL%
