#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <functional>
#include <algorithm>

#include "installer_common.h"
#include "installer_resources.h"
#include "installer_theme.h"
#include "../shared/pinyin_settings.h"
#include "../shared/theme_utils.h"
#include "../shared/runtime_paths.h"
#include "../exe/registration.h"
#include "../exe/service_manager.h"

using namespace installer;

namespace {

constexpr UINT WM_APP_PROGRESS = WM_APP + 30;
constexpr UINT WM_APP_DONE = WM_APP + 31;

using ProgressSink = std::function<void(int, const std::wstring&, const std::wstring&)>;

struct UiState {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    CRITICAL_SECTION lock = {};
    std::wstring installDir;
    std::wstring status;
    std::wstring log;
    std::wstring error;
    std::wstring finishMessage;
    int percent = 0;
    bool preserveData = false;
    bool running = false;
    bool success = false;
    bool rebootRequired = false;
};

std::wstring UnregisterInputMethodComponents(const std::wstring& installDir) {
    std::wstring warnings;
    auto appendWarning = [&](const wchar_t* message) {
        if (!warnings.empty()) warnings += L"\r\n";
        warnings += message;
    };

    HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInitialized = SUCCEEDED(comResult);

    if (ServiceManager::isServiceRunning() && !ServiceManager::stopService(8000)) {
        appendWarning(L"后台词库服务未能正常停止");
    }
    if (!ServiceManager::uninstallAutoStart()) {
        appendWarning(L"开机启动任务未能完全删除");
    }
    {
        HKEY runKey = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                0, KEY_SET_VALUE, &runKey) == ERROR_SUCCESS) {
            RegDeleteValueW(runKey, L"PinyinIMEHelper");
            RegCloseKey(runKey);
        }
    }
    const TsfRegistrationResult registration = UnregisterTsfInstallation(installDir);
    if (FAILED(registration.x64)) {
        appendWarning(L"64 位 TSF / COM 注册未能完全注销");
    }
    if (FAILED(registration.x86)) {
        appendWarning(L"32 位 TSF / COM 注册未能完全注销");
    }

    wchar_t clsid[64] = {};
    if (StringFromGUID2(CLSID_PinyinIME, clsid, ARRAYSIZE(clsid)) > 0) {
        const std::wstring className = std::wstring(L"CLSID\\") + clsid;
        const std::wstring inproc = className + L"\\InprocServer32";
        const std::wstring wow64 = L"Wow6432Node\\" + className;
        const LONG results[] = {
            RegDeleteTreeW(HKEY_CLASSES_ROOT, inproc.c_str()),
            RegDeleteTreeW(HKEY_CLASSES_ROOT, className.c_str()),
            RegDeleteTreeW(HKEY_CLASSES_ROOT, (L"Wow6432Node\\" + inproc).c_str()),
            RegDeleteTreeW(HKEY_CLASSES_ROOT, wow64.c_str())
        };
        for (LONG result : results) {
            if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND &&
                result != ERROR_PATH_NOT_FOUND) {
                appendWarning(L"COM 类注册信息未能完全删除");
                break;
            }
        }
    }

    if (comInitialized) CoUninitialize();
    (void)installDir;
    return warnings;
}

bool PerformUninstall(const std::wstring& requestedDirectory, bool preserveData,
                      HWND owner, const ProgressSink& sink, std::wstring& error,
                      bool& rebootRequired, bool& explorerRestartWarning) {
    const std::wstring installDir = NormalizeDir(requestedDirectory);
    if (installDir.empty() || installDir.size() <= 3) {
        error = L"卸载路径无效";
        return false;
    }
    const DWORD installAttributes = GetFileAttributesW(installDir.c_str());
    if (installAttributes == INVALID_FILE_ATTRIBUTES ||
        !(installAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        error = L"安装目录不存在，卸载未完成";
        return false;
    }
    if (installAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        error = L"安装目录是链接或重解析点，已拒绝卸载以保护系统文件";
        return false;
    }

    sink(4, L"正在停止后台服务...", L"停止 PinyinIMEDictService.exe");
    StopServiceBestEffort(installDir);

    std::vector<std::wstring> lockedResources = {
        pinyin_paths::JoinPath(installDir, L"PinyinIME.exe"),
        pinyin_paths::JoinPath(installDir, L"PinyinIMEDictService.exe"),
        pinyin_paths::JoinPath(installDir, L"PinyinIMETSF.dll"),
        pinyin_paths::JoinPath(installDir, L"PinyinIMETSF32.dll"),
        pinyin_paths::JoinPath(installDir, L"uninstaller.exe")
    };
    RestartManagerSession restartManager;
    if (!restartManager.Open(lockedResources)) {
        error = L"无法检查文件占用，卸载未完成";
        return false;
    }
    sink(10, L"正在检查文件占用...", L"调用 Restart Manager");
    const RestartManagerSession::Resolution resolution =
        restartManager.Resolve(owner, L"卸载", true);
    if (resolution == RestartManagerSession::Resolution::Cancelled) {
        error = L"用户取消了卸载，卸载未完成";
        return false;
    }
    if (resolution == RestartManagerSession::Resolution::Failed) {
        error = L"无法处理文件占用，卸载未完成";
        return false;
    }
    if (resolution == RestartManagerSession::Resolution::RebootCleanup) {
        if (!restartManager.ScheduleRegisteredResourcesForReboot()) {
            error = L"无法安排重启后清理占用文件，卸载未完成";
            return false;
        }
        rebootRequired = true;
    }

    sink(24, L"正在注销输入法组件...", L"COM / TSF / 开机启动任务");
    std::wstring shortcutWarnings;
    if (!RemoveApplicationShortcuts(&shortcutWarnings)) {
        OutputDebugStringW(L"[Uninstaller] Failed to remove one or more shortcuts.\n");
    }
    std::wstring unregisterWarnings = UnregisterInputMethodComponents(installDir);
    if (!shortcutWarnings.empty()) {
        if (!unregisterWarnings.empty()) unregisterWarnings += L"\r\n";
        unregisterWarnings += shortcutWarnings;
    }
    if (!unregisterWarnings.empty()) {
        sink(42, L"输入法组件已注销，存在警告", unregisterWarnings);
    } else {
        sink(42, L"输入法组件注销完成", L"COM / TSF / 开机启动任务已清理");
    }

    // If explorer.exe was force-closed and Windows relaunched it before the
    // delete phase, close that replacement shell again so it cannot re-lock
    // PinyinIMETSF.dll. The captured original identity is restored below only
    // after all deletion and cleanup steps have completed.
    restartManager.CloseRestartedExplorers();

    sink(46, L"正在删除安装文件...", installDir);
    size_t cleanupFailures = 0;
    size_t pending = DeleteTreeWithRebootFallback(installDir, rebootRequired,
                                                  &cleanupFailures);
    if (pending > 0) sink(68, L"正在安排重启后删除...", L"部分安装文件将在重启后删除");

    std::wstring installStateError;
    if (!install_state::Remove(install_state::DefaultPath(), &installStateError)) {
        ++cleanupFailures;
        sink(72, L"无法清理待安装状态", installStateError);
    }

    if (!preserveData) {
        sink(76, L"正在删除用户设置和词库...", pinyin_paths::GetPinyinDataDirectoryW());
        pending += DeleteTreeWithRebootFallback(pinyin_paths::GetPinyinDataDirectoryW(),
                                                rebootRequired, &cleanupFailures);
        if (pending > 0) sink(94, L"正在安排重启后删除...", L"部分数据文件将在重启后删除");
    } else {
        sink(94, L"正在保留用户设置和词库...", pinyin_paths::GetPinyinDataDirectoryW());
    }

    if (cleanupFailures > 0) {
        error = L"部分文件既无法删除，也无法安排重启后清理，卸载未完成";
        return false;
    }

    sink(96, L"正在删除卸载信息...", L"HKLM\\...\\Uninstall\\PinyinIME");
    DeleteUninstallEntry();

    // The occupied-file check happens before deletion. Restore any
    // force-closed explorer.exe only now that uninstall cleanup is complete.
    explorerRestartWarning = !restartManager.RestartApplications();
    sink(100, L"卸载完成",
         explorerRestartWarning
             ? L"部分程序未能自动恢复"
             : (rebootRequired ? L"部分文件将在下次重启时删除" : L"清理成功"));
    return true;
}

void SetUiProgress(UiState* state, int percent, const std::wstring& status,
                   const std::wstring& logLine) {
    EnterCriticalSection(&state->lock);
    state->percent = std::max(0, std::min(100, percent));
    state->status = status;
    if (!logLine.empty()) {
        state->log += L"• " + logLine + L"\r\n";
        if (state->log.size() > 64000) state->log.erase(0, state->log.size() - 64000);
    }
    LeaveCriticalSection(&state->lock);
    PostMessageW(state->hwnd, WM_APP_PROGRESS, 0, 0);
}

DWORD WINAPI UninstallThread(LPVOID parameter) {
    UiState* state = (UiState*)parameter;
    bool reboot = false;
    bool explorerRestartWarning = false;
    std::wstring error;
    bool success = PerformUninstall(state->installDir, state->preserveData, state->hwnd,
        [state](int percent, const std::wstring& status, const std::wstring& line) {
            SetUiProgress(state, percent, status, line);
        }, error, reboot, explorerRestartWarning);

    EnterCriticalSection(&state->lock);
    state->running = false;
    state->success = success;
    state->rebootRequired = reboot;
    state->error = error;
    if (success) {
        std::wstring finishMessage = reboot
            ? L"部分文件当前被系统占用。\r\n\r\n这些文件将在下次重启 Windows 时自动删除。"
            : (state->preserveData
                ? L"安装文件已全部删除，用户设置和词库已保留。"
                : L"安装文件、用户设置和词库已全部删除。");
        if (explorerRestartWarning) {
            finishMessage +=
                L"\r\n\r\n注意：explorer.exe 未能自动重新启动。"
                L"请按 Ctrl+Shift+Esc 打开任务管理器，选择“运行新任务”并输入 explorer.exe。";
        }
        state->finishMessage = std::move(finishMessage);
    }
    LeaveCriticalSection(&state->lock);
    PostMessageW(state->hwnd, WM_APP_DONE, 0, 0);
    return 0;
}

void ShowControl(HWND dialog, int id, bool visible) {
    HWND control = GetDlgItem(dialog, id);
    if (control) ShowWindow(control, visible ? SW_SHOW : SW_HIDE);
}

void ShowConfirm(HWND dialog, bool visible) {
    const int ids[] = { IDC_CONFIRM_TITLE, IDC_CONFIRM_MESSAGE, IDC_PRESERVE_DATA };
    for (int id : ids) ShowControl(dialog, id, visible);
}

void ShowProgress(HWND dialog, bool visible) {
    const int ids[] = { IDC_PROGRESS_TITLE, IDC_PROGRESS_STATUS,
                        IDC_PROGRESS_BAR, IDC_PROGRESS_LOG };
    for (int id : ids) ShowControl(dialog, id, visible);
}

void ShowFinish(HWND dialog, bool visible) {
    const int ids[] = { IDC_FINISH_TITLE, IDC_FINISH_DETAIL };
    for (int id : ids) ShowControl(dialog, id, visible);
}

void UpdateProgressControls(UiState* state) {
    std::wstring status, log;
    int percent = 0;
    EnterCriticalSection(&state->lock);
    status = state->status;
    log = state->log;
    percent = state->percent;
    LeaveCriticalSection(&state->lock);
    SetDlgItemTextW(state->hwnd, IDC_PROGRESS_STATUS, status.c_str());
    SetDlgItemTextW(state->hwnd, IDC_PROGRESS_LOG, log.c_str());
    SendDlgItemMessageW(state->hwnd, IDC_PROGRESS_LOG, EM_SETSEL, (WPARAM)log.size(), (LPARAM)log.size());
    SendDlgItemMessageW(state->hwnd, IDC_PROGRESS_LOG, EM_SCROLLCARET, 0, 0);
    SendDlgItemMessageW(state->hwnd, IDC_PROGRESS_BAR, PBM_SETPOS, percent, 0);
}

void CenterDialog(HWND dialog) {
    RECT window = {};
    GetWindowRect(dialog, &window);
    const int width = window.right - window.left;
    const int height = window.bottom - window.top;

    MONITORINFO monitor{sizeof(monitor)};
    const HMONITOR handle = MonitorFromWindow(dialog, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(handle, &monitor)) {
        const RECT& work = monitor.rcWork;
        const int x = work.left + ((work.right - work.left) - width) / 2;
        const int y = work.top + ((work.bottom - work.top) - height) / 2;
        SetWindowPos(dialog, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    }
}

enum class Page { Confirm, Progress, Error, Finish };
Page g_page = Page::Confirm;


void MoveItem(HWND dialog, int id, int x, int y, int width, int height) {
    if (HWND control = GetDlgItem(dialog, id)) {
        MoveWindow(control, installer_theme::Scale(dialog, x), installer_theme::Scale(dialog, y),
                   installer_theme::Scale(dialog, width), installer_theme::Scale(dialog, height), TRUE);
    }
}

void LayoutDialog(HWND dialog) {
    constexpr int kWidth = 680;
    constexpr int kHeight = 460;
    SetWindowPos(dialog, nullptr, 0, 0,
                 installer_theme::Scale(dialog, kWidth), installer_theme::Scale(dialog, kHeight),
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

    MoveItem(dialog, IDC_HEADER_ICON, 16, 8, 28, 28);
    MoveItem(dialog, IDC_HEADER_TITLE, 52, 7, 480, 20);
    MoveItem(dialog, IDC_HEADER_SUBTITLE, 52, 25, 520, 16);
    MoveItem(dialog, IDC_CLOSE_BUTTON, kWidth - 40, 8, 28, 28);

    MoveItem(dialog, IDC_CONFIRM_TITLE, 34, 74, 612, 30);
    MoveItem(dialog, IDC_CONFIRM_MESSAGE, 34, 108, 612, 80);
    MoveItem(dialog, IDC_PRESERVE_DATA, 34, 196, 320, 30);

    MoveItem(dialog, IDC_PROGRESS_TITLE, 34, 74, 612, 30);
    MoveItem(dialog, IDC_PROGRESS_STATUS, 34, 108, 612, 20);
    MoveItem(dialog, IDC_PROGRESS_BAR, 34, 134, 612, 14);
    MoveItem(dialog, IDC_PROGRESS_LOG, 34, 160, 612, 204);

    MoveItem(dialog, IDC_FINISH_TITLE, 34, 76, 612, 30);
    MoveItem(dialog, IDC_FINISH_DETAIL, 34, 112, 612, 62);

    MoveItem(dialog, IDC_CANCEL_BUTTON, 448, 406, 90, 36);
    MoveItem(dialog, IDC_PRIMARY_BUTTON, 550, 406, 112, 36);
    installer_theme::UpdateWindowRegion(dialog);
}

void RequestUninstallCancel(HWND dialog, UiState* state) {
    if (state->running) {
        MessageBoxW(dialog, L"卸载正在进行，请等待当前步骤完成。",
                    L"极简拼音输入法卸载程序", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (MessageBoxW(dialog, L"确定要退出极简拼音输入法卸载程序吗？",
            L"退出卸载", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
        EndDialog(dialog, 0);
    }
}

INT_PTR CALLBACK UninstallerDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    UiState* state = (UiState*)GetWindowLongPtrW(dialog, DWLP_USER);
    if (message == WM_INITDIALOG) {
        state = (UiState*)lParam;
        state->hwnd = dialog;
        SetWindowLongPtrW(dialog, DWLP_USER, (LONG_PTR)state);
        HICON icon = LoadIconW(state->instance, MAKEINTRESOURCEW(IDI_APP_ICON));
        SendMessageW(dialog, WM_SETICON, ICON_BIG, (LPARAM)icon);
        SendMessageW(dialog, WM_SETICON, ICON_SMALL, (LPARAM)icon);
        SendDlgItemMessageW(dialog, IDC_HEADER_ICON, STM_SETICON, (WPARAM)icon, 0);
        SendDlgItemMessageW(dialog, IDC_PROGRESS_BAR, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
        ShowProgress(dialog, false);
        ShowFinish(dialog, false);
        ShowConfirm(dialog, true);
        installer_theme::SetCheckState(dialog, IDC_PRESERVE_DATA, false);
        std::wstring location = ReadRegistryString(HKEY_LOCAL_MACHINE,
            UninstallKeyPath(), L"InstallLocation");
        if (location.empty()) location = pinyin_paths::ModuleDirectoryW();
        state->installDir = NormalizeDir(location);
        std::wstring message = L"将停止后台服务并注销 TSF 与 COM 组件。\r\n安装位置：";
        message += state->installDir;
        SetDlgItemTextW(dialog, IDC_CONFIRM_MESSAGE, message.c_str());
        installer_theme::MakeFrameless(dialog);
        installer_theme::Apply(dialog);
        SendMessageW(dialog, DM_SETDEFID, IDC_CANCEL_BUTTON, 0);
        LayoutDialog(dialog);
        CenterDialog(dialog);
        SetForegroundWindow(dialog);
        SetFocus(dialog);
        return TRUE;
    }
    if (!state) return FALSE;

    switch (message) {
    case WM_NCCALCSIZE:
        if (wParam) {
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, 0);
            return TRUE;
        }
        break;

    case WM_DRAWITEM:
        if (installer_theme::HandleDrawItem(lParam)) return TRUE;
        break;

    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        return reinterpret_cast<INT_PTR>(installer_theme::ControlColor(
            dialog, message, reinterpret_cast<HDC>(wParam), lParam));

    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(dialog, &paint);
        installer_theme::Paint(dialog, dc, 388);
        EndPaint(dialog, &paint);
        return TRUE;
    }

    case WM_ERASEBKGND:
        return TRUE;

    case WM_SIZE:
        installer_theme::UpdateWindowRegion(dialog);
        InvalidateRect(dialog, nullptr, FALSE);
        return TRUE;

    case WM_DPICHANGED: {
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested) {
            SetWindowPos(dialog, nullptr, suggested->left, suggested->top,
                         0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        installer_theme::MakeFrameless(dialog);
        installer_theme::Apply(dialog);
        LayoutDialog(dialog);
        InvalidateRect(dialog, nullptr, FALSE);
        return TRUE;
    }

    case WM_NCHITTEST:
        if (installer_theme::IsCaptionPoint(dialog, lParam)) {
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, HTCAPTION);
            return TRUE;
        }
        break;

    case WM_DESTROY:
        installer_theme::Cleanup(dialog);
        break;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_PRESERVE_DATA:
            installer_theme::ToggleCheck(dialog, IDC_PRESERVE_DATA);
            return TRUE;
        case IDC_CLOSE_BUTTON:
            RequestUninstallCancel(dialog, state);
            return TRUE;
        case IDC_PRIMARY_BUTTON:
            if (g_page == Page::Confirm) {
                state->preserveData = installer_theme::GetCheckState(dialog, IDC_PRESERVE_DATA);
                g_page = Page::Progress;
                ShowConfirm(dialog, false);
                ShowProgress(dialog, true);
                ShowFinish(dialog, false);
                SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"卸载中...");
                EnableWindow(GetDlgItem(dialog, IDC_PRIMARY_BUTTON), FALSE);
                EnterCriticalSection(&state->lock);
                state->running = true;
                state->log.clear();
                LeaveCriticalSection(&state->lock);
                HANDLE thread = CreateThread(nullptr, 0, UninstallThread, state, 0, nullptr);
                if (thread) CloseHandle(thread);
                else {
                    state->running = false;
                    state->success = false;
                    state->error = L"无法创建工作线程";
                    PostMessageW(dialog, WM_APP_DONE, 0, 0);
                }
            } else if (g_page == Page::Finish || g_page == Page::Error) {
                EndDialog(dialog, g_page == Page::Finish ? 1 : 0);
            }
            return TRUE;
        case IDC_CANCEL_BUTTON:
        case IDCANCEL:
            RequestUninstallCancel(dialog, state);
            return TRUE;
        }
        break;

    case WM_APP_PROGRESS:
        UpdateProgressControls(state);
        return TRUE;

    case WM_APP_DONE: {
        bool success = false, reboot = false;
        std::wstring error, finish;
        EnterCriticalSection(&state->lock);
        success = state->success;
        reboot = state->rebootRequired;
        error = state->error;
        finish = state->finishMessage;
        LeaveCriticalSection(&state->lock);
        if (success) {
            g_page = Page::Finish;
            ShowProgress(dialog, false);
            ShowFinish(dialog, true);
            SetDlgItemTextW(dialog, IDC_FINISH_TITLE,
                reboot ? L"极简拼音输入法已卸载，需要重启" : L"极简拼音输入法已成功卸载");
            SetDlgItemTextW(dialog, IDC_FINISH_DETAIL, finish.c_str());
            SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"完成");
            EnableWindow(GetDlgItem(dialog, IDC_PRIMARY_BUTTON), TRUE);
            ShowWindow(GetDlgItem(dialog, IDC_CANCEL_BUTTON), SW_HIDE);
            SetFocus(GetDlgItem(dialog, IDC_PRIMARY_BUTTON));
        } else {
            const bool cancelled = error == L"用户取消了卸载，卸载未完成";
            g_page = Page::Error;
            SetDlgItemTextW(dialog, IDC_PROGRESS_TITLE,
                            cancelled ? L"卸载已取消" : L"卸载失败");
            SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"关闭");
            EnableWindow(GetDlgItem(dialog, IDC_PRIMARY_BUTTON), TRUE);
            ShowWindow(GetDlgItem(dialog, IDC_CANCEL_BUTTON), SW_HIDE);
            EnterCriticalSection(&state->lock);
            state->status = error;
            state->log += L"• 错误：" + error + L"\r\n";
            LeaveCriticalSection(&state->lock);
            UpdateProgressControls(state);
        }
        return TRUE;
    }

    case WM_CLOSE:
        RequestUninstallCancel(dialog, state);
        return TRUE;
    }
    return FALSE;
}

constexpr wchar_t kRelocatedUninstallerFlag[] = L"--relocated-uninstaller";

std::wstring CurrentExecutablePath() {
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                                static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size() - 1) return std::wstring(buffer.data(), length);
        buffer.resize(buffer.size() * 2);
    }
}

std::wstring ParentDirectory(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

std::wstring TempDirectory() {
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        const DWORD length = GetTempPathW(static_cast<DWORD>(buffer.size()), buffer.data());
        if (length == 0) return {};
        if (length < buffer.size()) return NormalizeDir(std::wstring(buffer.data(), length));
        buffer.resize(length + 1);
    }
}

bool IsWithinDirectory(const std::wstring& path, const std::wstring& directory) {
    const std::wstring normalizedPath = NormalizeDir(path);
    const std::wstring normalizedDirectory = NormalizeDir(directory);
    if (normalizedPath.size() <= normalizedDirectory.size()) return false;
    if (_wcsnicmp(normalizedPath.c_str(), normalizedDirectory.c_str(),
                  normalizedDirectory.size()) != 0) {
        return false;
    }
    return normalizedPath[normalizedDirectory.size()] == L'\\' ||
           normalizedPath[normalizedDirectory.size()] == L'/';
}

bool HasCommandLineArgument(LPWSTR commandLine, const wchar_t* argument) {
    if (!commandLine || !*commandLine) return false;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(commandLine, &argc);
    if (!argv) return false;
    bool found = false;
    for (int i = 0; i < argc && !found; ++i) {
        found = _wcsicmp(argv[i], argument) == 0;
    }
    LocalFree(argv);
    return found;
}

DWORD RelocatedParentProcessId(LPWSTR commandLine) {
    if (!commandLine || !*commandLine) return 0;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(commandLine, &argc);
    if (!argv) return 0;
    DWORD processId = 0;
    for (int i = 0; i + 1 < argc; ++i) {
        if (_wcsicmp(argv[i], kRelocatedUninstallerFlag) == 0) {
            wchar_t* end = nullptr;
            const unsigned long value = wcstoul(argv[i + 1], &end, 10);
            if (end && *end == L'\0') processId = static_cast<DWORD>(value);
            break;
        }
    }
    LocalFree(argv);
    return processId;
}

bool ShouldRelocateFromInstalledDirectory() {
    const std::wstring selfDir = NormalizeDir(ParentDirectory(CurrentExecutablePath()));
    if (selfDir.empty()) return false;
    const std::wstring installedDir = NormalizeDir(ReadRegistryString(
        HKEY_LOCAL_MACHINE, UninstallKeyPath(), L"InstallLocation"));
    if (!installedDir.empty() && _wcsicmp(selfDir.c_str(), installedDir.c_str()) == 0) {
        return true;
    }
    return FileExists(pinyin_paths::JoinPath(selfDir, L"PinyinIME.exe")) &&
           FileExists(pinyin_paths::JoinPath(selfDir, L"PinyinIMETSF.dll"));
}

bool LaunchRelocatedUninstaller(LPWSTR originalCommandLine) {
    const std::wstring selfPath = CurrentExecutablePath();
    if (selfPath.empty()) return false;

    const std::wstring tempDir = TempDirectory();
    if (tempDir.empty()) return false;
    wchar_t fileName[96] = {};
    swprintf_s(fileName, L"PinyinIME-Uninstall-%lu-%llu.exe",
               GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64()));
    const std::wstring tempExe = pinyin_paths::JoinPath(tempDir, fileName);

    if (!CopyFileW(selfPath.c_str(), tempExe.c_str(), FALSE)) return false;

    std::wstring childCommand = L"\"" + tempExe + L"\" " + kRelocatedUninstallerFlag +
                                L" " + std::to_wstring(GetCurrentProcessId());
    if (originalCommandLine && *originalCommandLine) {
        childCommand += L" ";
        childCommand += originalCommandLine;
    }
    std::vector<wchar_t> childBuffer(childCommand.begin(), childCommand.end());
    childBuffer.push_back(L'\0');

    STARTUPINFOW si = {sizeof(si)};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION pi = {};
    const BOOL started = CreateProcessW(
        tempExe.c_str(), childBuffer.data(), nullptr, nullptr, FALSE, 0, nullptr,
        tempDir.c_str(), &si, &pi);
    if (!started) {
        DeleteFileW(tempExe.c_str());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool ScheduleCmdSelfDelete(const std::wstring& selfPath) {
    if (selfPath.empty()) return false;
    SetCurrentDirectoryW(L"C:\\");

    wchar_t systemDirectory[MAX_PATH] = {};
    const UINT systemLength = GetSystemDirectoryW(systemDirectory, ARRAYSIZE(systemDirectory));
    const std::wstring comspec = (systemLength > 0 && systemLength < ARRAYSIZE(systemDirectory))
        ? pinyin_paths::JoinPath(systemDirectory, L"cmd.exe")
        : std::wstring(L"C:\\Windows\\System32\\cmd.exe");

    // The uninstaller returns immediately after launching this hidden helper.
    // The short ping delay gives the current process time to release its image handle.
    std::wstring command =
        L"/d /s /c \"for /l %i in (1,1,30) do @(del /f /q \"";
    command += selfPath;
    command += L"\" >nul 2>&1 & if not exist \"";
    command += selfPath;
    command += L"\" exit /b 0 & ping 127.0.0.1 -n 2 >nul)\"";
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');

    STARTUPINFOW si = {sizeof(si)};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    const BOOL started = CreateProcessW(
        comspec.c_str(), buffer.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, L"C:\\", &si, &pi);
    if (!started) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

class RelocatedSelfDeleteScope {
public:
    explicit RelocatedSelfDeleteScope(bool active)
        : active_(active), selfPath_(active ? CurrentExecutablePath() : std::wstring()) {}
    ~RelocatedSelfDeleteScope() {
        if (active_ && !selfPath_.empty()) ScheduleCmdSelfDelete(selfPath_);
    }

private:
    bool active_ = false;
    std::wstring selfPath_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR commandLine, int) {
#ifndef PINYINIME_UI_PREVIEW
    if (!IsUserAdmin()) {
        RelaunchElevated(instance, commandLine ? commandLine : L"");
        return 0;
    }
#endif

    const std::wstring currentExe = CurrentExecutablePath();
    const bool relocated = HasCommandLineArgument(commandLine, kRelocatedUninstallerFlag) &&
                           IsWithinDirectory(currentExe, TempDirectory());
    if (relocated) {
        SetCurrentDirectoryW(L"C:\\");
        const DWORD parentProcessId = RelocatedParentProcessId(commandLine);
        if (parentProcessId != 0) {
            HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, parentProcessId);
            if (parent) {
                WaitForSingleObject(parent, INFINITE);
                CloseHandle(parent);
            }
        }
    } else if (ShouldRelocateFromInstalledDirectory()) {
        if (LaunchRelocatedUninstaller(commandLine)) return 0;
        OutputDebugStringW(L"[Uninstaller] Failed to launch relocated temporary copy; "
                           L"falling back to the current executable.\n");
    }

    RelocatedSelfDeleteScope selfDelete(relocated);
    const bool silent = commandLine && wcsstr(commandLine, L"/S");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX controls = { sizeof(controls), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&controls);
    installer_theme::GdiplusSession gdiplus;
    if (!gdiplus.ok()) {
        CoUninitialize();
        return 1;
    }

    PinyinSettings appearanceSettings;
    const std::string settingsPath =
        pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinSettingsPathW());
    if (!appearanceSettings.loadFromFile(settingsPath)) {
        pinyin_theme::ApplyFirstInstallAppearance(appearanceSettings);
    }
#ifdef PINYINIME_UI_PREVIEW
    if (commandLine && wcsstr(commandLine, L"--ui-preview-dark")) {
        appearanceSettings.followSystemTheme = false;
        appearanceSettings.applySkin(3);
    } else if (commandLine && wcsstr(commandLine, L"--ui-preview-light")) {
        appearanceSettings.followSystemTheme = false;
        appearanceSettings.applySkin(8);
    }
#endif
    installer_theme::SetPalette(pinyin_theme::ResolveUiPalette(appearanceSettings));

    if (silent) {
        std::wstring location = ReadRegistryString(HKEY_LOCAL_MACHINE,
            UninstallKeyPath(), L"InstallLocation");
        if (location.empty()) location = pinyin_paths::ModuleDirectoryW();
        bool reboot = false;
        bool explorerRestartWarning = false;
        std::wstring error;
        bool ok = PerformUninstall(NormalizeDir(location), false, nullptr,
            [](int, const std::wstring&, const std::wstring&) {}, error, reboot,
            explorerRestartWarning);
        CoUninitialize();
        return ok ? 0 : 1;
    }

    UiState state;
    InitializeCriticalSection(&state.lock);
    state.instance = instance;
    g_page = Page::Confirm;
    INT_PTR result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_UNINSTALLER), nullptr,
        UninstallerDialogProc, (LPARAM)&state);
    DeleteCriticalSection(&state.lock);
    CoUninitialize();
    return result == -1 ? 1 : 0;
}
