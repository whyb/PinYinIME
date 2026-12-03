// exe/settings_window.h - self-drawn, per-monitor DPI aware settings window.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <functional>
#include <string>
#include "../shared/pinyin_settings.h"

// External integration points. The defaults persist ProgramData settings.json and open
// the existing TSF register/unregister workflows, so main.cpp can keep using
// SettingsWindow::show(hInst, parent) unchanged.
struct SettingsWindowCallbacks {
    std::function<bool(const ImeSettings&)> persistSettings;
    std::function<void(const ImeSettings&)> settingsChanged;
    std::function<void(HWND)> openUserDictionary;
    std::function<void(HWND)> registerTsf;
    std::function<void(HWND)> unregisterTsf;
};

class SettingsWindow {
public:
    static void show(HINSTANCE instance,
                     HWND parent,
                     SettingsWindowCallbacks callbacks = {});

    // Custom notification: a host may post this to refresh the active preview
    // after changing configuration outside the settings dialog.
    static constexpr UINT kRefreshPreviewMessage = WM_APP + 0x451;

private:
    struct Impl;
};
