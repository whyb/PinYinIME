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
#include "../shared/runtime_paths.h"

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

bool PerformUninstall(const std::wstring& requestedDirectory, bool preserveData,
                      HWND owner, const ProgressSink& sink, std::wstring& error,
                      bool& rebootRequired) {
    const std::wstring installDir = NormalizeDir(requestedDirectory);
    if (installDir.empty() || installDir.size() <= 3) {
        error = L"卸载路径无效";
        return false;
    }

    sink(4, L"正在停止后台服务...", L"停止 PinyinIMEDictService.exe");
    StopServiceBestEffort(installDir);

    std::vector<std::wstring> lockedResources = {
        pinyin_paths::JoinPath(installDir, L"PinyinIME.exe"),
        pinyin_paths::JoinPath(installDir, L"PinyinIMEDictService.exe"),
        pinyin_paths::JoinPath(installDir, L"PinyinIMETSF.dll"),
        pinyin_paths::JoinPath(installDir, L"uninstaller.exe")
    };
    RestartManagerSession restartManager;
    restartManager.Open(lockedResources);
    sink(10, L"正在检查文件占用...", L"调用 Restart Manager");
    if (restartManager.Resolve(owner) == RestartManagerSession::Resolution::Cancelled) {
        error = L"用户取消了卸载";
        return false;
    }

    const std::wstring appExe = pinyin_paths::JoinPath(installDir, L"PinyinIME.exe");
    if (!FileExists(appExe)) {
        error = L"找不到 PinyinIME.exe，无法注销 TSF/COM 组件";
        return false;
    }

    sink(24, L"正在注销输入法...", L"TSF / COM / 开机启动");
    ProcessRunResult unregister = RunHiddenAndWait(appExe,
        L"--maintenance-unregister --install-dir \"" + installDir + L"\"",
        installDir, 30000);
    if (!unregister.started || unregister.timedOut || unregister.exitCode != 0) {
        error = L"TSF/COM 注销失败，已停止卸载以保护系统注册状态";
        return false;
    }

    sink(46, L"正在删除安装文件...", installDir);
    size_t pending = DeleteTreeWithRebootFallback(installDir, rebootRequired);
    if (pending > 0) sink(68, L"正在安排重启后删除...", L"部分安装文件将在重启后删除");

    if (!preserveData) {
        sink(76, L"正在删除用户设置和词库...", pinyin_paths::GetPinyinDataDirectoryW());
        pending += DeleteTreeWithRebootFallback(pinyin_paths::GetPinyinDataDirectoryW(), rebootRequired);
        if (pending > 0) sink(94, L"正在安排重启后删除...", L"部分数据文件将在重启后删除");
    } else {
        sink(94, L"正在保留用户设置和词库...", pinyin_paths::GetPinyinDataDirectoryW());
    }

    sink(96, L"正在删除卸载信息...", L"HKLM\\...\\Uninstall\\PinyinIME");
    DeleteUninstallEntry();

    restartManager.RestartApplications();
    sink(100, L"卸载完成", rebootRequired ? L"部分文件将在下次重启时删除" : L"清理成功");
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
    std::wstring error;
    bool success = PerformUninstall(state->installDir, state->preserveData, state->hwnd,
        [state](int percent, const std::wstring& status, const std::wstring& line) {
            SetUiProgress(state, percent, status, line);
        }, error, reboot);

    EnterCriticalSection(&state->lock);
    state->running = false;
    state->success = success;
    state->rebootRequired = reboot;
    state->error = error;
    if (success) {
        state->finishMessage = reboot
            ? L"部分文件当前被系统占用。\r\n\r\n这些文件将在下次重启 Windows 时自动删除。"
            : (state->preserveData
                ? L"安装文件已全部删除，用户设置和词库已保留。"
                : L"安装文件、用户设置和词库已全部删除。");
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
    int width = window.right - window.left;
    int height = window.bottom - window.top;
    SetWindowPos(dialog, nullptr,
        (GetSystemMetrics(SM_CXSCREEN) - width) / 2,
        (GetSystemMetrics(SM_CYSCREEN) - height) / 2,
        0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

enum class Page { Confirm, Progress, Error, Finish };
Page g_page = Page::Confirm;

void RequestUninstallCancel(HWND dialog, UiState* state) {
    if (state->running) {
        MessageBoxW(dialog, L"卸载正在进行，请等待当前步骤完成。",
                    L"PinyinIME 卸载程序", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (MessageBoxW(dialog, L"确定要退出 PinyinIME 卸载程序吗？",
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
        CheckDlgButton(dialog, IDC_PRESERVE_DATA, BST_UNCHECKED);
        std::wstring location = ReadRegistryString(HKEY_LOCAL_MACHINE,
            UninstallKeyPath(), L"InstallLocation");
        if (location.empty()) location = pinyin_paths::ModuleDirectoryW();
        state->installDir = NormalizeDir(location);
        std::wstring message = L"将停止后台服务并注销 TSF 与 COM 组件。\r\n\r\n安装位置：";
        message += state->installDir;
        SetDlgItemTextW(dialog, IDC_CONFIRM_MESSAGE, message.c_str());
        CenterDialog(dialog);
        return TRUE;
    }
    if (!state) return FALSE;

    switch (message) {
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_PRIMARY_BUTTON:
            if (g_page == Page::Confirm) {
                state->preserveData = IsDlgButtonChecked(dialog, IDC_PRESERVE_DATA) == BST_CHECKED;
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
                reboot ? L"PinyinIME 已卸载，需要重启" : L"PinyinIME 已成功卸载");
            SetDlgItemTextW(dialog, IDC_FINISH_DETAIL, finish.c_str());
            SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"完成");
            EnableWindow(GetDlgItem(dialog, IDC_PRIMARY_BUTTON), TRUE);
            ShowWindow(GetDlgItem(dialog, IDC_CANCEL_BUTTON), SW_HIDE);
            SetFocus(GetDlgItem(dialog, IDC_PRIMARY_BUTTON));
        } else {
            g_page = Page::Error;
            SetDlgItemTextW(dialog, IDC_PROGRESS_TITLE, L"卸载失败");
            SetDlgItemTextW(dialog, IDC_PROGRESS_STATUS, error.c_str());
            SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"关闭");
            EnableWindow(GetDlgItem(dialog, IDC_PRIMARY_BUTTON), TRUE);
            ShowWindow(GetDlgItem(dialog, IDC_CANCEL_BUTTON), SW_HIDE);
            EnterCriticalSection(&state->lock);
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

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR commandLine, int) {
    if (!IsUserAdmin()) {
        RelaunchElevated(instance, commandLine ? commandLine : L"");
        return 0;
    }
    const bool silent = commandLine && wcsstr(commandLine, L"/S");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX controls = { sizeof(controls), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&controls);

    if (silent) {
        std::wstring location = ReadRegistryString(HKEY_LOCAL_MACHINE,
            UninstallKeyPath(), L"InstallLocation");
        if (location.empty()) location = pinyin_paths::ModuleDirectoryW();
        bool reboot = false;
        std::wstring error;
        bool ok = PerformUninstall(NormalizeDir(location), false, nullptr,
            [](int, const std::wstring&, const std::wstring&) {}, error, reboot);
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
