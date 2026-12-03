@echo off
chcp 65001 >nul 2>&1
echo ============================================
echo   PinyinIME - Run Uninstaller
echo ============================================
if not exist "%~dp0\uninstaller.exe" (
    echo [ERROR] uninstaller.exe was not found beside this script.
    pause
    exit /b 1
)
powershell -NoProfile -Command "Start-Process -FilePath '%~dp0\uninstaller.exe' -Verb RunAs"
