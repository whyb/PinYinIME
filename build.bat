@echo off
chcp 65001 >nul 2>&1

echo ==========================================
echo   PinyinIME Build Script (CMake + MSVC)
echo ==========================================
echo.

where cmake.exe >nul 2>&1
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] cmake.exe not found!
    echo Please install CMake and run this in VS2022 Developer Command Prompt.
    pause
    exit /b 1
)

if not exist "opencc\CMakeLists.txt" (
    echo [ERROR] opencc submodule is missing.
    echo Run: git submodule update --init --recursive
    pause
    exit /b 1
)

if not exist "WhybPinyinDict\Game.tsv" (
    echo [ERROR] WhybPinyinDict submodule is missing.
    echo Run: git submodule update --init --recursive
    pause
    exit /b 1
)

echo [1/2] Configuring CMake...
cmake -B build -G "Visual Studio 17 2022" -A x64
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] CMake configure failed!
    pause
    exit /b 1
)

echo.
echo [2/2] Building Release (x64 + x86 TSF/IMM32) and packaging installer...
cmake --build build --config Release --target package_installer
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Build failed!
    pause
    exit /b 1
)

for %%F in (
    "build\Release\PinyinIMETSF.dll"
    "build\x86_tsf\Release\PinyinIMETSF32.dll"
    "build\x86_tsf\Release\PinyinIMEIMM32.ime"
    "build\Release\cn_dicts\symbols_v.yaml"
    "build\Release\cn_dicts\symbols_caps_v.yaml"
    "build\Release\cn_dicts\emoji.txt"
    "build\Release\cn_dicts\others.txt"
    "build\Release\cn_dicts\Twemoji.Mozilla.ttf"
    "build\Release\cn_dicts\pinyin_typo.tsv"
    "build\package\PinyinIME\PinyinIMETSF.dll"
    "build\package\PinyinIME\PinyinIMETSF32.dll"
    "build\package\PinyinIME\PinyinIMEIMM32.ime"
    "build\package\PinyinIME\cn_dicts\symbols_v.yaml"
    "build\package\PinyinIME\cn_dicts\symbols_caps_v.yaml"
    "build\package\PinyinIME\cn_dicts\emoji.txt"
    "build\package\PinyinIME\cn_dicts\others.txt"
    "build\package\PinyinIME\cn_dicts\Twemoji.Mozilla.ttf"
    "build\package\PinyinIME\cn_dicts\pinyin_typo.tsv"
    "build\Release\professional_dicts\Game.tsv"
    "build\Release\professional_dicts\ComputerScience.tsv"
    "build\package\PinyinIME\professional_dicts\Game.tsv"
    "build\package\PinyinIME\professional_dicts\ComputerScience.tsv"
    "build\package\PinyinIME\TWEMOJI_LICENSE.md"
) do (
    if not exist %%F (
        echo [ERROR] Missing runtime dictionary: %%F
        pause
        exit /b 1
    )
)

echo.
echo ==========================================
echo   Build OK ^^!
echo   DLL x64:     build\Release\PinyinIMETSF.dll
echo   DLL x86:     build\x86_tsf\Release\PinyinIMETSF32.dll (TSF)
echo   IME x86:     build\x86_tsf\Release\PinyinIMEIMM32.ime (传统 IMM32)
echo   Settings:    build\Release\PinyinIME.exe
echo   Service:     build\Release\PinyinIMEDictService.exe
echo   Uninstaller: build\Release\uninstaller.exe
echo   Installer:   build\package\PinyinIME-Setup-*.exe
echo ==========================================
echo.
echo Run the installer to register PinyinIME for all users.
echo Runtime data is stored in %%ProgramData%%\PinyinIME.
echo.
