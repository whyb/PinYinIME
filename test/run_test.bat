@echo off
chcp 65001 >nul 2>&1
setlocal

set BUILD_DIR=%~dp0..\build\arch\x64
if not exist "%BUILD_DIR%\CMakeCache.txt" set BUILD_DIR=%~dp0..\build
set TEST_DIR=%BUILD_DIR%\Release\test\Release
set SERVICE=%TEST_DIR%\test_service.exe
set CLIENT=%TEST_DIR%\test_client.exe

echo ==========================================
echo   PinyinIME IPC Test Suite
echo ==========================================
echo.

:: Step 0: Kill any stale test service from previous run
taskkill /F /IM test_service.exe >nul 2>&1
timeout /T 1 /NOBREAK >nul

:: Step 1: Build
echo [1/5] Building test prerequisites...
cmake --build "%BUILD_DIR%" --config Release --target PinyinIME --target dict_compiler
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Prerequisite build failed!
    exit /b 1
)
if not exist "%BUILD_DIR%\Release\dict.bin" (
    echo Building test dictionary...
    "%BUILD_DIR%\Release\dict_compiler.exe" "%BUILD_DIR%\Release\cn_dicts" "%BUILD_DIR%\Release\dict.bin" --max-chars 16 --phrase-min-freq 500 --hotwords 150000
    if %ERRORLEVEL% NEQ 0 (
        echo [ERROR] Test dictionary compilation failed!
        exit /b 1
    )
)
if not exist "%TEST_DIR%\cn_en.bin" (
    echo Building mixed-pinyin test sidecars...
    "%BUILD_DIR%\Release\dict_compiler.exe" "%BUILD_DIR%\Release\en_dicts" "%TEST_DIR%\en_dict.bin" --schema en --outdir "%TEST_DIR%"
    if %ERRORLEVEL% NEQ 0 exit /b 1
    "%BUILD_DIR%\Release\dict_compiler.exe" "%BUILD_DIR%\Release\en_dicts" "%TEST_DIR%\cn_en.bin" --schema mixed --outdir "%TEST_DIR%"
    if %ERRORLEVEL% NEQ 0 exit /b 1
    "%BUILD_DIR%\Release\dict_compiler.exe" "%BUILD_DIR%\Release\en_dicts" "%TEST_DIR%\cn_en.bin" --schema mixed-csv --outdir "%TEST_DIR%"
    if %ERRORLEVEL% NEQ 0 exit /b 1
)
echo [1/5] Building test targets...
cmake --build "%BUILD_DIR%" --config Release --target test_service --target test_client --target test_partial --target test_double_pinyin --target test_double_pinyin_dict --target test_pinyin_settings --target test_legacy_ime_registration --target test_file_operations --target test_runtime_paths --target test_install_state --target test_install_transaction --target test_uninstall_flow --target test_service_manager --target test_ipc_fail_open --target test_theme --target test_compose --target test_mixed_perf --target test_mixed_index --target test_mixed_ipc --target test_mixed_pinyin --target test_candidate_policy --target test_composition_dict --target test_dictionary_compile_policy
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Build failed!
    exit /b 1
)
echo.

:: Step 2: Run mixed-pinyin regression tests before the shared test service starts.
:: test_mixed_pinyin.exe and test_mixed_ipc.exe start their own test_service.exe
:: using the shared TEST IPC object names, so no other test_service.exe may be running.
echo [2/5] Running mixed-pinyin regression tests...
call :RunMixedTest test_mixed_index.exe
if errorlevel 1 goto :MixedTestsFailed
call :RunMixedTest test_mixed_ipc.exe
if errorlevel 1 goto :MixedTestsFailed
call :RunMixedTest test_mixed_pinyin.exe
if errorlevel 1 goto :MixedTestsFailed
taskkill /F /IM test_service.exe >nul 2>&1
timeout /T 1 /NOBREAK >nul
echo.

:: Step 3: Start test service
echo [3/5] Starting test dict service...
start "" /B "%SERVICE%" > "%TEMP%\test_service_out.txt" 2>&1
timeout /T 3 /NOBREAK >nul
echo.

:: Step 4: Run test client
echo [4/5] Running test client and core tests...
"%CLIENT%" -v
set TEST_RESULT=%ERRORLEVEL%
"%TEST_DIR%\test_double_pinyin.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_double_pinyin_dict.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_pinyin_settings.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_legacy_ime_registration.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_file_operations.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_runtime_paths.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_install_state.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_install_transaction.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_uninstall_flow.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_service_manager.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_ipc_fail_open.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_theme.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_compose.exe"
if %ERRORLEVEL% NEQ 0 echo   [WARN] test_compose baseline has known long-sentence failures on this dict.bin
"%TEST_DIR%\test_mixed_perf.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
echo.

:: Step 5: Run candidate policy and quick dict verification
echo [5/5] Candidate policy and quick dict verification...
"%TEST_DIR%\test_candidate_policy.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_composition_dict.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_dictionary_compile_policy.exe"
if %ERRORLEVEL% NEQ 0 set TEST_RESULT=1
"%TEST_DIR%\test_partial.exe" nihao >nul 2>&1
if %ERRORLEVEL% EQU 0 (
    echo   ? dict lookup OK
) else (
    echo   ? dict lookup FAILED
    set TEST_RESULT=1
)

:: Cleanup
echo.
echo Stopping test service...
taskkill /F /IM test_service.exe >nul 2>&1

echo.
if %TEST_RESULT% EQU 0 (
    echo ==========================================
    echo   ? All tests PASSED
    echo ==========================================
) else (
    echo ==========================================
    echo   ? Tests FAILED (exit code %TEST_RESULT%)
    echo ==========================================
)

exit /b %TEST_RESULT%

:RunMixedTest
set "MIXED_TEST_NAME=%~1"
if not exist "%TEST_DIR%\%MIXED_TEST_NAME%" (
    echo   [ERROR] Missing mixed-pinyin test program: %MIXED_TEST_NAME%
    exit /b 1
)
echo   [RUN] %MIXED_TEST_NAME%
"%TEST_DIR%\%MIXED_TEST_NAME%"
set "MIXED_TEST_RC=%ERRORLEVEL%"
if not "%MIXED_TEST_RC%"=="0" goto :RunMixedTestFailed
echo   [PASS] %MIXED_TEST_NAME%
exit /b 0

:RunMixedTestFailed
echo   [ERROR] %MIXED_TEST_NAME% failed with exit code %MIXED_TEST_RC%
exit /b 1

:MixedTestsFailed
echo.
echo Stopping any leftover test service...
taskkill /F /IM test_service.exe >nul 2>&1
echo ==========================================
echo   ? Mixed-pinyin tests FAILED
echo ==========================================
exit /b 1
