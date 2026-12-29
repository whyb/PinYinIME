#pragma once
#include <windows.h>

inline bool RegisterModuleWindowClass(
    HINSTANCE instance,
    const wchar_t* className,
    WNDPROC wndProc,
    UINT style = 0,
    HCURSOR cursor = nullptr,
    HBRUSH background = nullptr,
    ATOM* atomOut = nullptr) {
    if (atomOut) *atomOut = 0;
    if (!instance || !className || !wndProc) return false;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = style;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = instance;
    wc.hCursor = cursor;
    wc.hbrBackground = background;
    wc.lpszClassName = className;
    const ATOM atom = RegisterClassExW(&wc);
    if (atom != 0) {
        if (atomOut) *atomOut = atom;
        return true;
    }
    if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    WNDCLASSEXW existing{};
    existing.cbSize = sizeof(existing);
    // Multiple TSF activations in one process can share a class registered by
    // this loaded module. Never reuse an unknown or stale class atom whose
    // WndProc may point into an earlier DLL mapping.
    return GetClassInfoExW(instance, className, &existing) &&
           existing.lpfnWndProc == wndProc;
}

inline bool UnregisterModuleWindowClass(HINSTANCE instance, const wchar_t* className) {
    if (!instance || !className) return false;
    return UnregisterClassW(className, instance) != FALSE;
}
