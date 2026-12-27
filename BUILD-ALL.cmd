@echo off
setlocal
cd /d "%~dp0"
python "%~dp0scripts\build_all.py" --clean %*
if errorlevel 1 exit /b 1
start "" explorer.exe "%~dp0dist"
