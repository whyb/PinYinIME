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

    return failures == 0 ? 0 : 1;
}
