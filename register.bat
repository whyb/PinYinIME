@echo off
chcp 65001 >nul 2>&1
echo ============================================
echo   PinyinIME - Run Installer
echo ============================================
if not exist "%~dp0\installer.exe" (
    echo [ERROR] installer.exe was not found beside this script.
    pause
    exit /b 1
)
powershell -NoProfile -Command "Start-Process -FilePath '%~dp0\installer.exe' -Verb RunAs"
