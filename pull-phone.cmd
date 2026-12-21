@echo off
setlocal
set "SCRIPT=%~dp0scripts\windows\pull-phone.ps1"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" %*
if "%~1"=="" pause
exit /b %ERRORLEVEL%
