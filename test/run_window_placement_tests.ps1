$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$build = Join-Path $repo 'build'
$preview = Join-Path $build 'ui_preview'

function Assert-Test([bool]$condition, [string]$message) {
    if (-not $condition) { throw "FAIL: $message" }
    Write-Host "PASS: $message" -ForegroundColor Green
}

Write-Host 'Building window placement test targets...' -ForegroundColor Cyan
& cmake --build $build --config Release --target PinyinIME PinyinIMEInstallerUiPreview PinyinIMEUninstallerUiPreview | Out-Host
Assert-Test ($LASTEXITCODE -eq 0) 'Window placement targets build successfully'

Add-Type -AssemblyName System.Windows.Forms
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class WindowPlacementNative {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    public delegate bool EnumWindowsProc(IntPtr hwnd, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr lParam);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint processId);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll", CharSet=CharSet.Unicode, EntryPoint="GetWindowTextLengthW")] public static extern int GetWindowTextLength(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr hwnd, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll", EntryPoint="SendMessageW")] public static extern IntPtr SendMessage(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll", EntryPoint="SendMessageW")] public static extern IntPtr SendMessageRect(IntPtr hwnd, uint msg, IntPtr wParam, ref RECT rect);

    public static IntPtr FindVisibleWindow(int processId) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr hwnd, IntPtr lParam) {
            uint pid;
            GetWindowThreadProcessId(hwnd, out pid);
            if (pid == (uint)processId && IsWindowVisible(hwnd) && GetWindowTextLength(hwnd) > 0) {
                found = hwnd;
                return false;
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static RECT MoveTo(IntPtr hwnd, int left, int top) {
        SetWindowPos(hwnd, IntPtr.Zero, left, top, 0, 0, 0x0001 | 0x0004 | 0x0010);
        RECT rect;
        GetWindowRect(hwnd, out rect);
        return rect;
    }

    public static RECT SendDpiChanged(IntPtr hwnd, int left, int top) {
        RECT suggestion = new RECT { Left = left, Top = top, Right = left + 100, Bottom = top + 100 };
        SendMessageRect(hwnd, 0x02E0, new IntPtr(0x00600060), ref suggestion);
        RECT rect;
        GetWindowRect(hwnd, out rect);
        return rect;
    }

    public static RECT SendDisplayChange(IntPtr hwnd) {
        SendMessage(hwnd, 0x007E, IntPtr.Zero, IntPtr.Zero);
        RECT rect;
        GetWindowRect(hwnd, out rect);
        return rect;
    }
}
"@

function Wait-VisibleWindow([System.Diagnostics.Process]$process, [string]$label) {
    for ($i = 0; $i -lt 60; $i++) {
        $hwnd = [WindowPlacementNative]::FindVisibleWindow($process.Id)
        if ($hwnd -ne [IntPtr]::Zero) { return $hwnd }
        Start-Sleep -Milliseconds 100
    }
    throw "$label window did not appear"
}

function Move-WindowWithinWorkArea([IntPtr]$hwnd, [string]$label) {
    $before = New-Object WindowPlacementNative+RECT
    [WindowPlacementNative]::GetWindowRect($hwnd, [ref]$before) | Out-Null
    $work = [System.Windows.Forms.Screen]::FromHandle($hwnd).WorkingArea
    $width = $before.Right - $before.Left
    $height = $before.Bottom - $before.Top
    $targetLeft = if ($before.Left - $work.Left -ge 120) { $before.Left - 120 } else { $before.Left + 120 }
    $targetTop = if ($before.Top - $work.Top -ge 80) { $before.Top - 80 } else { $before.Top + 80 }
    $targetLeft = [Math]::Min([Math]::Max($work.Left, $targetLeft), [Math]::Max($work.Left, $work.Right - $width))
    $targetTop = [Math]::Min([Math]::Max($work.Top, $targetTop), [Math]::Max($work.Top, $work.Bottom - $height))
    $moved = [WindowPlacementNative]::MoveTo($hwnd, $targetLeft, $targetTop)
    Assert-Test ($moved.Left -ne $before.Left -or $moved.Top -ne $before.Top) "$label moves away from its initial centered position"
    return $moved
}

function Assert-PreservedPosition([WindowPlacementNative+RECT]$expected,
                                   [WindowPlacementNative+RECT]$actual,
                                   [string]$message) {
    Assert-Test ($actual.Left -eq $expected.Left -and $actual.Top -eq $expected.Top) $message
}

$process = $null
try {
    $process = Start-Process -FilePath (Join-Path $build 'Release\PinyinIME.exe') -ArgumentList '--ui-preview-light' -PassThru
    $hwnd = Wait-VisibleWindow $process 'Settings'
    $moved = Move-WindowWithinWorkArea $hwnd 'Settings'
    [WindowPlacementNative]::SendMessage($hwnd, 0x0232, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    $afterExitSizeMove = New-Object WindowPlacementNative+RECT
    [WindowPlacementNative]::GetWindowRect($hwnd, [ref]$afterExitSizeMove) | Out-Null
    Assert-PreservedPosition $moved $afterExitSizeMove 'Settings keeps its position after WM_EXITSIZEMOVE'
    Assert-PreservedPosition $moved ([WindowPlacementNative]::SendDpiChanged($hwnd, $moved.Left, $moved.Top)) 'Settings keeps its position across WM_DPICHANGED'
    Assert-PreservedPosition $moved ([WindowPlacementNative]::SendDisplayChange($hwnd)) 'Settings keeps its position across WM_DISPLAYCHANGE'
} finally {
    if ($process -and -not $process.HasExited) { Stop-Process -Id $process.Id -Force }
}

foreach ($example in @(
    @{ Name = 'Installer'; Exe = Join-Path $preview 'installer_ui_preview.exe' },
    @{ Name = 'Uninstaller'; Exe = Join-Path $preview 'uninstaller_ui_preview.exe' }
)) {
    $process = $null
    try {
        $process = Start-Process -FilePath $example.Exe -PassThru
        $hwnd = Wait-VisibleWindow $process $example.Name
        $moved = Move-WindowWithinWorkArea $hwnd $example.Name
        Assert-PreservedPosition $moved ([WindowPlacementNative]::SendDpiChanged($hwnd, $moved.Left, $moved.Top)) "$($example.Name) keeps its position across WM_DPICHANGED"
    } finally {
        if ($process -and -not $process.HasExited) { Stop-Process -Id $process.Id -Force }
    }
}

Write-Host 'All window placement tests passed.' -ForegroundColor Cyan
