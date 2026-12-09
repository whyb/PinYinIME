// shared/pinyin_settings.h — PinyinSettings 数据结构
// DLL 和 EXE 共享 — 纯数据 + 文件序列化, 无 UI 依赖
#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <fstream>
#include <sstream>
#include <algorithm>
#include "double_pinyin.h"
#include "utf_utils.h"

enum class ChineseConversion : int {
    None = 0,
    OpenCCStandard = 1,
    Taiwan = 2,
    HongKong = 3,
    TaiwanPhrases = 4,
};

inline const char* chineseConversionToConfig(ChineseConversion value) {
    switch (value) {
    case ChineseConversion::OpenCCStandard: return "opencc_standard";
    case ChineseConversion::Taiwan: return "taiwan";
    case ChineseConversion::HongKong: return "hong_kong";
    case ChineseConversion::TaiwanPhrases: return "taiwan_phrases";
    default: return "none";
    }
}

inline ChineseConversion chineseConversionFromConfig(const std::string& value) {
    if (value == "1" || value == "opencc_standard") return ChineseConversion::OpenCCStandard;
    if (value == "2" || value == "taiwan") return ChineseConversion::Taiwan;
    if (value == "3" || value == "hong_kong" || value == "hongkong") return ChineseConversion::HongKong;
    if (value == "4" || value == "taiwan_phrases" || value == "taiwan_phrases_common") return ChineseConversion::TaiwanPhrases;
    return ChineseConversion::None;
}

// ==================== 设置数据结构 ====================
struct PinyinSettings {
    // === 输入方式 ===
    int configVersion = 5;
    InputMode inputMode = InputMode::FullPinyin;
    DoublePinyinScheme doublePinyinScheme = DoublePinyinScheme::Natural;

    // === 语言 ===
    ChineseConversion conversion = ChineseConversion::None;
    bool mixedChineseEnglishInput = false;

    // === 高速连续输入/删除降级 ===
    // 仅当 composition 长度达到底线且最近同类事件间隔中位数低于阈值时，
    // 临时跳过完整词库查询/转换/重排；停顿后自动恢复完整候选流程。
    bool highSpeedDegradationEnabled = true;
    int highSpeedLengthThreshold = 8;
    int highSpeedWindowSize = 5;
    int highSpeedInputDecisionCount = 3;
    int highSpeedBackspaceDecisionCount = 4;
    int highSpeedFrequencyThresholdMs = 60;
    int highSpeedBackspaceFrequencyThresholdMs = 60;
    int highSpeedInputResumeDelayMs = 100;
    int highSpeedBackspaceResumeDelayMs = 140;

    // === 外观 (默认 亮色 墨绿主题) ===
    COLORREF bgColor     = RGB(0xF0, 0xF5, 0xF0);  // 淡绿背景
    COLORREF borderColor = RGB(0x96, 0xC6, 0x96);  // 中绿边框
    COLORREF textColor   = RGB(0x28, 0x3D, 0x28);  // 深绿文字
    COLORREF indexColor  = RGB(0x3C, 0x81, 0x3C);  // 墨绿序号
    COLORREF inputColor  = RGB(0x32, 0x64, 0x32);  // 墨绿输入
    std::wstring fontName = L"Microsoft YaHei"; // 字体名称
    int fontSize         = 18;   // 字体高度 (负值=像素)
    int candidateCount   = 5;    // 候选词数量 5-9
    bool verticalLayout  = false; // 候选框竖排

    // === 模糊音 ===
    bool fuzzyZ_Zh  = false;
    bool fuzzyC_Ch  = false;
    bool fuzzyS_Sh  = false;
    bool fuzzyN_L   = false;
    bool fuzzyF_H   = false;
    bool fuzzyR_L   = false;
    bool fuzzyAn_Ang = false;
    bool fuzzyEn_Eng = false;
    bool fuzzyIn_Ing = false;
    bool fuzzyHuang_Wang = false;

    // === 智能功能 ===
    bool chinesePunctuation = true;

    // === 候选翻页 ===
    bool enablePageUpDown = true;        // 启用 PgUp/PgDn 翻页
    bool enableMinusEqualsPage = true;   // 启用 -/= 翻页
    bool enableCommaPeriodPage = true;   // 启用 ,/. (</>)翻页
    bool enableTabPage = true;           // 启用 Tab/Shift+Tab 翻页
    bool enableBracketPage = true;       // 启用 [/] 翻页
    // === 候选窗显示 ===
    bool showSettingsGear = true;        // 显示设置齿轮 ⚙
    bool roundedCorner = true;           // 候选框圆角

    // === 快捷键 ===
    DWORD toggleHotkey = VK_SHIFT;       // 中/英文切换键
    DWORD toggleModifier = 0;            // 修饰键: 0=无, VK_MENU=Alt, VK_CONTROL=Ctrl


    // 预设皮肤
    static const struct Skin {
        const wchar_t* name;
        COLORREF bg, border, text, index, input;
    } skins[];

    static const int SKIN_COUNT = 9;

    void applySkin(int idx) {
        if (idx < 0 || idx >= SKIN_COUNT) return;
        bgColor     = skins[idx].bg;
        borderColor = skins[idx].border;
        textColor   = skins[idx].text;
        indexColor  = skins[idx].index;
        inputColor  = skins[idx].input;
    }

    bool loadIniFile(const std::string& path) {
        // New fields must fall back safely when a file, key, or value is
        // missing. Other existing settings keep their prior in-memory values
        // when a key is absent.
        configVersion = 5;
        inputMode = InputMode::FullPinyin;
        doublePinyinScheme = DoublePinyinScheme::Natural;
        conversion = ChineseConversion::None;
        mixedChineseEnglishInput = false;

        // New high-speed degradation fields fall back to their struct defaults
        // when an older settings file omits them.
        highSpeedDegradationEnabled = true;
        highSpeedLengthThreshold = 8;
        highSpeedWindowSize = 5;
        highSpeedInputDecisionCount = 3;
        highSpeedBackspaceDecisionCount = 4;
        highSpeedFrequencyThresholdMs = 60;
        highSpeedBackspaceFrequencyThresholdMs = 60;
        highSpeedInputResumeDelayMs = 100;
        highSpeedBackspaceResumeDelayMs = 140;

        std::ifstream fin(path);
        if (!fin.is_open()) return false;

        // Safe numeric parsers — corrupt config values must not crash the DLL
        auto safeStoul = [](const std::string& s, unsigned long def = 0) -> unsigned long {
            try { return std::stoul(s); } catch (...) { return def; }
        };
        auto safeStoi = [](const std::string& s, int def = 0) -> int {
            try { return std::stoi(s); } catch (...) { return def; }
        };

        std::string line;
        while (std::getline(fin, line)) {
            if (line.empty() || line[0] == '#') continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = line.substr(0, eq);
            std::string val = line.substr(eq + 1);
            key.erase(0, key.find_first_not_of(" \t"));
            key.erase(key.find_last_not_of(" \t") + 1);
            val.erase(0, val.find_first_not_of(" \t"));
            val.erase(val.find_last_not_of(" \t") + 1);

            if (key == "configVersion") configVersion = safeStoi(val, 5);
            else if (key == "inputMode") inputMode = inputModeFromConfig(val);
            else if (key == "doublePinyinScheme") doublePinyinScheme = doublePinyinSchemeFromConfig(val);
            else if (key == "conversion") conversion = chineseConversionFromConfig(val);
            else if (key == "useTraditional") conversion = val == "1" ? ChineseConversion::OpenCCStandard : ChineseConversion::None;
            else if (key == "mixedChineseEnglishInput") mixedChineseEnglishInput = (val == "1" || val == "true");
            else if (key == "highSpeedDegradationEnabled") highSpeedDegradationEnabled = boolOrDefault(val, true);
            else if (key == "highSpeedLengthThreshold") highSpeedLengthThreshold = safeStoi(val, 8);
            else if (key == "highSpeedWindowSize") highSpeedWindowSize = safeStoi(val, 5);
            else if (key == "highSpeedInputDecisionCount") highSpeedInputDecisionCount = safeStoi(val, 3);
            else if (key == "highSpeedBackspaceDecisionCount") highSpeedBackspaceDecisionCount = safeStoi(val, 4);
            else if (key == "highSpeedFrequencyThresholdMs") highSpeedFrequencyThresholdMs = safeStoi(val, 60);
            else if (key == "highSpeedBackspaceFrequencyThresholdMs") highSpeedBackspaceFrequencyThresholdMs = safeStoi(val, 60);
            else if (key == "highSpeedInputResumeDelayMs") highSpeedInputResumeDelayMs = safeStoi(val, 100);
            else if (key == "highSpeedBackspaceResumeDelayMs") highSpeedBackspaceResumeDelayMs = safeStoi(val, 140);
            else if (key == "bgColor") bgColor = (COLORREF)safeStoul(val, RGB(0xF0,0xF5,0xF0));
            else if (key == "borderColor") borderColor = (COLORREF)safeStoul(val, RGB(0x96,0xC6,0x96));
            else if (key == "textColor") textColor = (COLORREF)safeStoul(val, RGB(0x28,0x3D,0x28));
            else if (key == "indexColor") indexColor = (COLORREF)safeStoul(val, RGB(0x3C,0x81,0x3C));
            else if (key == "inputColor") inputColor = (COLORREF)safeStoul(val, RGB(0x32,0x64,0x32));
            else if (key == "fontName") fontName = utf8ToWide(val);
            else if (key == "fontSize") fontSize = safeStoi(val, 18);
            else if (key == "candidateCount") candidateCount = safeStoi(val, 5);
            else if (key == "verticalLayout") verticalLayout = (val == "1");
            else if (key == "fuzzyZ_Zh") fuzzyZ_Zh = (val == "1");
            else if (key == "fuzzyC_Ch") fuzzyC_Ch = (val == "1");
            else if (key == "fuzzyS_Sh") fuzzyS_Sh = (val == "1");
            else if (key == "fuzzyN_L") fuzzyN_L = (val == "1");
            else if (key == "fuzzyF_H") fuzzyF_H = (val == "1");
            else if (key == "fuzzyR_L") fuzzyR_L = (val == "1");
            else if (key == "fuzzyAn_Ang") fuzzyAn_Ang = (val == "1");
            else if (key == "fuzzyEn_Eng") fuzzyEn_Eng = (val == "1");
            else if (key == "fuzzyIn_Ing") fuzzyIn_Ing = (val == "1");
            else if (key == "fuzzyHuang_Wang") fuzzyHuang_Wang = (val == "1");
            else if (key == "chinesePunctuation") chinesePunctuation = (val == "1");
            else if (key == "enablePageUpDown") enablePageUpDown = (val == "1");
            else if (key == "enableMinusEqualsPage") enableMinusEqualsPage = (val == "1");
            else if (key == "enableCommaPeriodPage") enableCommaPeriodPage = (val == "1");
            else if (key == "enableTabPage") enableTabPage = (val == "1");
            else if (key == "enableBracketPage") enableBracketPage = (val == "1");
            else if (key == "showSettingsGear") showSettingsGear = (val == "1");
            else if (key == "roundedCorner") roundedCorner = (val == "1");
            else if (key == "toggleHotkey") toggleHotkey = (DWORD)safeStoul(val, VK_SHIFT);
            else if (key == "toggleModifier") toggleModifier = (DWORD)safeStoul(val, 0);
        }
        return true;
    }

    bool saveIniFile(const std::string& path) const {
        const std::string tempPath = path + "." +
            std::to_string(GetCurrentProcessId()) + "." +
            std::to_string(GetCurrentThreadId()) + ".tmp";
        bool writeOk = false;
        {
            std::ofstream fout(tempPath, std::ios::trunc);
            if (!fout.is_open()) return false;
            fout << "# PinyinIME Settings\n";
            fout << "configVersion=" << configVersion << "\n";
            fout << "inputMode=" << inputModeToConfig(inputMode) << "\n";
            fout << "doublePinyinScheme=" << doublePinyinSchemeToConfig(doublePinyinScheme) << "\n";
            fout << "conversion=" << chineseConversionToConfig(conversion) << "\n";
            fout << "mixedChineseEnglishInput=" << (mixedChineseEnglishInput ? 1 : 0) << "\n";
            fout << "highSpeedDegradationEnabled=" << (highSpeedDegradationEnabled ? 1 : 0) << "\n";
            fout << "highSpeedLengthThreshold=" << highSpeedLengthThreshold << "\n";
            fout << "highSpeedWindowSize=" << highSpeedWindowSize << "\n";
            fout << "highSpeedInputDecisionCount=" << highSpeedInputDecisionCount << "\n";
            fout << "highSpeedBackspaceDecisionCount=" << highSpeedBackspaceDecisionCount << "\n";
            fout << "highSpeedFrequencyThresholdMs=" << highSpeedFrequencyThresholdMs << "\n";
            fout << "highSpeedBackspaceFrequencyThresholdMs=" << highSpeedBackspaceFrequencyThresholdMs << "\n";
            fout << "highSpeedInputResumeDelayMs=" << highSpeedInputResumeDelayMs << "\n";
            fout << "highSpeedBackspaceResumeDelayMs=" << highSpeedBackspaceResumeDelayMs << "\n";
            fout << "bgColor=" << (unsigned long)bgColor << "\n";
            fout << "borderColor=" << (unsigned long)borderColor << "\n";
            fout << "textColor=" << (unsigned long)textColor << "\n";
            fout << "indexColor=" << (unsigned long)indexColor << "\n";
            fout << "inputColor=" << (unsigned long)inputColor << "\n";
            fout << "fontName=" << wideToUtf8(fontName) << "\n";
            fout << "fontSize=" << fontSize << "\n";
            fout << "candidateCount=" << candidateCount << "\n";
            fout << "verticalLayout=" << verticalLayout << "\n";
            fout << "fuzzyZ_Zh=" << fuzzyZ_Zh << "\n";
            fout << "fuzzyC_Ch=" << fuzzyC_Ch << "\n";
            fout << "fuzzyS_Sh=" << fuzzyS_Sh << "\n";
            fout << "fuzzyN_L=" << fuzzyN_L << "\n";
            fout << "fuzzyF_H=" << fuzzyF_H << "\n";
            fout << "fuzzyR_L=" << fuzzyR_L << "\n";
            fout << "fuzzyAn_Ang=" << fuzzyAn_Ang << "\n";
            fout << "fuzzyEn_Eng=" << fuzzyEn_Eng << "\n";
            fout << "fuzzyIn_Ing=" << fuzzyIn_Ing << "\n";
            fout << "fuzzyHuang_Wang=" << fuzzyHuang_Wang << "\n";
            fout << "chinesePunctuation=" << chinesePunctuation << "\n";
            fout << "enablePageUpDown=" << enablePageUpDown << "\n";
            fout << "enableMinusEqualsPage=" << enableMinusEqualsPage << "\n";
            fout << "enableCommaPeriodPage=" << enableCommaPeriodPage << "\n";
            fout << "enableTabPage=" << enableTabPage << "\n";
            fout << "enableBracketPage=" << enableBracketPage << "\n";
            fout << "showSettingsGear=" << showSettingsGear << "\n";
            fout << "roundedCorner=" << roundedCorner << "\n";
            fout << "toggleHotkey=" << (unsigned long)toggleHotkey << "\n";
            fout << "toggleModifier=" << (unsigned long)toggleModifier << "\n";
            fout.flush();
            writeOk = fout.good();
            fout.close();
            writeOk = writeOk && !fout.fail();
        }

        if (!writeOk) {
            DeleteFileA(tempPath.c_str());
            return false;
        }
        if (!MoveFileExA(tempPath.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileA(tempPath.c_str());
            return false;
        }
        return true;
    }


    // ==================== JSON storage ====================
    // settings.json intentionally uses a flat UTF-8 object written one field
    // per line. The parser accepts escapes and both JSON booleans/numbers;
    // unknown fields are ignored so future versions remain forward-compatible.
    static std::string trimCopy(const std::string& value) {
        size_t first = value.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return {};
        size_t last = value.find_last_not_of(" \t\r\n");
        return value.substr(first, last - first + 1);
    }

    static std::string jsonUnescape(const std::string& value) {
        std::string out;
        out.reserve(value.size());
        for (size_t i = 0; i < value.size(); ++i) {
            char c = value[i];
            if (c != '\\' || i + 1 >= value.size()) { out.push_back(c); continue; }
            char next = value[++i];
            switch (next) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: out.push_back(next); break;
            }
        }
        return out;
    }

    static std::string jsonEscape(const std::string& value) {
        std::string out;
        out.reserve(value.size() + 8);
        for (char c : value) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
            }
        }
        return out;
    }

    static bool boolValue(const std::string& value) {
        return value == "1" || value == "true" || value == "True" || value == "TRUE";
    }

    static bool boolOrDefault(const std::string& value, bool defaultValue) {
        if (value == "1" || value == "true" || value == "True" || value == "TRUE") return true;
        if (value == "0" || value == "false" || value == "False" || value == "FALSE") return false;
        return defaultValue;
    }

    void applyConfigValue(const std::string& key, const std::string& val) {
        auto safeStoul = [](const std::string& s, unsigned long def = 0) -> unsigned long {
            try { return std::stoul(s); } catch (...) { return def; }
        };
        auto safeStoi = [](const std::string& s, int def = 0) -> int {
            try { return std::stoi(s); } catch (...) { return def; }
        };

        if (key == "configVersion") configVersion = safeStoi(val, 5);
        else if (key == "inputMode") inputMode = inputModeFromConfig(val);
        else if (key == "doublePinyinScheme") doublePinyinScheme = doublePinyinSchemeFromConfig(val);
        else if (key == "conversion") conversion = chineseConversionFromConfig(val);
        else if (key == "useTraditional") conversion = boolValue(val) ? ChineseConversion::OpenCCStandard : ChineseConversion::None;
        else if (key == "mixedChineseEnglishInput") mixedChineseEnglishInput = boolValue(val);
        else if (key == "highSpeedDegradationEnabled") highSpeedDegradationEnabled = boolOrDefault(val, true);
        else if (key == "highSpeedLengthThreshold") highSpeedLengthThreshold = safeStoi(val, 8);
        else if (key == "highSpeedWindowSize") highSpeedWindowSize = safeStoi(val, 5);
        else if (key == "highSpeedInputDecisionCount") highSpeedInputDecisionCount = safeStoi(val, 3);
        else if (key == "highSpeedBackspaceDecisionCount") highSpeedBackspaceDecisionCount = safeStoi(val, 4);
        else if (key == "highSpeedFrequencyThresholdMs") highSpeedFrequencyThresholdMs = safeStoi(val, 60);
        else if (key == "highSpeedBackspaceFrequencyThresholdMs") highSpeedBackspaceFrequencyThresholdMs = safeStoi(val, 60);
        else if (key == "highSpeedInputResumeDelayMs") highSpeedInputResumeDelayMs = safeStoi(val, 100);
        else if (key == "highSpeedBackspaceResumeDelayMs") highSpeedBackspaceResumeDelayMs = safeStoi(val, 140);
        else if (key == "bgColor") bgColor = (COLORREF)safeStoul(val, RGB(0xF0,0xF5,0xF0));
        else if (key == "borderColor") borderColor = (COLORREF)safeStoul(val, RGB(0x96,0xC6,0x96));
        else if (key == "textColor") textColor = (COLORREF)safeStoul(val, RGB(0x28,0x3D,0x28));
        else if (key == "indexColor") indexColor = (COLORREF)safeStoul(val, RGB(0x3C,0x81,0x3C));
        else if (key == "inputColor") inputColor = (COLORREF)safeStoul(val, RGB(0x32,0x64,0x32));
        else if (key == "fontName") fontName = utf8ToWide(val);
        else if (key == "fontSize") fontSize = safeStoi(val, 18);
        else if (key == "candidateCount") candidateCount = safeStoi(val, 5);
        else if (key == "verticalLayout") verticalLayout = boolValue(val);
        else if (key == "fuzzyZ_Zh") fuzzyZ_Zh = boolValue(val);
        else if (key == "fuzzyC_Ch") fuzzyC_Ch = boolValue(val);
        else if (key == "fuzzyS_Sh") fuzzyS_Sh = boolValue(val);
        else if (key == "fuzzyN_L") fuzzyN_L = boolValue(val);
        else if (key == "fuzzyF_H") fuzzyF_H = boolValue(val);
        else if (key == "fuzzyR_L") fuzzyR_L = boolValue(val);
        else if (key == "fuzzyAn_Ang") fuzzyAn_Ang = boolValue(val);
        else if (key == "fuzzyEn_Eng") fuzzyEn_Eng = boolValue(val);
        else if (key == "fuzzyIn_Ing") fuzzyIn_Ing = boolValue(val);
        else if (key == "fuzzyHuang_Wang") fuzzyHuang_Wang = boolValue(val);
        else if (key == "chinesePunctuation") chinesePunctuation = boolValue(val);
        else if (key == "enablePageUpDown") enablePageUpDown = boolValue(val);
        else if (key == "enableMinusEqualsPage") enableMinusEqualsPage = boolValue(val);
        else if (key == "enableCommaPeriodPage") enableCommaPeriodPage = boolValue(val);
        else if (key == "enableTabPage") enableTabPage = boolValue(val);
        else if (key == "enableBracketPage") enableBracketPage = boolValue(val);
        else if (key == "showSettingsGear") showSettingsGear = boolValue(val);
        else if (key == "roundedCorner") roundedCorner = boolValue(val);
        else if (key == "toggleHotkey") toggleHotkey = (DWORD)safeStoul(val, VK_SHIFT);
        else if (key == "toggleModifier") toggleModifier = (DWORD)safeStoul(val, 0);
    }

    bool loadFromJsonFile(const std::string& path) {
        configVersion = 5;
        inputMode = InputMode::FullPinyin;
        doublePinyinScheme = DoublePinyinScheme::Natural;
        conversion = ChineseConversion::None;
        mixedChineseEnglishInput = false;
        highSpeedDegradationEnabled = true;
        highSpeedLengthThreshold = 8;
        highSpeedWindowSize = 5;
        highSpeedInputDecisionCount = 3;
        highSpeedBackspaceDecisionCount = 4;
        highSpeedFrequencyThresholdMs = 60;
        highSpeedBackspaceFrequencyThresholdMs = 60;
        highSpeedInputResumeDelayMs = 100;
        highSpeedBackspaceResumeDelayMs = 140;

        std::ifstream fin(path);
        if (!fin.is_open()) return false;

        std::string line;
        while (std::getline(fin, line)) {
            line = trimCopy(line);
            if (line.empty() || line[0] == '{' || line[0] == '}') continue;
            if (!line.empty() && line.back() == ',') line.pop_back();
            size_t colon = std::string::npos;
            bool inString = false;
            bool escaped = false;
            for (size_t i = 0; i < line.size(); ++i) {
                char c = line[i];
                if (escaped) { escaped = false; continue; }
                if (c == '\\') { escaped = true; continue; }
                if (c == '"') { inString = !inString; continue; }
                if (c == ':' && !inString) { colon = i; break; }
            }
            if (colon == std::string::npos) continue;

            std::string key = trimCopy(line.substr(0, colon));
            std::string value = trimCopy(line.substr(colon + 1));
            if (key.size() >= 2 && key.front() == '"' && key.back() == '"') {
                key = jsonUnescape(key.substr(1, key.size() - 2));
            }
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
                value = jsonUnescape(value.substr(1, value.size() - 2));
            }
            applyConfigValue(key, value);
        }
        return true;
    }

    bool saveToJsonFile(const std::string& path) const {
        const std::string tempPath = path + "." +
            std::to_string(GetCurrentProcessId()) + "." +
            std::to_string(GetCurrentThreadId()) + ".tmp";
        bool writeOk = false;
        {
            std::ofstream fout(tempPath, std::ios::trunc | std::ios::binary);
            if (!fout.is_open()) return false;
            fout << "{\n";
            fout << "  \"configVersion\": " << configVersion << ",\n";
            fout << "  \"inputMode\": \"" << jsonEscape(inputModeToConfig(inputMode)) << "\",\n";
            fout << "  \"doublePinyinScheme\": \"" << jsonEscape(doublePinyinSchemeToConfig(doublePinyinScheme)) << "\",\n";
            fout << "  \"conversion\": \"" << chineseConversionToConfig(conversion) << "\",\n";
            fout << "  \"mixedChineseEnglishInput\": " << (mixedChineseEnglishInput ? "true" : "false") << ",\n";
            fout << "  \"highSpeedDegradationEnabled\": " << (highSpeedDegradationEnabled ? "true" : "false") << ",\n";
            fout << "  \"highSpeedLengthThreshold\": " << highSpeedLengthThreshold << ",\n";
            fout << "  \"highSpeedWindowSize\": " << highSpeedWindowSize << ",\n";
            fout << "  \"highSpeedInputDecisionCount\": " << highSpeedInputDecisionCount << ",\n";
            fout << "  \"highSpeedBackspaceDecisionCount\": " << highSpeedBackspaceDecisionCount << ",\n";
            fout << "  \"highSpeedFrequencyThresholdMs\": " << highSpeedFrequencyThresholdMs << ",\n";
            fout << "  \"highSpeedBackspaceFrequencyThresholdMs\": " << highSpeedBackspaceFrequencyThresholdMs << ",\n";
            fout << "  \"highSpeedInputResumeDelayMs\": " << highSpeedInputResumeDelayMs << ",\n";
            fout << "  \"highSpeedBackspaceResumeDelayMs\": " << highSpeedBackspaceResumeDelayMs << ",\n";
            fout << "  \"bgColor\": " << (unsigned long)bgColor << ",\n";
            fout << "  \"borderColor\": " << (unsigned long)borderColor << ",\n";
            fout << "  \"textColor\": " << (unsigned long)textColor << ",\n";
            fout << "  \"indexColor\": " << (unsigned long)indexColor << ",\n";
            fout << "  \"inputColor\": " << (unsigned long)inputColor << ",\n";
            fout << "  \"fontName\": \"" << jsonEscape(wideToUtf8(fontName)) << "\",\n";
            fout << "  \"fontSize\": " << fontSize << ",\n";
            fout << "  \"candidateCount\": " << candidateCount << ",\n";
            fout << "  \"verticalLayout\": " << (verticalLayout ? "true" : "false") << ",\n";
            fout << "  \"fuzzyZ_Zh\": " << (fuzzyZ_Zh ? "true" : "false") << ",\n";
            fout << "  \"fuzzyC_Ch\": " << (fuzzyC_Ch ? "true" : "false") << ",\n";
            fout << "  \"fuzzyS_Sh\": " << (fuzzyS_Sh ? "true" : "false") << ",\n";
            fout << "  \"fuzzyN_L\": " << (fuzzyN_L ? "true" : "false") << ",\n";
            fout << "  \"fuzzyF_H\": " << (fuzzyF_H ? "true" : "false") << ",\n";
            fout << "  \"fuzzyR_L\": " << (fuzzyR_L ? "true" : "false") << ",\n";
            fout << "  \"fuzzyAn_Ang\": " << (fuzzyAn_Ang ? "true" : "false") << ",\n";
            fout << "  \"fuzzyEn_Eng\": " << (fuzzyEn_Eng ? "true" : "false") << ",\n";
            fout << "  \"fuzzyIn_Ing\": " << (fuzzyIn_Ing ? "true" : "false") << ",\n";
            fout << "  \"fuzzyHuang_Wang\": " << (fuzzyHuang_Wang ? "true" : "false") << ",\n";
            fout << "  \"chinesePunctuation\": " << (chinesePunctuation ? "true" : "false") << ",\n";
            fout << "  \"enablePageUpDown\": " << (enablePageUpDown ? "true" : "false") << ",\n";
            fout << "  \"enableMinusEqualsPage\": " << (enableMinusEqualsPage ? "true" : "false") << ",\n";
            fout << "  \"enableCommaPeriodPage\": " << (enableCommaPeriodPage ? "true" : "false") << ",\n";
            fout << "  \"enableTabPage\": " << (enableTabPage ? "true" : "false") << ",\n";
            fout << "  \"enableBracketPage\": " << (enableBracketPage ? "true" : "false") << ",\n";
            fout << "  \"showSettingsGear\": " << (showSettingsGear ? "true" : "false") << ",\n";
            fout << "  \"roundedCorner\": " << (roundedCorner ? "true" : "false") << ",\n";
            fout << "  \"toggleHotkey\": " << (unsigned long)toggleHotkey << ",\n";
            fout << "  \"toggleModifier\": " << (unsigned long)toggleModifier << "\n";
            fout << "}\n";
            fout.flush();
            writeOk = fout.good();
            fout.close();
            writeOk = writeOk && !fout.fail();
        }
        if (!writeOk) {
            DeleteFileA(tempPath.c_str());
            return false;
        }
        if (!MoveFileExA(tempPath.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileA(tempPath.c_str());
            return false;
        }
        return true;
    }

    struct HighSpeedConfigValues {
        bool enabled;
        int lengthThreshold;
        int windowSize;
        int inputDecisionCount;
        int backspaceDecisionCount;
        int frequencyThresholdMs;
        int backspaceFrequencyThresholdMs;
        int inputResumeDelayMs;
        int backspaceResumeDelayMs;
    };

    // Single source of truth for the effective high-speed values used by the
    // DLL and settings UI. Raw values remain available for diagnostics.
    HighSpeedConfigValues effectiveHighSpeedConfig() const {
        const int window = std::clamp(highSpeedWindowSize, 1, 32);
        return HighSpeedConfigValues{
            highSpeedDegradationEnabled,
            std::clamp(highSpeedLengthThreshold, 1, 100000),
            window,
            std::clamp(highSpeedInputDecisionCount, 1, window),
            std::clamp(highSpeedBackspaceDecisionCount, 1, window),
            std::clamp(highSpeedFrequencyThresholdMs, 1, 10000),
            std::clamp(highSpeedBackspaceFrequencyThresholdMs, 1, 10000),
            std::clamp(highSpeedInputResumeDelayMs, 1, 10000),
            std::clamp(highSpeedBackspaceResumeDelayMs, 1, 10000),
        };
    }

    bool loadFromFile(const std::string& path) {
        std::ifstream probe(path, std::ios::binary);
        char first = 0;
        while (probe.get(first)) {
            if (first != ' ' && first != '\t' && first != '\r' && first != '\n') break;
        }
        const bool json = path.size() >= 5 && path.compare(path.size() - 5, 5, ".json") == 0;
        probe.close();
        return json || first == '{' ? loadFromJsonFile(path) : loadIniFile(path);
    }

    bool saveToFile(const std::string& path) const {
        const bool json = path.size() >= 5 && path.compare(path.size() - 5, 5, ".json") == 0;
        return json ? saveToJsonFile(path) : saveIniFile(path);
    }

    void resetToDefaults() { *this = PinyinSettings{}; }
};

using ImeSettings = PinyinSettings;

// 预设皮肤定义 (5 款暗色 + 4 款亮色)
inline const PinyinSettings::Skin PinyinSettings::skins[] = {
    // ── 暗色 系列 ──
    {L"暗色 墨黑",   RGB(0x15,0x15,0x15), RGB(0x33,0x33,0x33), RGB(0xBD,0xBD,0xBD), RGB(0x76,0x76,0x76), RGB(0x5E,0x97,0xF6)},
    {L"暗色 炭灰",   RGB(0x21,0x21,0x21), RGB(0x3C,0x3C,0x3C), RGB(0xC8,0xC8,0xC8), RGB(0x82,0x82,0x82), RGB(0x6D,0xA0,0xF8)},
    {L"暗色 暖咖",   RGB(0x1C,0x18,0x16), RGB(0x3D,0x34,0x30), RGB(0xC8,0xB8,0xA0), RGB(0x88,0x78,0x60), RGB(0xD4,0xA0,0x50)},
    {L"暗色 墨绿",   RGB(0x14,0x1A,0x14), RGB(0x2A,0x3A,0x2A), RGB(0xA0,0xC0,0xA0), RGB(0x60,0x80,0x60), RGB(0x50,0xB8,0x70)},
    {L"暗色 藏蓝",   RGB(0x14,0x16,0x20), RGB(0x2A,0x30,0x40), RGB(0xA0,0xB0,0xD0), RGB(0x68,0x78,0xA0), RGB(0x60,0x78,0xE0)},
    // ── 亮色系列 ──
    {L"亮色 浅灰",   RGB(0xF0,0xF0,0xF0), RGB(0xC0,0xC0,0xC0), RGB(0x33,0x33,0x33), RGB(0x70,0x70,0xC0), RGB(0x00,0x60,0xC0)},
    {L"亮色 纯白",   RGB(0xFF,0xFF,0xFF), RGB(0xD0,0xD0,0xD0), RGB(0x1A,0x1A,0x1A), RGB(0x58,0x58,0xB8), RGB(0x00,0x48,0xB8)},
    {L"亮色 暖米",   RGB(0xFF,0xF8,0xF0), RGB(0xD8,0xC8,0xB0), RGB(0x4A,0x3A,0x2A), RGB(0xB0,0x70,0x50), RGB(0xA0,0x50,0x30)},
    {L"亮色 墨绿",   RGB(0xF0,0xF5,0xF0), RGB(0x96,0xC6,0x96), RGB(0x28,0x3D,0x28), RGB(0x3C,0x81,0x3C), RGB(0x32,0x64,0x32)},
};
