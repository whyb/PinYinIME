// exe/settings_window.h - self-drawn, per-monitor DPI aware settings window.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <functional>
#include <string>
#include "../shared/pinyin_settings.h"

// External integration points. Registration/unregistration remain owned by the
// installer and uninstaller; the settings window only edits user preferences.
struct SettingsWindowCallbacks {
    std::function<bool(const ImeSettings&)> persistSettings;
    std::function<void(const ImeSettings&)> settingsChanged;
    std::function<void(HWND)> openUserDictionary;
};

class SettingsWindow {
public:
    static void show(HINSTANCE instance,
                     HWND parent,
                     SettingsWindowCallbacks callbacks = {},
                     bool isolatedPreview = false);
    static bool activateExisting();
    static void refreshExisting();

    // Custom notification: a host may post this to refresh the active preview
    // after changing configuration outside the settings dialog.
    static constexpr UINT kRefreshPreviewMessage = WM_APP + 0x451;

private:
    struct Impl;
};
