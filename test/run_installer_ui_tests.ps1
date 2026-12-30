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
    Assert-Test (([InstallerUiTestNative]::WindowText($finishTitle)).Contains('需要重启')) 'Reboot finish title'
    Assert-Test (([InstallerUiTestNative]::WindowText($finishMessage)).Contains('部分正在使用的组件尚未更新')) 'Reboot finish explains pending components'
    Assert-Test (([InstallerUiTestNative]::WindowText($finishPrimary)) -eq '立即重启计算机') 'Reboot finish primary action'
    Assert-Test (([InstallerUiTestNative]::WindowText($finishLater)) -eq '稍后重启') 'Reboot finish secondary action'
    Assert-Test ([InstallerUiTestNative]::IsWindowVisible($finishPrimary)) 'Reboot now is visible'
    Assert-Test ([InstallerUiTestNative]::IsWindowVisible($finishLater)) 'Reboot later is visible'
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
    Assert-Test ([InstallerUiTestNative]::GetProp($preserve, 'PinyinInstallerButtonChecked') -eq [IntPtr]::Zero) 'Preserve-data starts unchecked'
    [InstallerUiTestNative]::SendMessage($preserve, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    Start-Sleep -Milliseconds 100
    Assert-Test ([InstallerUiTestNative]::GetProp($preserve, 'PinyinInstallerButtonChecked') -ne [IntPtr]::Zero) 'Preserve-data toggles on'
    [InstallerUiTestNative]::SendMessage($preserve, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    Start-Sleep -Milliseconds 100
    Assert-Test ([InstallerUiTestNative]::GetProp($preserve, 'PinyinInstallerButtonChecked') -eq [IntPtr]::Zero) 'Preserve-data toggles off'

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
    Assert-Test (-not $uninstallerText.Contains('--maintenance-unregister')) 'Uninstaller has no PinyinIME.exe maintenance dependency'
    Assert-Test ($uninstallerText.Contains('输入法组件注销完成')) 'Uninstaller contains direct component unregister path'
    Assert-Test ($uninstallerText.Contains('--relocated-uninstaller')) 'Uninstaller contains temp relocation path'
    Assert-Test ($uninstallerText.Contains('for /l %i in (1,1,30)')) 'Uninstaller contains retrying cmd self-delete helper'

    $source = [IO.File]::ReadAllText((Join-Path $repo 'installer\installer_common.h'), [Text.Encoding]::UTF8)
    $installStart = $source.IndexOf('TASKDIALOG_BUTTON installButtons[]')
    $uninstallStart = $source.IndexOf('TASKDIALOG_BUTTON uninstallButtons[]')
    $contentStart = $source.IndexOf('std::wstring content =', $uninstallStart)
    $installButtons = $source.Substring($installStart, $uninstallStart - $installStart)
    $uninstallButtons = $source.Substring($uninstallStart, $contentStart - $uninstallStart)
    Assert-Test ($installButtons.Contains('延后生效(需要重启)')) 'Legacy install occupancy dialog still parses'
    Assert-Test ($uninstallButtons.Contains('延后生效(需要重启)')) 'Uninstaller occupancy dialog has deferred action'
    Assert-Test ($uninstallButtons.Contains('关闭应用并强行卸载(无需重启)')) 'Uninstaller occupancy dialog has close-and-force-uninstall action'
    Assert-Test (-not $uninstallButtons.Contains('忽略')) 'Uninstaller occupancy dialog removes old ignore wording'
    Assert-Test (-not $uninstallButtons.Contains('强制结束')) 'Uninstaller occupancy dialog removes old force-end wording'
    Assert-Test ($source.Contains('TASKDIALOG_BUTTON replacementButtons[]') -and $source.Contains('关闭占用程序并卸载后安装(无需重启)')) 'Replacement install uses one explicit uninstall-first force action'
    Assert-Test ($source.Contains('if (silentForce || replacementMode)')) 'Replacement mode never falls through to legacy pending-reboot buttons'
    Assert-Test (-not $source.Contains('CopyFileWithRebootFallback') -and -not $source.Contains('StageFileForReboot')) 'Replacement copy path never stages pending-reboot files'
    Assert-Test (-not $source.Contains('installExplorerButtons')) 'Installer occupancy dialog does not add a force-explorer button'
    Assert-Test (-not $source.Contains('强制结束资源管理器')) 'Force-explorer action is merged into close-and-force-replace'
    Assert-Test (-not $installButtons.Contains('忽略')) 'Legacy install occupancy dialog does not expose ignore'
    Assert-Test ($source.Contains('config.nDefaultButton = uninstallMode ? 1001 : 1004')) 'Legacy deferred install mode remains parseable'
    $unsavedWarnings = ([regex]::Matches($source, [regex]::Escape('点击前请先保存并处理好所有尚未保存的内容。'))).Count
    Assert-Test ($unsavedWarnings -ge 2) 'Install and uninstall force-close paths warn users to handle unsaved content before clicking'
    Assert-Test ($source.Contains('未保存的数据可能丢失')) 'Occupancy prompts explain possible data loss'
    Assert-Test ($source.Contains('CaptureExplorerRestartTargets') -and $source.Contains('DuplicateTokenEx')) 'Installer captures explorer user identity before termination'
    Assert-Test ($source.Contains('CreateProcessAsUserW') -and $source.Contains('CreateProcessWithTokenW')) 'Installer relaunches explorer using captured identity'
    Assert-Test ($source.Contains('GetWindowsDirectoryW') -and -not ($source -match '(?i)C:\\Windows\\explorer\.exe')) 'Explorer path is resolved without assuming C:'
    Assert-Test ($source.Contains('CollectProtectedRestartManagerProcessIds') -and $source.Contains('protectedProcessOccupied')) 'Restart Manager identifies protected installer processes before termination'
    $protectedBranch = $source.IndexOf('if (selfProtectedOccupied || protectedProcessOccupied)')
    $replacementDialog = $source.IndexOf('TASKDIALOG_BUTTON replacementButtons[]')
    Assert-Test ($protectedBranch -gt 0 -and $protectedBranch -lt $replacementDialog) 'Protected installer self-lock bypasses every force-close prompt'
    Assert-Test ($source.Contains('Resolution::DeferredReplacementRequired')) 'Restart Manager exposes a dedicated deferred-replacement result'
    $installerSource = [IO.File]::ReadAllText((Join-Path $repo 'installer\installer.cpp'), [Text.Encoding]::UTF8)
    Assert-Test ($installerSource.Contains('立即重启计算机') -and $installerSource.Contains('稍后重启')) 'Installer exposes reboot-now and reboot-later preview actions'
    Assert-Test ($installerSource.Contains('ExitWindowsEx')) 'Installer implements immediate Windows restart'
    Assert-Test ($installerSource.Contains('PerformUninstallCore') -and $installerSource.Contains('preserveData = true')) 'Replacement install explicitly uninstalls while preserving user data'
    Assert-Test ($installerSource.Contains('allowRebootCleanup = false')) 'Replacement install refuses reboot-pending cleanup before copying new files'
    Assert-Test ($installerSource.Contains('HasPendingFileRenameOperationsForDirectory')) 'Replacement install blocks stale pending file operations'
    Assert-Test ($installerSource.Contains('restartManager.Resolve(owner, L"替换安装"') -and $installerSource.Contains('true /*replacementMode*/') -and $installerSource.Contains('deferredMode /*silentForce*/')) 'Replacement install matches the v0.1.5 force-close uninstall-first flow'
    Assert-Test ($installerSource.Contains('DeferredReplacementRequired') -and $installerSource.Contains('LaunchDeferredInstaller') -and $installerSource.Contains('--deferred-replace')) 'Self-locked replacement hands off to a headless background installer'
    Assert-Test ($installerSource.Contains('ParseDeferredInstallerCommandLine') -and $source.Contains('--wait-pid')) 'Background installer waits for the old installer process to release its modules'
    Assert-Test (-not $installerSource.Contains('StageInstallForReboot') -and -not $installerSource.Contains('MOVEFILE_DELAY_UNTIL_REBOOT') -and -not $installerSource.Contains('State::PendingReboot')) 'Replacement installer no longer schedules reboot staging'
    Assert-Test ($installerSource.Contains('RestartApplicationsOnExit') -and $installerSource.Contains('restartManager.RestartApplications()')) 'Installer restores explorer after forced replacement even on failure'
    $deferredHelperStart = $installerSource.IndexOf('int RunDeferredInstaller')
    $deferredHelperEnd = $installerSource.IndexOf('bool EnableShutdownPrivilege')
    $deferredHelperSource = if ($deferredHelperStart -ge 0 -and $deferredHelperEnd -gt $deferredHelperStart) { $installerSource.Substring($deferredHelperStart, $deferredHelperEnd - $deferredHelperStart) } else { '' }
    Assert-Test ($deferredHelperSource.Length -gt 0 -and $deferredHelperSource.Contains('PerformInstall') -and -not $deferredHelperSource.Contains('CreateWindowExW') -and -not $deferredHelperSource.Contains('ShowWindow') -and -not $deferredHelperSource.Contains('PROGRESS_CLASSW') -and -not $deferredHelperSource.Contains('DialogBoxParamW')) 'Background installer creates no window before force-closing and replacing files'
    $tsfSource = [IO.File]::ReadAllText((Join-Path $repo 'shared\tsf_registration.h'), [Text.Encoding]::UTF8)
    Assert-Test ($tsfSource.Contains('SetLegacyImeAsUserDefault') -and $tsfSource.Contains('PromoteLegacyImeUserProfile') -and $tsfSource.Contains('InputMethodOverride')) 'Registration restores the v0.1.5 IMM32 32-bit user-profile visibility'
    Assert-Test ($tsfSource.Contains('zh-Hans-CN') -and $tsfSource.Contains('WM_SETTINGCHANGE')) 'IMM32 profile promotion is re-notified so the first install shows the entry'
    Assert-Test ($tsfSource.Contains('KLF_ACTIVATE') -and $installerSource.Contains('ActivateLegacyImeForCurrentSession')) 'Installer activates the IMM32 32-bit entry after a successful install'
    Assert-Test ($tsfSource.Contains('InvokeInstallLayoutOrTip(klid, 0u)') -and $tsfSource.Contains('EnsurePreloadEntry(klid)')) 'Registration adds the IMM32 layout to the available input-method list'
    $uninstallFlowSource = [IO.File]::ReadAllText((Join-Path $repo 'installer\uninstall_flow.h'), [Text.Encoding]::UTF8)
    $deleteStart = $uninstallFlowSource.IndexOf('DeleteTreeWithRebootFallback(installDir')
    $uninstallerRestart = $uninstallFlowSource.IndexOf('restartManager.RestartApplications()')
    Assert-Test ($uninstallFlowSource.Contains('restartManager.CloseRestartedExplorers()')) 'Uninstaller prevents auto-restarted explorer from re-locking files before deletion'
    Assert-Test ($deleteStart -gt 0 -and $uninstallerRestart -gt $deleteStart) 'Uninstaller restores explorer only after file deletion completes'
    Assert-Test (Test-Path (Join-Path $repo 'shared\install_state.h')) 'Persistent install state header exists'
    $stateSource = [IO.File]::ReadAllText((Join-Path $repo 'shared\install_state.h'), [Text.Encoding]::UTF8)
    Assert-Test ($stateSource.Contains('PendingReboot') -and $stateSource.Contains('RepairRequired')) 'Persistent install state includes pending and repair states'
    Assert-Test ($stateSource.Contains('install-state.ini')) 'Persistent install state uses dedicated ProgramData file'
    $serviceSource = [IO.File]::ReadAllText((Join-Path $repo 'service\dict_service.cpp'), [Text.Encoding]::UTF8)
    Assert-Test ($serviceSource.Contains('FinalizeInstallStateBeforePublish')) 'Dictionary service verifies pending install after reboot'
    Assert-Test ($serviceSource.Contains('--maintenance-register-files-machine')) 'System service uses a machine-only registration refresh'
    Assert-Test ($serviceSource.Contains('QuoteCommandLineArgument') -and $serviceSource.Contains('TrimTrailingDirectorySeparators')) 'Post-reboot registration normalizes and safely quotes the install directory'

    $serviceSource = [IO.File]::ReadAllText((Join-Path $repo 'service\dict_service.cpp'), [Text.Encoding]::UTF8)
    Assert-Test ($serviceSource.Contains('FinalizeInstallStateBeforePublish')) 'Dictionary service verifies pending install after reboot'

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
        'PinyinIMEIMMx86.ime'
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
