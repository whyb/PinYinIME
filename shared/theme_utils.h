#pragma once
// shared/theme_utils.h - candidate colors and derived desktop UI palettes.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include "pinyin_settings.h"
#include "system_theme.h"
#include "ui_utils.h"

namespace pinyin_theme {

struct CandidatePalette {
    COLORREF background = RGB(0xF0, 0xF5, 0xF0);
    COLORREF border = RGB(0x96, 0xC6, 0x96);
    COLORREF text = RGB(0x28, 0x3D, 0x28);
    COLORREF index = RGB(0x3C, 0x81, 0x3C);
    COLORREF accent = RGB(0x32, 0x64, 0x32);

    bool IsDark() const { return pinyin_ui::IsDarkColor(background); }
};

struct UiPalette {
    COLORREF window = RGB(244, 247, 243);
    COLORREF title = RGB(251, 252, 250);
    COLORREF sidebar = RGB(247, 250, 246);
    COLORREF card = RGB(255, 255, 255);
    COLORREF group = RGB(249, 251, 248);
    COLORREF control = RGB(255, 255, 255);
    COLORREF controlHover = RGB(247, 251, 247);
    COLORREF disabled = RGB(235, 240, 234);
    COLORREF border = RGB(224, 232, 223);
    COLORREF borderStrong = RGB(207, 220, 206);
    COLORREF text = RGB(35, 52, 39);
    COLORREF muted = RGB(104, 120, 106);
    COLORREF accent = RGB(45, 105, 67);
    COLORREF accentHover = RGB(36, 91, 57);
    COLORREF accentSoft = RGB(228, 241, 231);
    COLORREF onAccent = RGB(255, 255, 255);
    COLORREF danger = RGB(177, 57, 57);
    COLORREF dangerSoft = RGB(253, 237, 237);
    COLORREF success = RGB(47, 132, 78);
    COLORREF checkerA = RGB(247, 249, 246);
    COLORREF checkerB = RGB(237, 241, 235);
};

inline CandidatePalette CandidateFromSettings(const PinyinSettings& settings) {
    CandidatePalette colors;
    colors.background = settings.bgColor;
    colors.border = settings.borderColor;
    colors.text = settings.textColor;
    colors.index = settings.indexColor;
    colors.accent = settings.inputColor;
    return colors;
}

inline CandidatePalette MakeDarkCandidatePalette(const CandidatePalette& base) {
    CandidatePalette dark;
    dark.background = pinyin_ui::MixColor(base.background, RGB(7, 11, 7), 88);
    dark.border = pinyin_ui::MixColor(base.border, RGB(10, 15, 10), 76);
    dark.text = pinyin_ui::MixColor(base.text, RGB(245, 249, 245), 78);
    dark.index = pinyin_ui::MixColor(base.index, RGB(230, 238, 230), 52);
    dark.accent = pinyin_ui::MixColor(base.accent, RGB(225, 238, 225), 25);
    return dark;
}

inline CandidatePalette MakeLightCandidatePalette(const CandidatePalette& base) {
    CandidatePalette light;
    light.background = pinyin_ui::MixColor(base.background, RGB(255, 255, 255), 88);
    light.border = pinyin_ui::MixColor(base.border, RGB(255, 255, 255), 58);
    light.text = pinyin_ui::MixColor(base.text, RGB(22, 31, 23), 80);
    light.index = pinyin_ui::MixColor(base.index, RGB(28, 48, 31), 46);
    light.accent = pinyin_ui::MixColor(base.accent, RGB(28, 44, 30), 38);
    return light;
}

inline CandidatePalette ResolveCandidatePalette(const PinyinSettings& settings,
                                                bool systemDark) {
    CandidatePalette base = CandidateFromSettings(settings);
    if (!settings.followSystemTheme) return base;
    if (systemDark && !base.IsDark()) return MakeDarkCandidatePalette(base);
    if (!systemDark && base.IsDark()) return MakeLightCandidatePalette(base);
    return base;
}

inline CandidatePalette ResolveCandidatePalette(const PinyinSettings& settings) {
    return ResolveCandidatePalette(settings, SystemUsesDarkTheme());
}

inline UiPalette DeriveUiPalette(const CandidatePalette& candidate) {
    const bool dark = candidate.IsDark();
    const COLORREF white = RGB(255, 255, 255);
    const COLORREF black = RGB(0, 0, 0);

    UiPalette ui;
    ui.window = candidate.background;
    ui.title = pinyin_ui::MixColor(candidate.background, white, dark ? 5 : 58);
    ui.sidebar = pinyin_ui::MixColor(candidate.background, white, dark ? 3 : 38);
    ui.card = pinyin_ui::MixColor(candidate.background, white, dark ? 9 : 72);
    ui.group = pinyin_ui::MixColor(candidate.background, white, dark ? 5 : 48);
    ui.control = pinyin_ui::MixColor(candidate.background, white, dark ? 11 : 78);
    ui.controlHover = pinyin_ui::MixColor(ui.control, candidate.accent, dark ? 13 : 5);
    ui.disabled = pinyin_ui::MixColor(candidate.background, candidate.text, 7);
    ui.border = pinyin_ui::MixColor(candidate.background, candidate.border, dark ? 62 : 24);
    ui.borderStrong = pinyin_ui::MixColor(
        candidate.background, candidate.border, dark ? 82 : 42);
    ui.text = candidate.text;
    ui.muted = pinyin_ui::MixColor(candidate.text, candidate.background, dark ? 48 : 58);
    ui.accent = candidate.accent;
    ui.accentHover = pinyin_ui::MixColor(candidate.accent, dark ? white : black, 12);
    ui.accentSoft = pinyin_ui::MixColor(candidate.background, candidate.accent, dark ? 20 : 11);
    ui.onAccent = pinyin_ui::ContrastTextColor(candidate.accent);
    ui.danger = dark ? RGB(232, 105, 105) : RGB(177, 57, 57);
    ui.dangerSoft = pinyin_ui::MixColor(candidate.background, ui.danger, dark ? 22 : 10);
    ui.success = dark ? RGB(94, 196, 126) : RGB(47, 132, 78);
    ui.checkerA = pinyin_ui::MixColor(candidate.background, white, dark ? 6 : 45);
    ui.checkerB = pinyin_ui::MixColor(candidate.background, white, dark ? 3 : 30);
    return ui;
}

inline UiPalette ResolveUiPalette(const PinyinSettings& settings, bool systemDark) {
    return DeriveUiPalette(ResolveCandidatePalette(settings, systemDark));
}

inline UiPalette ResolveUiPalette(const PinyinSettings& settings) {
    return DeriveUiPalette(ResolveCandidatePalette(settings));
}

inline PinyinSettings ResolveCandidateSettings(const PinyinSettings& settings,
                                               bool systemDark) {
    PinyinSettings resolved = settings;
    const CandidatePalette colors = ResolveCandidatePalette(settings, systemDark);
    resolved.bgColor = colors.background;
    resolved.borderColor = colors.border;
    resolved.textColor = colors.text;
    resolved.indexColor = colors.index;
    resolved.inputColor = colors.accent;
    return resolved;
}

inline PinyinSettings ResolveCandidateSettings(const PinyinSettings& settings) {
    return ResolveCandidateSettings(settings, SystemUsesDarkTheme());
}

inline void ApplyFirstInstallAppearance(PinyinSettings& settings, bool systemDark) {
    if (systemDark) {
        settings.followSystemTheme = false;
        settings.applySkin(3); // dark green preset
    } else {
        settings.followSystemTheme = true;
        settings.applySkin(8); // light green preset, then follow Windows mode
    }
}

inline void ApplyFirstInstallAppearance(PinyinSettings& settings) {
    ApplyFirstInstallAppearance(settings, SystemUsesDarkTheme());
}

} // namespace pinyin_theme