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

bool IsHighSpeedDefault(const PinyinSettings& settings) {
    return settings.highSpeedDegradationEnabled &&
           settings.highSpeedLengthThreshold == 8 &&
           settings.highSpeedWindowSize == 5 &&
           settings.highSpeedInputDecisionCount == 3 &&
           settings.highSpeedBackspaceDecisionCount == 4 &&
           settings.highSpeedFrequencyThresholdMs == 60 &&
           settings.highSpeedBackspaceFrequencyThresholdMs == 60 &&
           settings.highSpeedInputResumeDelayMs == 100 &&
           settings.highSpeedBackspaceResumeDelayMs == 140;
}

void SetHighSpeedNonDefaults(PinyinSettings& settings) {
    settings.highSpeedDegradationEnabled = false;
    settings.highSpeedLengthThreshold = 10;
    settings.highSpeedWindowSize = 6;
    settings.highSpeedInputDecisionCount = 4;
    settings.highSpeedBackspaceDecisionCount = 5;
    settings.highSpeedFrequencyThresholdMs = 75;
    settings.highSpeedBackspaceFrequencyThresholdMs = 65;
    settings.highSpeedInputResumeDelayMs = 120;
    settings.highSpeedBackspaceResumeDelayMs = 150;
}

bool IsHighSpeedNonDefault(const PinyinSettings& settings) {
    return !settings.highSpeedDegradationEnabled &&
           settings.highSpeedLengthThreshold == 10 &&
           settings.highSpeedWindowSize == 6 &&
           settings.highSpeedInputDecisionCount == 4 &&
           settings.highSpeedBackspaceDecisionCount == 5 &&
           settings.highSpeedFrequencyThresholdMs == 75 &&
           settings.highSpeedBackspaceFrequencyThresholdMs == 65 &&
           settings.highSpeedInputResumeDelayMs == 120 &&
           settings.highSpeedBackspaceResumeDelayMs == 150;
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
    if (!WriteFile(oldPath,
                   "# old config without new keys\n"
                   "useTraditional=1\n"
                   "candidateCount=7\n"
                   "fuzzyZ_Zh=1\n"
                   "enableBracketPage=0\n")) {
        std::fprintf(stderr, "FAIL: write old config\n");
        return 1;
    }

    PinyinSettings oldSettings;
    SetHighSpeedNonDefaults(oldSettings);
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
            oldSettings.fuzzyHuang_Wang || !oldSettings.enablePageUpDown) {
            std::fprintf(stderr, "FAIL: new fuzzy/page defaults are incorrect\n");
            ++failures;
        }
        if (oldSettings.conversion != ChineseConversion::OpenCCStandard ||
            oldSettings.candidateCount != 7 ||
            !oldSettings.fuzzyZ_Zh || oldSettings.enableBracketPage) {
            std::fprintf(stderr, "FAIL: old settings were not preserved\n");
            ++failures;
        }
        if (!IsHighSpeedDefault(oldSettings)) {
            std::fprintf(stderr, "FAIL: missing high-speed settings must use defaults\n");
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
    SetHighSpeedNonDefaults(saved);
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
                   loaded.enablePageUpDown) {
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
        if (!IsHighSpeedNonDefault(loaded)) {
            std::fprintf(stderr, "FAIL: high-speed settings INI round-trip\n");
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
    SetHighSpeedNonDefaults(jsonSettings);
    if (!jsonSettings.saveToFile(jsonPath)) {
        std::fprintf(stderr, "FAIL: save JSON config\n");
        ++failures;
    } else {
        std::ifstream jsonTextStream(jsonPath);
        const std::string jsonText((std::istreambuf_iterator<char>(jsonTextStream)),
                                   std::istreambuf_iterator<char>());
        if (jsonText.find("\"highSpeedBackspaceFrequencyThresholdMs\": 65") ==
            std::string::npos) {
            std::fprintf(stderr, "FAIL: JSON is missing backspace threshold\n");
            ++failures;
        }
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
                   loaded.fontName != L"Microsoft YaHei") {
            std::fprintf(stderr, "FAIL: JSON settings round-trip\n");
            ++failures;
        }
        if (!loaded.mixedChineseEnglishInput) {
            std::fprintf(stderr, "FAIL: mixed input JSON round-trip\n");
            ++failures;
        }
        if (!IsHighSpeedNonDefault(loaded)) {
            std::fprintf(stderr, "FAIL: high-speed settings JSON round-trip\n");
            ++failures;
        }
    }

    if (!WriteFile(oldJsonPath,
                   "{\n"
                   "  \"candidateCount\": 6\n"
                   "}\n")) {
        std::fprintf(stderr, "FAIL: write old JSON config\n");
        ++failures;
    } else {
        PinyinSettings loaded;
        SetHighSpeedNonDefaults(loaded);
        if (!loaded.loadFromFile(oldJsonPath)) {
            std::fprintf(stderr, "FAIL: load old JSON config\n");
            ++failures;
        } else if (loaded.candidateCount != 6 || !IsHighSpeedDefault(loaded)) {
            std::fprintf(stderr, "FAIL: old JSON high-speed defaults\n");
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
