@echo off
setlocal
if not exist "%~dp0dist" mkdir "%~dp0dist"
start "" explorer.exe "%~dp0dist"
