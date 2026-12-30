@echo off
chcp 65001 >nul 2>&1

echo ==========================================
echo   PinyinIME Unified Multi-Architecture Build
echo ==========================================
echo.

where cmake.exe >nul 2>&1
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] cmake.exe not found!
    echo Please install CMake and VS2022 with x86/x64/ARM64/ARM64EC C++ tools.
    pause
    exit /b 1
)

where python.exe >nul 2>&1
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] python.exe not found!
    echo Python 3 is required for payload validation and packaging.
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

echo [1/1] Cross-building x86, x64, ARM64 and ARM64X...
echo       (x86 setup + x86/x64/ARM64 control-plane executables)
python tools\build_matrix.py
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Cross-build or packaging failed!
    echo Ensure Visual Studio 2022 has the ARM64 and ARM64EC C++ build tools.
    pause
    exit /b 1
)

for %%F in (
    "build\arch\x86\Release\PinyinIME.exe"
    "build\arch\x86\Release\PinyinIMETSFx86.dll"
    "build\arch\x86\Release\PinyinIMEIMMx86.ime"
    "build\arch\x64\Release\PinyinIME.exe"
    "build\arch\x64\Release\PinyinIMETSFx64.dll"
    "build\arch\arm64\Release\PinyinIME.exe"
    "build\arch\arm64\Release\PinyinIMETSFarm64.dll"
    "build\arch\arm64ec\Release\PinyinIMETSFarm64x.dll"
    "build\package\stages\x86\PinyinIMETSFx86.dll"
    "build\package\stages\x64\PinyinIMETSFx64.dll"
    "build\package\stages\arm64\PinyinIMETSFarm64.dll"
    "build\package\stages\arm64x\PinyinIMETSFarm64x.dll"
    "build\package\unified_stage\cn_dicts\symbols_v.yaml"
    "build\package\unified_stage\professional_dicts\Game.tsv"
    "build\package\unified_stage\TWEMOJI_LICENSE.md"
) do (
    if not exist %%F (
        echo [ERROR] Missing build artifact: %%F
        pause
        exit /b 1
    )
)

dir /b "build\package\PinyinIME-Setup-*.exe" >nul 2>&1
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Unified setup installer was not produced.
    pause
    exit /b 1
)

echo.
echo ==========================================
echo   Build OK ^^!
echo   Setup x86:        build\package\PinyinIME-Setup-*.exe
echo   TSF x86:          build\arch\x86\Release\PinyinIMETSFx86.dll
echo   TSF x64:          build\arch\x64\Release\PinyinIMETSFx64.dll
echo   TSF ARM64:        build\arch\arm64\Release\PinyinIMETSFarm64.dll
echo   TSF ARM64X:       build\arch\arm64ec\Release\PinyinIMETSFarm64x.dll
echo   IMM32 x86:        build\arch\x86\Release\PinyinIMEIMMx86.ime
echo ==========================================
echo.
echo The x86 setup detects the target OS and deploys only the matching
echo control-plane executables and TSF/IMM components.
echo Runtime data is stored in %%ProgramData%%\PinyinIME.
echo.
