#pragma once
// shared/system_theme.h - Windows personalization helpers shared by every UI.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace pinyin_theme {

inline bool ReadPersonalizeDword(const wchar_t* name, DWORD& value) {
    DWORD size = sizeof(value);
    return RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS;
}

// App theme follows Windows "Choose your default app mode".
inline bool SystemUsesDarkTheme() {
    DWORD light = 1;
    if (ReadPersonalizeDword(L"AppsUseLightTheme", light)) return light == 0;
    if (ReadPersonalizeDword(L"SystemUsesLightTheme", light)) return light == 0;
    return false;
}

// Taskbar/input-indicator fallback follows "Choose your default Windows mode".
inline bool TaskbarUsesDarkTheme() {
    DWORD light = 1;
    if (ReadPersonalizeDword(L"SystemUsesLightTheme", light)) return light == 0;
    return SystemUsesDarkTheme();
}

} // namespace pinyin_theme
