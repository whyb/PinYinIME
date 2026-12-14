// Shared theme resolver regression test.
#include <windows.h>

#include <cstdio>

#include "../shared/theme_utils.h"

namespace {

int failures = 0;

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

} // namespace

int main() {
    PinyinSettings lightFirst;
    pinyin_theme::ApplyFirstInstallAppearance(lightFirst, false);
    Expect(lightFirst.followSystemTheme, "light first install follows system");
    Expect(lightFirst.bgColor == PinyinSettings::skins[8].bg,
           "light first install uses light green preset");

    const auto lightResolved =
        pinyin_theme::ResolveCandidatePalette(lightFirst, false);
    Expect(!lightResolved.IsDark(), "follow-system resolves light palette");
    const auto darkResolved =
        pinyin_theme::ResolveCandidatePalette(lightFirst, true);
    Expect(darkResolved.IsDark(), "follow-system resolves dark palette on dark system");
    Expect(darkResolved.background != lightResolved.background,
           "follow-system changes candidate background");

    const auto lightUi = pinyin_theme::DeriveUiPalette(lightResolved);
    const auto darkUi = pinyin_theme::DeriveUiPalette(darkResolved);
    Expect(!pinyin_ui::IsDarkColor(lightUi.window), "light candidate yields light settings UI");
    Expect(pinyin_ui::IsDarkColor(darkUi.window), "dark candidate yields dark settings UI");
    Expect(darkUi.text != lightUi.text && darkUi.card != lightUi.card,
           "dark UI derives text and card colors from candidate palette");

    PinyinSettings darkFirst;
    pinyin_theme::ApplyFirstInstallAppearance(darkFirst, true);
    Expect(!darkFirst.followSystemTheme, "dark first install keeps explicit dark theme");
    Expect(darkFirst.bgColor == PinyinSettings::skins[3].bg,
           "dark first install uses dark green preset");

    PinyinSettings custom;
    custom.followSystemTheme = false;
    custom.bgColor = RGB(24, 26, 30);
    custom.borderColor = RGB(70, 74, 82);
    custom.textColor = RGB(230, 232, 235);
    custom.indexColor = RGB(180, 184, 190);
    custom.inputColor = RGB(76, 150, 240);
    const auto customUi = pinyin_theme::ResolveUiPalette(custom, false);
    Expect(customUi.accent == custom.inputColor,
           "candidate input color becomes UI accent");
    Expect(customUi.window == custom.bgColor,
           "candidate background becomes UI window background");
    Expect(pinyin_ui::IsDarkColor(customUi.control),
           "custom dark candidate produces dark controls");

    for (int i = 0; i < PinyinSettings::SKIN_COUNT; ++i) {
        PinyinSettings skinSettings;
        skinSettings.applySkin(i);
        const auto skinUi = pinyin_theme::ResolveUiPalette(skinSettings, false);
        Expect(skinUi.window == skinSettings.bgColor,
               "every skin background drives the desktop UI background");
        Expect(skinUi.accent == skinSettings.inputColor,
               "every skin input color drives the desktop UI accent");
        Expect(skinUi.text == skinSettings.textColor,
               "every skin text color drives the desktop UI text");
    }

    return failures == 0 ? 0 : 1;
}
