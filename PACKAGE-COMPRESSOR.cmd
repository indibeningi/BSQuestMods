@echo off
setlocal
cd /d "%~dp0"
echo Preparing Quest Map Compressor to share...
echo The first build can take several minutes.
python "%~dp0quest-map-compressor\scripts\release.py" %*
if errorlevel 1 (
    echo.
    echo Something failed. Do not share a package from an earlier build.
    echo The message above says what is missing or what failed.
    pause
    exit /b 1
)
echo.
echo Package ready. The files are in the dist folder.
pause
