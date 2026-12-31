// exe/main.cpp — PinyinIME.exe 隐藏设置/反馈助手
// 系统 Input Indicator 由架构对应的 PinyinIMETSF*.dll 的 GUID_LBI_INPUTMODE
// 语言栏按钮提供；本进程只负责设置窗口和浏览器反馈，不创建重复托盘图标。
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <imm.h>
#include <string>
#include "../shared/pinyin_settings.h"
#include "../shared/theme_utils.h"
#include "../shared/utf_utils.h"
#include "../shared/ime_ipc.h"
#include "../shared/dpi_helper.h"
#include "../shared/runtime_paths.h"
#include "settings_window.h"
#include "resource.h"
#include "maintenance.h"

PinyinSettings g_settings;

namespace {
static HINSTANCE g_hInst = nullptr;
static HWND g_hWnd = nullptr;
static bool g_uiPreviewMode = false;
static ULONG_PTR g_gdiplusToken = 0;
static UINT g_uMsgOpenSettings = 0;
static UINT g_uMsgOpenFeedback = 0;
static UINT g_uMsgSettingsChanged = 0;

void EnsureHelperAutostart() {
    wchar_t exePath[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(g_hInst, exePath, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return;

    const std::wstring selfPath(exePath, length);
    const size_t slash = selfPath.find_last_of(L"\\/");
    const std::wstring selfDir =
        slash == std::wstring::npos ? std::wstring() : selfPath.substr(0, slash);
    HKEY uninstall = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PinyinIME",
            0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &uninstall) == ERROR_SUCCESS) {
        wchar_t current[MAX_PATH * 2] = {};
        DWORD type = 0;
        DWORD bytes = sizeof(current);
        if (RegQueryValueExW(uninstall, L"CurrentVersionDir", nullptr, &type,
                reinterpret_cast<BYTE*>(current), &bytes) == ERROR_SUCCESS &&
            type == REG_SZ && current[0] != L'\0') {
            std::wstring currentDir(current);
            while (currentDir.size() > 3 &&
                   (currentDir.back() == L'\\' || currentDir.back() == L'/')) {
                currentDir.pop_back();
            }
            if (_wcsicmp(currentDir.c_str(), selfDir.c_str()) != 0) {
                RegCloseKey(uninstall);
                // An older version that is still loaded must not overwrite the
                // newer version's HKCU Run entry.
                return;
            }
        }
        RegCloseKey(uninstall);
    }
    const std::wstring command = L"\"" + std::wstring(exePath) + L"\" --tray";
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
            0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return;
    }
    RegSetValueExW(key, L"PinyinIMEHelper", 0, REG_SZ,
        reinterpret_cast<const BYTE*>(command.c_str()),
        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
}

void ReloadSettingsFromDisk() {
    pinyin_paths::EnsurePinyinDataDirectoriesW();
    const std::string configPath =
        pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinSettingsPathW());
    PinyinSettings latest;
    if (latest.loadFromFile(configPath)) g_settings = latest;
}

void OpenFeedback(HWND owner) {
    ShellExecuteW(owner, L"open", L"https://github.com/whyb/PinYinIME/issues/",
                  nullptr, nullptr, SW_SHOWNORMAL);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_uMsgOpenSettings && msg == g_uMsgOpenSettings) {
        SettingsWindow::show(g_hInst, hwnd, {}, g_uiPreviewMode);
        return 0;
    }
    if (g_uMsgOpenFeedback && msg == g_uMsgOpenFeedback) {
        OpenFeedback(hwnd);
        return 0;
    }
    if (g_uMsgSettingsChanged && msg == g_uMsgSettingsChanged) {
        ReloadSettingsFromDisk();
        SettingsWindow::refreshExisting();
        return 0;
    }

    switch (msg) {
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void AllowCrossIntegrityMessages(HWND hwnd) {
    const UINT messages[] = {
        g_uMsgOpenSettings, g_uMsgOpenFeedback, g_uMsgSettingsChanged
    };
    for (UINT message : messages) {
        if (message) {
            ChangeWindowMessageFilterEx(hwnd, message, MSGFLT_ALLOW, nullptr);
        }
    }
}

void PostToExistingInstance(bool feedback) {
    HWND existing = nullptr;
    for (int attempt = 0; attempt < 40 && !existing; ++attempt) {
        existing = FindWindowW(PinyinIME_MAIN_WINDOW_CLASS, nullptr);
        if (!existing) Sleep(50);
    }
    const UINT message = RegisterWindowMessageW(
        feedback ? PinyinIME_MSG_OPEN_FEEDBACK : PinyinIME_MSG_OPEN_SETTINGS);
    if (existing && message) {
        PostMessageW(existing, message, 0, 0);
    }
}
} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR lpCmdLine, int) {
    ImmDisableIME(static_cast<DWORD>(-1));
    ImmDisableTextFrameService(static_cast<DWORD>(-1));
    bool trayOnly = false;
    bool feedback = false;
    bool previewDark = false;
    bool previewLight = false;
    bool unsupportedMaintenanceCommand = false;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(lpCmdLine, &argc);
        if (argv) {
            const int maintenanceExit = maintenance::RunMaintenanceCommand(argc, argv);
            if (maintenanceExit >= 0) {
                LocalFree(argv);
                return maintenanceExit;
            }
            for (int i = 0; i < argc; ++i) {
                if (_wcsnicmp(argv[i], L"--maintenance-", 14) == 0) {
                    unsupportedMaintenanceCommand = true;
                }
                if (_wcsicmp(argv[i], L"--tray") == 0) trayOnly = true;
                if (_wcsicmp(argv[i], L"--feedback") == 0) feedback = true;
                if (_wcsicmp(argv[i], L"--ui-preview-dark") == 0) previewDark = true;
                if (_wcsicmp(argv[i], L"--ui-preview-light") == 0) previewLight = true;
            }
            LocalFree(argv);
        }
    }
    if (unsupportedMaintenanceCommand) {
        // A maintenance invocation must never degrade into an interactive
        // settings window. Older packages that receive a newer maintenance
        // switch used to fall through here and pop the settings UI in the
        // middle of an installer/rollback.
        maintenance::AppendLog(L"Unsupported maintenance command; refusing to open settings UI");
        return 2;
    }

    const bool previewMode = previewDark || previewLight;
    g_uiPreviewMode = previewMode;
    const std::wstring singleInstanceName = previewMode
        ? L"Local\\PinyinIME_SingleInstance_UI_PREVIEW"
        : std::wstring(PinyinIME_SINGLE_INSTANCE_MUTEX);
    HANDLE singleMutex = CreateMutexW(nullptr, FALSE, singleInstanceName.c_str());
    const DWORD mutexError = GetLastError();
    if (!singleMutex) {
        MessageBoxW(nullptr, L"无法创建极简拼音输入法单实例互斥量。",
                    L"极简拼音输入法", MB_OK | MB_ICONERROR);
        return 1;
    }
    if (mutexError == ERROR_ALREADY_EXISTS) {
        CloseHandle(singleMutex);
        if (!trayOnly) PostToExistingInstance(feedback);
        return 0;
    }

    g_hInst = hInstance;
    if (!previewMode) EnsureHelperAutostart();
    DpiHelper::EnablePerMonitorV2();
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // The settings window uses GDI+ for avatar loading and custom drawing. GDI+ must
    // be initialized before any Gdiplus object is constructed, or LoadAvatar can
    // crash while constructing its image wrapper.
    Gdiplus::GdiplusStartupInput gdiplusStartupInput;
    const Gdiplus::Status gdiplusStatus =
        Gdiplus::GdiplusStartup(&g_gdiplusToken, &gdiplusStartupInput, nullptr);
    if (gdiplusStatus != Gdiplus::Ok) {
        if (SUCCEEDED(comResult)) CoUninitialize();
        CloseHandle(singleMutex);
        MessageBoxW(nullptr, L"无法初始化设置窗口绘图组件 GDI+。",
                    L"极简拼音输入法", MB_OK | MB_ICONERROR);
        return 1;
    }

    INITCOMMONCONTROLSEX controls = {};
    controls.dwSize = sizeof(controls);
    controls.dwICC = ICC_STANDARD_CLASSES | ICC_TAB_CLASSES;
    InitCommonControlsEx(&controls);

    pinyin_paths::EnsurePinyinDataDirectoriesW();
    const std::string configPath =
        pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinSettingsPathW());
    if (!g_settings.loadFromFile(configPath)) {
        pinyin_theme::ApplyFirstInstallAppearance(g_settings);
    }
    if (previewDark) {
        g_settings.followSystemTheme = false;
        g_settings.applySkin(3);
    } else if (previewLight) {
        g_settings.followSystemTheme = false;
        g_settings.applySkin(8);
    }

    g_uMsgOpenSettings = RegisterWindowMessageW(PinyinIME_MSG_OPEN_SETTINGS);
    g_uMsgOpenFeedback = RegisterWindowMessageW(PinyinIME_MSG_OPEN_FEEDBACK);
    g_uMsgSettingsChanged = RegisterWindowMessageW(PinyinIME_MSG_SETTINGS_CHANGED);

    WNDCLASSEXW windowClass = {};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = MainWndProc;
    windowClass.hInstance = hInstance;
    windowClass.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    windowClass.hIconSm = windowClass.hIcon;
    windowClass.lpszClassName = PinyinIME_MAIN_WINDOW_CLASS;
    RegisterClassExW(&windowClass);

    g_hWnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        PinyinIME_MAIN_WINDOW_CLASS, L"极简拼音输入法",
        WS_POPUP, -32000, -32000, 0, 0,
        nullptr, nullptr, hInstance, nullptr);
    if (!g_hWnd) {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        if (SUCCEEDED(comResult)) CoUninitialize();
        CloseHandle(singleMutex);
        return 1;
    }

    AllowCrossIntegrityMessages(g_hWnd);

    if (feedback) {
        PostMessageW(g_hWnd, g_uMsgOpenFeedback, 0, 0);
    } else if (!trayOnly) {
        PostMessageW(g_hWnd, g_uMsgOpenSettings, 0, 0);
    }

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    if (g_gdiplusToken) {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
    }
    if (SUCCEEDED(comResult)) CoUninitialize();
    CloseHandle(singleMutex);
    return 0;
}
