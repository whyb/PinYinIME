// Settings persistence compatibility test for full/double-pinyin modes.
#include <windows.h>

#include <cstdio>
#include <fstream>
#include <string>

#include "../shared/pinyin_settings.h"

namespace {

bool WriteFile(const std::string& path, const char* text) {
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) return false;
    out << text;
    out.flush();
    return out.good();
}

bool RoundTripCompactness(const std::string& path, CandidateCompactness value) {
    PinyinSettings saved;
    saved.compactness = value;
    if (!saved.saveToFile(path)) return false;
    PinyinSettings loaded;
    return loaded.loadFromFile(path) && loaded.compactness == value;
}

bool LoadsMediumCompactness(const std::string& path) {
    PinyinSettings loaded;
    return loaded.loadFromFile(path) && loaded.compactness == CandidateCompactness::Medium;
}

}  // namespace

int main() {
    char tempDir[MAX_PATH] = {};
    if (GetTempPathA(MAX_PATH, tempDir) == 0) {
        std::fprintf(stderr, "FAIL: GetTempPathA\n");
        return 1;
    }

    const std::string oldPath = std::string(tempDir) + "pinyinime_settings_old.ini";
    const std::string newPath = std::string(tempDir) + "pinyinime_settings_new.ini";
    const std::string jsonPath = std::string(tempDir) + "pinyinime_settings_new.json";
    const std::string oldJsonPath = std::string(tempDir) + "pinyinime_settings_old.json";

    int failures = 0;
    PinyinSettings defaultSettings;
    if (kProfessionalDictionaryCount != 49 ||
        defaultSettings.professionalDictionaryMask !=
            kDefaultProfessionalDictionaryMask ||
        !IsProfessionalDictionaryEnabled(defaultSettings.professionalDictionaryMask, 1) ||
        !IsProfessionalDictionaryEnabled(defaultSettings.professionalDictionaryMask, 2) ||
        IsProfessionalDictionaryEnabled(defaultSettings.professionalDictionaryMask, 0)) {
        std::fprintf(stderr, "FAIL: professional dictionary defaults must be game + computer science\n");
        ++failures;
    }
    if (defaultSettings.compactness != CandidateCompactness::Medium) {
        std::fprintf(stderr, "FAIL: default compactness must be medium\n");
        ++failures;
    }
    if (defaultSettings.configVersion != 11 ||
        !defaultSettings.autoPinyinCorrection) {
        std::fprintf(stderr, "FAIL: default auto pinyin correction/config version are incorrect\n");
        ++failures;
    }
    PinyinSettings resetSettings;
    resetSettings.configVersion = 10;
    resetSettings.autoPinyinCorrection = false;
    resetSettings.resetToDefaults();
    if (resetSettings.configVersion != 11 ||
        !resetSettings.autoPinyinCorrection) {
        std::fprintf(stderr, "FAIL: reset auto pinyin correction/config version are incorrect\n");
        ++failures;
    }
    if (!WriteFile(oldPath,
                   "# old config without new keys\n"
                   "configVersion=9\n"
                   "useTraditional=1\n"
                   "candidateCount=7\n"
                   "fuzzyZ_Zh=1\n"
                   "enableBracketPage=0\n")) {
        std::fprintf(stderr, "FAIL: write old config\n");
        return 1;
    }

    PinyinSettings oldSettings;
    oldSettings.configVersion = 10;
    oldSettings.autoPinyinCorrection = false;
    if (!oldSettings.loadFromFile(oldPath)) {
        std::fprintf(stderr, "FAIL: load old config\n");
        ++failures;
    } else {
        if (oldSettings.inputMode != InputMode::FullPinyin) {
            std::fprintf(stderr, "FAIL: old config must default to full pinyin\n");
            ++failures;
        }
        if (oldSettings.doublePinyinScheme != DoublePinyinScheme::Natural) {
            std::fprintf(stderr, "FAIL: old config must default to natural scheme\n");
            ++failures;
        }
        if (oldSettings.fontSize != 18) {
            std::fprintf(stderr, "FAIL: old config must default font size to 18\n");
            ++failures;
        }
        if (oldSettings.mixedChineseEnglishInput) {
            std::fprintf(stderr, "FAIL: old config must default mixed input to off\n");
            ++failures;
        }
        if (oldSettings.fuzzyR_L || oldSettings.fuzzyAn_Ang ||
            oldSettings.fuzzyHuang_Wang || !oldSettings.enablePageUpDown ||
            oldSettings.professionalDictionaryMask !=
                kDefaultProfessionalDictionaryMask) {
            std::fprintf(stderr, "FAIL: new fuzzy/page/professional defaults are incorrect\n");
            ++failures;
        }
        if (oldSettings.conversion != ChineseConversion::OpenCCStandard ||
            oldSettings.candidateCount != 7 ||
            oldSettings.compactness != CandidateCompactness::Medium ||
            !oldSettings.fuzzyZ_Zh || oldSettings.enableBracketPage) {
            std::fprintf(stderr, "FAIL: old settings were not preserved\n");
            ++failures;
        }
        if (!oldSettings.chineseEnglishShiftHotkey ||
            oldSettings.chineseEnglishCtrlHotkey ||
            !oldSettings.enableFullWidthHotkey ||
            !oldSettings.enableTraditionalHotkey ||
            oldSettings.traditionalHotkeyLetter != 'H' ||
            oldSettings.conversionHotkeyTarget != ChineseConversion::OpenCCStandard ||
            !oldSettings.smartCandidateEmoji ||
            !oldSettings.smartCandidateOthers ||
            !oldSettings.enableVMode ||
            !oldSettings.autoPinyinCorrection ||
            oldSettings.configVersion != 11) {
            std::fprintf(stderr, "FAIL: new hotkey defaults are incorrect\n");
            ++failures;
        }
    }

    PinyinSettings saved;
    saved.inputMode = InputMode::DoublePinyin;
    saved.doublePinyinScheme = DoublePinyinScheme::Flypy;
    saved.conversion = ChineseConversion::HongKong;
    saved.candidateCount = 9;
    saved.fuzzyIn_Ing = true;
    saved.fuzzyR_L = true;
    saved.fuzzyAn_Ang = true;
    saved.fuzzyHuang_Wang = true;
    saved.enablePageUpDown = false;
    saved.mixedChineseEnglishInput = true;
    saved.autoPinyinCorrection = false;
    saved.followSystemTheme = true;
    saved.chineseEnglishShiftHotkey = false;
    saved.chineseEnglishCtrlHotkey = true;
    saved.enableFullWidthHotkey = false;
    saved.enableTraditionalHotkey = false;
    saved.traditionalHotkeyLetter = 'K';
    saved.conversionHotkeyTarget = ChineseConversion::Taiwan;
    saved.smartCandidateEmoji = false;
    saved.smartCandidateOthers = false;
    saved.enableVMode = false;
    saved.professionalDictionaryMask =
        (std::uint64_t{1} << 0) | (std::uint64_t{1} << 48);
    if (!saved.saveToFile(newPath)) {
        std::fprintf(stderr, "FAIL: save new config\n");
        ++failures;
    } else {
        PinyinSettings loaded;
        if (!loaded.loadFromFile(newPath)) {
            std::fprintf(stderr, "FAIL: reload new config\n");
            ++failures;
        } else if (loaded.inputMode != InputMode::DoublePinyin ||
                   loaded.doublePinyinScheme != DoublePinyinScheme::Flypy ||
                   loaded.conversion != ChineseConversion::HongKong ||
                   loaded.candidateCount != 9 ||
                   !loaded.fuzzyIn_Ing || !loaded.fuzzyR_L ||
                   !loaded.fuzzyAn_Ang || !loaded.fuzzyHuang_Wang ||
                   loaded.enablePageUpDown || !loaded.followSystemTheme ||
                   loaded.chineseEnglishShiftHotkey || !loaded.chineseEnglishCtrlHotkey ||
                   loaded.enableFullWidthHotkey || loaded.enableTraditionalHotkey ||
                   loaded.traditionalHotkeyLetter != 'K' ||
                   loaded.smartCandidateEmoji || loaded.smartCandidateOthers ||
                   loaded.enableVMode ||
                   loaded.professionalDictionaryMask !=
                       ((std::uint64_t{1} << 0) | (std::uint64_t{1} << 48)) ||
                   loaded.conversionHotkeyTarget != ChineseConversion::Taiwan ||
                   loaded.autoPinyinCorrection) {
            std::fprintf(stderr, "FAIL: new settings round-trip\n");
            ++failures;
        }
        if (GetFileAttributesA((newPath + ".tmp").c_str()) != INVALID_FILE_ATTRIBUTES) {
            std::fprintf(stderr, "FAIL: save left a temporary file\n");
            ++failures;
        }
        if (!loaded.mixedChineseEnglishInput) {
            std::fprintf(stderr, "FAIL: mixed input INI round-trip\n");
            ++failures;
        }
        if (loaded.autoPinyinCorrection) {
            std::fprintf(stderr, "FAIL: auto pinyin correction INI round-trip\n");
            ++failures;
        }
    }

    PinyinSettings jsonSettings;
    jsonSettings.inputMode = InputMode::DoublePinyin;
    jsonSettings.doublePinyinScheme = DoublePinyinScheme::Mspy;
    jsonSettings.conversion = ChineseConversion::TaiwanPhrases;
    jsonSettings.fontName = L"Microsoft YaHei";
    jsonSettings.candidateCount = 8;
    jsonSettings.fuzzyEn_Eng = true;
    jsonSettings.fuzzyR_L = true;
    jsonSettings.fuzzyAn_Ang = true;
    jsonSettings.fuzzyHuang_Wang = true;
    jsonSettings.enablePageUpDown = false;
    jsonSettings.mixedChineseEnglishInput = true;
    jsonSettings.autoPinyinCorrection = false;
    jsonSettings.followSystemTheme = true;
    jsonSettings.chineseEnglishShiftHotkey = false;
    jsonSettings.chineseEnglishCtrlHotkey = true;
    jsonSettings.enableFullWidthHotkey = false;
    jsonSettings.enableTraditionalHotkey = false;
    jsonSettings.traditionalHotkeyLetter = 'K';
    jsonSettings.conversionHotkeyTarget = ChineseConversion::HongKong;
    jsonSettings.smartCandidateEmoji = false;
    jsonSettings.smartCandidateOthers = false;
    jsonSettings.enableVMode = false;
    jsonSettings.professionalDictionaryMask =
        (std::uint64_t{1} << 3) | (std::uint64_t{1} << 47);
    if (!jsonSettings.saveToFile(jsonPath)) {
        std::fprintf(stderr, "FAIL: save JSON config\n");
        ++failures;
    } else {
        PinyinSettings loaded;
        if (!loaded.loadFromFile(jsonPath)) {
            std::fprintf(stderr, "FAIL: reload JSON config\n");
            ++failures;
        } else if (loaded.inputMode != InputMode::DoublePinyin ||
                   loaded.doublePinyinScheme != DoublePinyinScheme::Mspy ||
                   loaded.conversion != ChineseConversion::TaiwanPhrases ||
                   loaded.candidateCount != 8 ||
                   !loaded.fuzzyEn_Eng || !loaded.fuzzyR_L ||
                   !loaded.fuzzyAn_Ang || !loaded.fuzzyHuang_Wang ||
                   loaded.enablePageUpDown ||
                   loaded.fontName != L"Microsoft YaHei" ||
                   !loaded.followSystemTheme ||
                   loaded.chineseEnglishShiftHotkey || !loaded.chineseEnglishCtrlHotkey ||
                   loaded.enableFullWidthHotkey || loaded.enableTraditionalHotkey ||
                   loaded.traditionalHotkeyLetter != 'K' ||
                   loaded.smartCandidateEmoji || loaded.smartCandidateOthers ||
                   loaded.enableVMode ||
                   loaded.professionalDictionaryMask !=
                       ((std::uint64_t{1} << 3) | (std::uint64_t{1} << 47)) ||
                   loaded.conversionHotkeyTarget != ChineseConversion::HongKong ||
                   loaded.autoPinyinCorrection) {
            std::fprintf(stderr, "FAIL: JSON settings round-trip\n");
            ++failures;
        }
        if (!loaded.mixedChineseEnglishInput) {
            std::fprintf(stderr, "FAIL: mixed input JSON round-trip\n");
            ++failures;
        }
        if (loaded.autoPinyinCorrection) {
            std::fprintf(stderr, "FAIL: auto pinyin correction JSON round-trip\n");
            ++failures;
        }
    }

    if (!WriteFile(oldJsonPath,
                   "{\n"
                   "  \"configVersion\": 9,\n"
                   "  \"candidateCount\": 6\n"
                   "}\n")) {
        std::fprintf(stderr, "FAIL: write old JSON config\n");
        ++failures;
    } else {
        PinyinSettings loaded;
        loaded.configVersion = 10;
        loaded.autoPinyinCorrection = false;
        if (!loaded.loadFromFile(oldJsonPath)) {
            std::fprintf(stderr, "FAIL: load old JSON config\n");
            ++failures;
        } else if (loaded.candidateCount != 6 ||
                   loaded.compactness != CandidateCompactness::Medium ||
                   loaded.followSystemTheme ||
                   !loaded.chineseEnglishShiftHotkey || loaded.chineseEnglishCtrlHotkey ||
                   !loaded.enableFullWidthHotkey || !loaded.enableTraditionalHotkey ||
                   loaded.traditionalHotkeyLetter != 'H' ||
                   !loaded.smartCandidateEmoji || !loaded.smartCandidateOthers ||
                   !loaded.enableVMode || !loaded.autoPinyinCorrection ||
                   loaded.configVersion != 11 ||
                   loaded.professionalDictionaryMask !=
                       kDefaultProfessionalDictionaryMask) {
            std::fprintf(stderr, "FAIL: old JSON defaults\n");
            ++failures;
        }
    }

    if (!WriteFile(oldJsonPath, "{\n  \"professionalDictionaryMask\": 0\n}\n")) {
        std::fprintf(stderr, "FAIL: write zero professional mask JSON\n");
        ++failures;
    } else {
        PinyinSettings loaded;
        if (!loaded.loadFromFile(oldJsonPath) ||
            loaded.professionalDictionaryMask != 0) {
            std::fprintf(stderr, "FAIL: explicit empty professional selection must be preserved\n");
            ++failures;
        }
    }

    if (!WriteFile(oldJsonPath,
                   "{\n"
                   "  \"traditionalHotkeyLetter\": 91,\n"
                   "  \"conversionHotkeyTarget\": \"none\"\n"
                   "}\n")) {
        std::fprintf(stderr, "FAIL: write invalid hotkey JSON config\n");
        ++failures;
    } else {
        PinyinSettings loaded;
        if (!loaded.loadFromFile(oldJsonPath)) {
            std::fprintf(stderr, "FAIL: load invalid hotkey JSON config\n");
            ++failures;
        } else if (loaded.traditionalHotkeyLetter != 'H' ||
                   loaded.conversionHotkeyTarget != ChineseConversion::OpenCCStandard) {
            std::fprintf(stderr, "FAIL: invalid hotkey values did not fall back\n");
            ++failures;
        }
    }

    if (!WriteFile(oldPath, "candidateCompactness=high\ncandidateCompactness=invalid\n")) {
        std::fprintf(stderr, "FAIL: write invalid compactness INI\n");
        ++failures;
    } else if (!LoadsMediumCompactness(oldPath)) {
        std::fprintf(stderr, "FAIL: invalid INI compactness did not fall back to medium\n");
        ++failures;
    }
    if (!WriteFile(oldJsonPath,
                   "{\n"
                   "  \"candidateCompactness\": \"high\",\n"
                   "  \"candidateCompactness\": \"invalid\"\n"
                   "}\n")) {
        std::fprintf(stderr, "FAIL: write invalid compactness JSON\n");
        ++failures;
    } else if (!LoadsMediumCompactness(oldJsonPath)) {
        std::fprintf(stderr, "FAIL: invalid JSON compactness did not fall back to medium\n");
        ++failures;
    }

    const CandidateCompactness compactnessLevels[] = {
        CandidateCompactness::Low,
        CandidateCompactness::High,
    };
    for (CandidateCompactness level : compactnessLevels) {
        if (!RoundTripCompactness(newPath, level)) {
            std::fprintf(stderr, "FAIL: INI compactness round-trip\n");
            ++failures;
        }
        if (!RoundTripCompactness(jsonPath, level)) {
            std::fprintf(stderr, "FAIL: JSON compactness round-trip\n");
            ++failures;
        }
    }

    DeleteFileA(oldPath.c_str());
    DeleteFileA(newPath.c_str());
    DeleteFileA(jsonPath.c_str());
    DeleteFileA(oldJsonPath.c_str());

    if (failures != 0) {
        std::fprintf(stderr, "%d settings test(s) failed\n", failures);
        return 1;
    }
    std::printf("All pinyin settings tests passed\n");
    return 0;
}
