$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$build = Join-Path $repo 'build'
$x64Build = Join-Path $build 'arch\x64'
if (-not (Test-Path $x64Build)) { $x64Build = $build }
$release = Join-Path $x64Build 'Release'
$preview = Join-Path $x64Build 'ui_preview'
$installerBase = Join-Path $build 'arch\x86\installer_base\installer_base.exe'
if (-not (Test-Path $installerBase)) {
    $installerBase = Join-Path $build 'installer_base\installer_base.exe'
}
$version = (Get-Content (Join-Path $repo 'VERSION') -Raw).Trim()
$setup = Join-Path $build ("package\PinyinIME-Setup-$version.exe")

function Assert-Test([bool]$condition, [string]$message) {
    if (-not $condition) { throw "FAIL: $message" }
    Write-Host "PASS: $message" -ForegroundColor Green
}

function Wait-MainWindow([System.Diagnostics.Process]$process) {
    for ($i = 0; $i -lt 40; $i++) {
        $process.Refresh()
        if ($process.MainWindowHandle -ne [IntPtr]::Zero) { return $process.MainWindowHandle }
        Start-Sleep -Milliseconds 100
    }
    throw "Window did not appear for $($process.ProcessName)"
}

Write-Host 'Building UI preview and production binaries...' -ForegroundColor Cyan
& cmake --build $x64Build --config Release --target PinyinIMEInstallerUiPreview PinyinIMEUninstallerUiPreview PinyinIMEInstaller PinyinIMEUninstaller | Out-Host
Assert-Test ($LASTEXITCODE -eq 0) 'Release targets build successfully'

Add-Type -AssemblyName System.IO.Compression
Add-Type -TypeDefinition @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class InstallerUiTestNative {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr dialog, int id);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern int GetWindowText(IntPtr hwnd, StringBuilder text, int length);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr hwnd, out RECT rect);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr hwnd, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr GetProp(IntPtr hwnd, string name);
    public static string WindowText(IntPtr hwnd) {
        var text = new StringBuilder(512);
        GetWindowText(hwnd, text, text.Capacity);
        return text.ToString();
    }
}
"@
$installerProcess = $null
$uninstallerProcess = $null
$rebootPreviewProcess = $null
try {
    $installerProcess = Start-Process -FilePath (Join-Path $preview 'installer_ui_preview.exe') -PassThru
    $installer = Wait-MainWindow $installerProcess
    Assert-Test (([InstallerUiTestNative]::WindowText($installer)) -eq '极简拼音输入法安装程序') 'Installer window title'

    $primary = [InstallerUiTestNative]::GetDlgItem($installer, 1400)
    $cancel = [InstallerUiTestNative]::GetDlgItem($installer, 1401)
    Assert-Test ([InstallerUiTestNative]::IsWindowVisible($primary)) 'Installer primary button is visible'
    Assert-Test ([InstallerUiTestNative]::IsWindowVisible($cancel)) 'Installer cancel button is visible'
    Assert-Test (([InstallerUiTestNative]::WindowText($primary)) -eq '立即安装') 'Installer primary button text'

    $client = New-Object InstallerUiTestNative+RECT
    [InstallerUiTestNative]::GetClientRect($installer, [ref]$client) | Out-Null
    $primaryRect = New-Object InstallerUiTestNative+RECT
    $cancelRect = New-Object InstallerUiTestNative+RECT
    [InstallerUiTestNative]::GetWindowRect($primary, [ref]$primaryRect) | Out-Null
    [InstallerUiTestNative]::GetWindowRect($cancel, [ref]$cancelRect) | Out-Null
    Assert-Test ($primaryRect.Right -gt $primaryRect.Left -and $primaryRect.Bottom -gt $primaryRect.Top) 'Installer primary button has non-zero size'
    Assert-Test ($cancelRect.Right -gt $cancelRect.Left -and $cancelRect.Bottom -gt $cancelRect.Top) 'Installer cancel button has non-zero size'
    Assert-Test ($client.Right -ge 680 -and $client.Bottom -ge 510) 'Installer client has expected layout size'

    foreach ($id in 1106, 1107) {
        $checkbox = [InstallerUiTestNative]::GetDlgItem($installer, $id)
        Assert-Test ([InstallerUiTestNative]::IsWindowVisible($checkbox)) "Installer checkbox $id is visible"
        Assert-Test ([InstallerUiTestNative]::GetProp($checkbox, 'PinyinInstallerButtonChecked') -ne [IntPtr]::Zero) "Installer checkbox $id starts checked"
        [InstallerUiTestNative]::SendMessage($checkbox, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
        Start-Sleep -Milliseconds 100
        Assert-Test ([InstallerUiTestNative]::GetProp($checkbox, 'PinyinInstallerButtonChecked') -eq [IntPtr]::Zero) "Installer checkbox $id toggles off"
        [InstallerUiTestNative]::SendMessage($checkbox, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
        Start-Sleep -Milliseconds 100
        Assert-Test ([InstallerUiTestNative]::GetProp($checkbox, 'PinyinInstallerButtonChecked') -ne [IntPtr]::Zero) "Installer checkbox $id toggles on"
    }

    Stop-Process -Id $installerProcess.Id -Force
    $installerProcess = $null

    $rebootPreviewProcess = Start-Process -FilePath (Join-Path $preview 'installer_ui_preview.exe') `
        -ArgumentList '--ui-preview-finish-reboot' -PassThru
    $finishInstaller = Wait-MainWindow $rebootPreviewProcess
    Start-Sleep -Milliseconds 250
    $finishTitle = [InstallerUiTestNative]::GetDlgItem($finishInstaller, 1301)
    $finishMessage = [InstallerUiTestNative]::GetDlgItem($finishInstaller, 1302)
    $finishPrimary = [InstallerUiTestNative]::GetDlgItem($finishInstaller, 1400)
    $finishLater = [InstallerUiTestNative]::GetDlgItem($finishInstaller, 1401)
    $finishTitleText = [InstallerUiTestNative]::WindowText($finishTitle)
    $finishMessageText = [InstallerUiTestNative]::WindowText($finishMessage)
    $finishPrimaryText = [InstallerUiTestNative]::WindowText($finishPrimary)
    Assert-Test ($finishTitleText.Contains('安装尚未完成，重启后自动完成')) 'Pending reboot finish title'
    Assert-Test ($finishMessageText.Contains('重启后自动完成')) 'Pending reboot finish explains automatic completion'
    Assert-Test ($finishPrimaryText -eq '完成') 'Pending reboot finish primary action is non-forcing'
    Assert-Test (-not [InstallerUiTestNative]::IsWindowVisible($finishLater)) 'Pending reboot finish hides restart-later prompt'
    Assert-Test ([InstallerUiTestNative]::IsWindowVisible($finishPrimary)) 'Pending reboot finish primary is visible'
    Stop-Process -Id $rebootPreviewProcess.Id -Force
    $rebootPreviewProcess = $null

    $uninstallerProcess = Start-Process -FilePath (Join-Path $preview 'uninstaller_ui_preview.exe') -PassThru
    $uninstaller = Wait-MainWindow $uninstallerProcess
    Assert-Test (([InstallerUiTestNative]::WindowText($uninstaller)) -eq '极简拼音输入法卸载程序') 'Uninstaller window title'

    $uninstallPrimary = [InstallerUiTestNative]::GetDlgItem($uninstaller, 1400)
    $uninstallCancel = [InstallerUiTestNative]::GetDlgItem($uninstaller, 1401)
    Assert-Test ([InstallerUiTestNative]::IsWindowVisible($uninstallPrimary)) 'Uninstaller primary button is visible'
    Assert-Test ([InstallerUiTestNative]::IsWindowVisible($uninstallCancel)) 'Uninstaller cancel button is visible'
    Assert-Test (([InstallerUiTestNative]::WindowText($uninstallPrimary)) -eq '立即卸载') 'Uninstaller primary button text'

    $preserve = [InstallerUiTestNative]::GetDlgItem($uninstaller, 1500)
    Assert-Test ([InstallerUiTestNative]::IsWindowVisible($preserve)) 'Preserve-data checkbox is visible'
    Assert-Test ([InstallerUiTestNative]::GetProp($preserve, 'PinyinInstallerButtonChecked') -ne [IntPtr]::Zero) 'Preserve-data starts checked'
    [InstallerUiTestNative]::SendMessage($preserve, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    Start-Sleep -Milliseconds 100
    Assert-Test ([InstallerUiTestNative]::GetProp($preserve, 'PinyinInstallerButtonChecked') -eq [IntPtr]::Zero) 'Preserve-data toggles off'
    [InstallerUiTestNative]::SendMessage($preserve, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    Start-Sleep -Milliseconds 100
    Assert-Test ([InstallerUiTestNative]::GetProp($preserve, 'PinyinInstallerButtonChecked') -ne [IntPtr]::Zero) 'Preserve-data toggles on'

    Stop-Process -Id $uninstallerProcess.Id -Force
    $uninstallerProcess = $null
    $expectedProperties = @(
        @{ File='PinyinIME.exe'; Description='极简拼音输入法设置向导' },
        @{ File='PinyinIMETSFx64.dll'; Description='极简拼音输入法 TSF 文本服务模块' },
        @{ File='PinyinIMEDictService.exe'; Description='极简拼音输入法服务程序' },
        @{ File='dict_compiler.exe'; Description='极简拼音输入法词库编译工具' },
        @{ File='uninstaller.exe'; Description='极简拼音输入法卸载程序' }
    )
    foreach ($item in $expectedProperties) {
        $version = (Get-Item (Join-Path $release $item.File)).VersionInfo
        Assert-Test ($version.FileDescription -eq $item.Description) "$($item.File) file description"
        Assert-Test ($version.ProductName -eq '极简拼音输入法') "$($item.File) product name"
        Assert-Test ($version.LegalCopyright -eq 'https://github.com/whyb/PinYinIME') "$($item.File) copyright"
    }
    $installerVersion = (Get-Item $installerBase).VersionInfo
    Assert-Test ($installerVersion.FileDescription -eq '极简拼音输入法安装程序') 'Installer file description'
    Assert-Test ($installerVersion.ProductName -eq '极简拼音输入法') 'Installer product name'

    $uninstallerText = [Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes((Join-Path $release 'uninstaller.exe')))
    Assert-Test ($uninstallerText.Contains('--relocated-uninstaller')) 'Uninstaller contains temp relocation path'
    Assert-Test ($uninstallerText.Contains('/PURGE')) 'Uninstaller binary supports /PURGE'
    Assert-Test (-not $uninstallerText.Contains('for /l %i in (1,1,30)')) 'Uninstaller no longer shells out for self-delete'

    $installerSource = [IO.File]::ReadAllText((Join-Path $repo 'installer\installer.cpp'), [Text.Encoding]::UTF8)
    Assert-Test ($installerSource.Contains('ExecutePreparedInstall') -and $installerSource.Contains('RecoverInstallTransaction')) 'Installer uses the versioned transaction'
    Assert-Test ($installerSource.Contains('ImmDisableIME') -and $installerSource.Contains('ImmDisableTextFrameService')) 'Installer disables IME injection before creating UI'
    Assert-Test (-not $installerSource.Contains('PerformUninstallCore') -and -not $installerSource.Contains('LaunchDeferredInstaller') -and -not $installerSource.Contains('--deferred-replace')) 'Installer removed uninstall-first and deferred relaunch paths'
    Assert-Test (-not $installerSource.Contains('Restart Manager') -and -not $installerSource.Contains('RestartApplications')) 'Installer removed Restart Manager replacement flow'

    $commonSource = [IO.File]::ReadAllText((Join-Path $repo 'installer\installer_common.h'), [Text.Encoding]::UTF8)
    Assert-Test (-not $commonSource.Contains('RestartManager') -and -not $commonSource.Contains('RM_PROCESS_INFO') -and -not $commonSource.Contains('ForceTerminate')) 'Common installer code has no third-party process termination'
    Assert-Test (-not $commonSource.Contains('DeferredInstallerOptions') -and -not $commonSource.Contains('CaptureExplorerRestartTargets')) 'Deferred installer and explorer token code removed'

    $fileOps = [IO.File]::ReadAllText((Join-Path $repo 'shared\file_operations.h'), [Text.Encoding]::UTF8)
    Assert-Test ($fileOps.Contains('ReplaceFileInUse') -and $fileOps.Contains('RemoveOrDefer') -and $fileOps.Contains('MOVEFILE_DELAY_UNTIL_REBOOT')) 'Shared file primitives exist'
    Assert-Test ($fileOps.Contains('UniqueSiblingPath') -and $fileOps.Contains('StageFileForRebootReplace')) 'Stable paths are renamed to unique siblings before reboot deletion'

    $txSource = [IO.File]::ReadAllText((Join-Path $repo 'installer\install_transaction.h'), [Text.Encoding]::UTF8)
    Assert-Test ($txSource.Contains('ExecutePreparedInstall') -and $txSource.Contains('EnterPendingReboot') -and $txSource.Contains('FinalizePendingTransaction')) 'Transaction switch, reboot fallback and finalizer exist'
    Assert-Test ($txSource.Contains('RecoverInstallTransaction') -and $txSource.Contains('CurrentVersionDir')) 'Crash recovery and current version registry value exist'
    Assert-Test ($txSource.Contains('PINYINIME_INSTALLER_TESTING') -and -not $txSource.Contains('RunOnce')) 'Test hooks exist and reboot fallback does not use RunOnce'
    $installerCmake = [IO.File]::ReadAllText((Join-Path $repo 'CMakeLists.txt'), [Text.Encoding]::UTF8)
    Assert-Test (-not $installerCmake.Contains('target_compile_definitions(PinyinIMEInstaller PRIVATE PINYINIME_INSTALLER_TESTING')) 'Test failure hooks are not compiled into the release installer'

    $uninstallFlowSource = [IO.File]::ReadAllText((Join-Path $repo 'installer\uninstall_flow.h'), [Text.Encoding]::UTF8)
    Assert-Test ($uninstallFlowSource.Contains('UnregisterTsfInstallation') -and $uninstallFlowSource.Contains('SafeRemoveTree')) 'Uninstall unregisters before deleting files'
    Assert-Test ($uninstallFlowSource.Contains('RemoveOrDefer') -and $uninstallFlowSource.Contains('CleanupSystemDirectoryLeftovers')) 'Uninstall uses deferred-safe cleanup'
    $uninstallerSource = [IO.File]::ReadAllText((Join-Path $repo 'installer\uninstaller.cpp'), [Text.Encoding]::UTF8)
    Assert-Test ($uninstallerSource.Contains('preserveData = !purge') -and $uninstallerSource.Contains('return rebootRequired ? 3010 : 0')) 'Silent uninstall defaults to preserve and returns 0/3010/1'
    Assert-Test ($uninstallerSource.Contains('ImmDisableIME') -and $uninstallerSource.Contains('ImmDisableTextFrameService')) 'Uninstaller disables IME injection before creating UI'

    $stateSource = [IO.File]::ReadAllText((Join-Path $repo 'shared\install_state.h'), [Text.Encoding]::UTF8)
    Assert-Test ($stateSource.Contains('StatePathForRoot') -and $stateSource.Contains('maintenance\\install-state')) 'Install state lives under protected InstallRoot maintenance'
    Assert-Test ($stateSource.Contains('PendingReboot') -and $stateSource.Contains('RepairRequired') -and $stateSource.Contains('pending_renames')) 'State machine records reboot renames and repair state'
    Assert-Test ($stateSource.Contains('LegacyProgramDataPath') -and $stateSource.Contains('StatePathForRoot')) 'Old ProgramData state is identified separately from the protected state path'

    $serviceSource = [IO.File]::ReadAllText((Join-Path $repo 'service\dict_service.cpp'), [Text.Encoding]::UTF8)
    Assert-Test (-not $serviceSource.Contains('FinalizeInstallStateBeforePublish') -and -not $serviceSource.Contains('--maintenance-register-files-machine')) 'Service no longer interprets install state or performs reboot registration'
    Assert-Test (-not $serviceSource.Contains('EvaluateInstallState') -and $serviceSource.Contains('GetPinyinDictDirectoryW')) 'Service loads only its version-scoped dictionary directory'
    $maintenanceSource = [IO.File]::ReadAllText((Join-Path $repo 'exe\maintenance.h'), [Text.Encoding]::UTF8)
    Assert-Test ($maintenanceSource.Contains('--maintenance-finalize') -and $maintenanceSource.Contains('--maintenance-user-context')) 'Maintenance executable owns reboot and user-context finalization'
    Assert-Test ($installerSource.Contains('CurrentDictionaryVersionStamp') -and $serviceSource.Contains('CurrentDictionaryVersionStamp') -and $maintenanceSource.Contains('CurrentDictionaryVersionStamp')) 'Installer, compiler and service share one dictionary manifest stamp'
    $imm32Source = [IO.File]::ReadAllText((Join-Path $repo 'imm32\imm32_ime.cpp'), [Text.Encoding]::UTF8)
    Assert-Test ($imm32Source.Contains('CurrentVersionDir')) 'IMM32 resolves resources through CurrentVersionDir'
    $tsfSource = [IO.File]::ReadAllText((Join-Path $repo 'shared\tsf_registration.h'), [Text.Encoding]::UTF8)
    Assert-Test ($tsfSource.Contains('SetComServerClassPathInView') -and $tsfSource.Contains('ActivateLegacyImeForCurrentUser') -and $tsfSource.Contains('RemoveLegacyImeUserState')) 'TSF/IMM32 registration supports in-place path updates and split user cleanup'
    Assert-Test (-not $tsfSource.Contains('CopyFileW(sourcePath.c_str(), installedPath.c_str(), FALSE)')) 'Legacy IME replacement no longer directly overwrites an in-use file'

    Assert-Test (-not (Test-Path (Join-Path $repo 'test\test_installer_restart_policy.cpp'))) 'Obsolete restart-policy test removed'
    Assert-Test (Test-Path $setup) 'Packaged setup exists'
    $bytes = [IO.File]::ReadAllBytes($setup)
    $magic = [Text.Encoding]::ASCII.GetString($bytes, $bytes.Length - 16, 16)
    Assert-Test ($magic -eq 'PYIME_SETUP_V1!!') 'Setup payload trailer magic'
    $offset = [BitConverter]::ToUInt64($bytes, $bytes.Length - 32)
    $size = [BitConverter]::ToUInt64($bytes, $bytes.Length - 24)
    $archive = New-Object byte[] ([int]$size)
    [Array]::Copy($bytes, [int]$offset, $archive, 0, [int]$size)
    $stream = New-Object IO.MemoryStream(,$archive)
    $zip = New-Object IO.Compression.ZipArchive($stream, [IO.Compression.ZipArchiveMode]::Read)
    $names = @($zip.Entries | ForEach-Object { $_.FullName })
    foreach ($required in @(
        'bin/x86/PinyinIME.exe', 'bin/x64/PinyinIME.exe', 'bin/arm64/PinyinIME.exe',
        'bin/x86/PinyinIMEDictService.exe', 'bin/x64/PinyinIMEDictService.exe', 'bin/arm64/PinyinIMEDictService.exe',
        'bin/x86/dict_compiler.exe', 'bin/x64/dict_compiler.exe', 'bin/arm64/dict_compiler.exe',
        'bin/x86/uninstaller.exe', 'bin/x64/uninstaller.exe', 'bin/arm64/uninstaller.exe',
        'PinyinIMETSFx86.dll', 'PinyinIMETSFx64.dll',
        'PinyinIMETSFarm64.dll', 'PinyinIMETSFarm64x.dll',
        'PinyinIMEIMMx86.ime',
        'opencc/s2t.json', 'opencc/STPhrases.ocd2',
        'cn_dicts/8105.dict.yaml', 'cn_dicts/base.dict.yaml',
        'en_dicts/en.dict.yaml', 'en_dicts/cn_en.txt'
    )) {
        Assert-Test ($names -contains $required) "Setup payload contains $required"
    }
    $zipUninstaller = $zip.GetEntry('bin/x64/uninstaller.exe')
    Assert-Test ($zipUninstaller.Length -eq (Get-Item (Join-Path $release 'uninstaller.exe')).Length) 'Setup payload contains current x64 uninstaller'
    $zip.Dispose()
    $stream.Dispose()

    Write-Host 'All installer/uninstaller tests passed.' -ForegroundColor Cyan
    exit 0
}
finally {
    if ($installerProcess -and -not $installerProcess.HasExited) { Stop-Process -Id $installerProcess.Id -Force }
    if ($uninstallerProcess -and -not $uninstallerProcess.HasExited) { Stop-Process -Id $uninstallerProcess.Id -Force }
    if ($rebootPreviewProcess -and -not $rebootPreviewProcess.HasExited) { Stop-Process -Id $rebootPreviewProcess.Id -Force }
}
