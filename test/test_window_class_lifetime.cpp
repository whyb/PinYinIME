// Candidate window class registration/unregistration regression test.
#include <windows.h>
#include <gdiplus.h>

#include <cstdio>

#include "../dll/candidate_window.h"

HINSTANCE g_hDllInst = nullptr;
PinyinEngine* g_pSharedEngine = nullptr;

namespace {

int failures = 0;

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

bool ClassIsRegistered(HINSTANCE instance) {
    WNDCLASSEXW info{};
    info.cbSize = sizeof(info);
    return GetClassInfoExW(instance, CandidateWindow::kWindowClassName, &info) != FALSE;
}

LRESULT CALLBACK BandHostWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int wmain() {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    CandidateWindow window;

    window.create(instance);
    const HWND firstWindow = window.m_hwnd;
    Expect(firstWindow != nullptr, "candidate window created");
    Expect(ClassIsRegistered(instance), "candidate window class registered");
    if (firstWindow) {
        SendMessageW(firstWindow, WM_NULL, 0, 0);
        Expect(IsWindow(firstWindow) != FALSE, "candidate WndProc remains callable");

        const int screenX = GetSystemMetrics(SM_CXSCREEN) / 2;
        const int screenY = GetSystemMetrics(SM_CYSCREEN) / 2;
        const RECT validCaret = {screenX, screenY, screenX, screenY + 20};
        Expect(!window.recordTsfCaretRect(RECT{0, 0, 0, 0}, false),
               "hidden GetTextExt rectangle must not become an anchor");
        Expect(window.recordTsfCaretRect(validCaret, false),
               "valid visible caret rectangle must be recorded");
        POINT resolved{};
        Expect(window.tryGetCaretPosition(&resolved) &&
                   resolved.x == screenX && resolved.y == screenY + 20,
               "candidate position must use the recorded TSF caret anchor");
        Expect(!window.recordTsfCaretRect(RECT{0, 0, 0, 0}, false),
               "invalid GetTextExt update must be rejected");
        Expect(window.tryGetCaretPosition(&resolved) &&
                   resolved.x == screenX && resolved.y == screenY + 20,
               "invalid update must preserve the last valid candidate anchor");
    }

    window.destroy();
    Expect(window.m_hwnd == nullptr, "destroy clears handle");
    Expect(firstWindow == nullptr || IsWindow(firstWindow) == FALSE,
           "destroy removes native window");
    Expect(!ClassIsRegistered(instance),
           "destroy unregisters the DLL-owned window class");

    window.create(instance);
    Expect(window.m_hwnd != nullptr, "candidate window can be recreated");
    window.destroy();
    Expect(!ClassIsRegistered(instance),
           "recreated candidate window also unregisters its class");

    window.create(instance, true);
    Expect(window.m_hwnd != nullptr,
           "band-preferred create falls back safely without a host band");
    window.destroy();
    Expect(!ClassIsRegistered(instance),
           "band-preferred window also unregisters its class");

    WNDCLASSW hostClass{};
    hostClass.lpfnWndProc = BandHostWndProc;
    hostClass.hInstance = instance;
    hostClass.lpszClassName = L"PinyinBandHostTest";
    const ATOM hostAtom = RegisterClassW(&hostClass);
    Expect(hostAtom != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS,
           "band host test class registered");
    HWND host = CreateWindowExW(
        WS_EX_TOOLWINDOW, hostClass.lpszClassName, L"", WS_POPUP | WS_VISIBLE,
        50, 50, 200, 200, nullptr, nullptr, instance, nullptr);
    Expect(host != nullptr, "band host test window created");
    if (host) {
        window.create(instance, true);
        Expect(window.m_hwnd != nullptr,
               "band-preferred create succeeds with a same-process host");
        using GetWindowBandFn = BOOL (WINAPI*)(HWND, DWORD*);
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        auto getWindowBand = reinterpret_cast<GetWindowBandFn>(
            reinterpret_cast<void*>(user32 ? GetProcAddress(user32, "GetWindowBand") : nullptr));
        if (window.m_bandWindow && getWindowBand) {
            DWORD hostBand = 0;
            DWORD candidateBand = 0;
            Expect(getWindowBand(host, &hostBand) &&
                       getWindowBand(window.m_hwnd, &candidateBand),
                   "host and candidate band can be queried");
            Expect(hostBand == candidateBand,
                   "band candidate is placed in the same band as its host");
        }
        window.destroy();
        Expect(!ClassIsRegistered(instance),
               "band host candidate also unregisters its class");
        DestroyWindow(host);
        UnregisterClassW(hostClass.lpszClassName, instance);
    }

    return failures == 0 ? 0 : 1;
}
