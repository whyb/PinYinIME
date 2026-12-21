#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>

namespace DpiHelper {

using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
using GetDpiForSystemFn = UINT(WINAPI*)();
using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
using SetThreadDpiAwarenessContextFn =
    DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
using GetThreadDpiAwarenessContextFn = DPI_AWARENESS_CONTEXT(WINAPI*)();

inline void EnablePerMonitorV2() {
    static bool initialized = false;
    if (initialized) return;
    initialized = true;

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto setContext = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (setContext && setContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            return;
        }
    }

    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        using SetProcessDpiAwarenessFn = HRESULT(WINAPI*)(int);
        auto setAwareness = reinterpret_cast<SetProcessDpiAwarenessFn>(
            GetProcAddress(shcore, "SetProcessDpiAwareness"));
        if (setAwareness) setAwareness(2); // PROCESS_PER_MONITOR_DPI_AWARE
        FreeLibrary(shcore);
        return;
    }
    SetProcessDPIAware();
}

inline UINT GetDpiForWindowCompat(HWND hwnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto getDpi = reinterpret_cast<GetDpiForWindowFn>(
            GetProcAddress(user32, "GetDpiForWindow"));
        if (getDpi && hwnd) {
            UINT dpi = getDpi(hwnd);
            if (dpi) return dpi;
        }
    }
    HDC dc = GetDC(hwnd);
    UINT dpi = dc ? static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSY)) : 96;
    if (dc) ReleaseDC(hwnd, dc);
    return dpi ? dpi : 96;
}

inline DPI_AWARENESS_CONTEXT SetThreadDpiAwarenessContextCompat(
    DPI_AWARENESS_CONTEXT context) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return nullptr;
    auto setContext = reinterpret_cast<SetThreadDpiAwarenessContextFn>(
        GetProcAddress(user32, "SetThreadDpiAwarenessContext"));
    return setContext ? setContext(context) : nullptr;
}

inline UINT GetDpiForPoint(POINT pt) {
    HMONITOR monitor = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        auto getDpi = reinterpret_cast<GetDpiForMonitorFn>(
            GetProcAddress(shcore, "GetDpiForMonitor"));
        UINT dpiX = 96, dpiY = 96;
        if (getDpi) {
            // GetDpiForMonitor is documented as not DPI aware and varies with
            // the caller's awareness. Query it under per-monitor-v2 so an
            // injected TSF DLL gets the target monitor's real DPI even when
            // the host process is DPI-unaware.
            DPI_AWARENESS_CONTEXT previous =
                SetThreadDpiAwarenessContextCompat(
                    DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            const HRESULT hr = getDpi(monitor, 0, &dpiX, &dpiY);
            if (previous) SetThreadDpiAwarenessContextCompat(previous);
            if (SUCCEEDED(hr) && dpiY) {
                FreeLibrary(shcore);
                return dpiY;
            }
        }
        FreeLibrary(shcore);
    }
    HDC dc = GetDC(nullptr);
    UINT dpi = dc ? static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSY)) : 96;
    if (dc) ReleaseDC(nullptr, dc);
    return dpi ? dpi : 96;
}

inline UINT GetSystemDpiCompat() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto getDpi = reinterpret_cast<GetDpiForSystemFn>(
            GetProcAddress(user32, "GetDpiForSystem"));
        if (getDpi) {
            UINT dpi = getDpi();
            if (dpi) return dpi;
        }
    }
    return GetDpiForPoint(POINT{0, 0});
}

inline int Scale(int px, UINT dpi) {
    return MulDiv(px, static_cast<int>(dpi), 96);
}

inline float ScaleF(float px, UINT dpi) {
    return px * static_cast<float>(dpi) / 96.0f;
}

inline RECT ScaleRect(const RECT& rc, UINT dpi) {
    return RECT{Scale(rc.left, dpi), Scale(rc.top, dpi),
                Scale(rc.right, dpi), Scale(rc.bottom, dpi)};
}

} // namespace DpiHelper
