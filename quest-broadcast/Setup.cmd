@echo off
title Quest Broadcast
set "P=powershell"
where pwsh >nul 2>nul && set "P=pwsh"
%P% -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup.ps1" %*
echo.
pause
