#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "input_session.h"
#include "pinyin_engine.h"
#include "symbols_v_repository.h"
#include "smart_candidate_decorator.h"

namespace {

int g_failures = 0;

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

bool writeUtf8File(const std::wstring& path, const std::string& content) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = content.empty() ||
        (WriteFile(file, content.data(), static_cast<DWORD>(content.size()),
                   &written, nullptr) &&
         written == static_cast<DWORD>(content.size()));
    CloseHandle(file);
    return ok;
}

std::wstring asciiToWide(const std::string& value) {
    return std::wstring(value.begin(), value.end());
}

void TestActualDictionaries(const std::wstring& directory) {
    SymbolsVRepository repository;
    repository.initialize(directory);
    Expect(repository.fullKeyCount() >= 260, "full-pinyin V keys loaded");
    Expect(repository.doubleKeyCount() >= 200, "double-pinyin V keys loaded");
    Expect(repository.fullValueCount() >= 4900, "full-pinyin V values loaded");
    Expect(repository.doubleValueCount() >= 4800, "double-pinyin V values loaded");

    const std::vector<std::string>* help = repository.findFullPinyin("vhelp");
    Expect(help && help->size() == 71, "vhelp has all 71 entries");
    Expect(help && !help->empty() &&
               help->front() == "va-Z(字母变体)",
           "quoted vhelp labels are decoded");

    const std::vector<std::string>* cmd = repository.findFullPinyin("vcmd");
    Expect(cmd && cmd->size() == 1 && cmd->front() == "⌘",
           "inline comment with [] does not corrupt vcmd");

    const std::vector<std::string>* dayu = repository.findFullPinyin("vdayu");
    Expect(dayu && dayu->size() == 2 && (*dayu)[0] == ">" &&
               (*dayu)[1] == "≥",
           "single-quoted and bare scalar values parse");

    const std::vector<std::string>* you = repository.findFullPinyin("vyou");
    bool hasVYou = false;
    if (you) {
        for (const std::string& value : *you) {
            if (value == "V 友") hasVYou = true;
        }
    }
    Expect(hasVYou, "value containing internal space is preserved");

    const auto* upperA = repository.findFullPinyin("vA");
    const auto* lowerA = repository.findFullPinyin("va");
    Expect(upperA && lowerA && upperA->front() == "Ā" &&
               lowerA->front() == "ā",
           "V keys are case-sensitive");
    Expect(repository.findFullPinyin("vkx") &&
               repository.findFullPinyin("vkx")->size() == 214,
           "vkx retains all 214 values");
    Expect(repository.findDoublePinyin("Vkx") &&
               repository.findDoublePinyin("Vkx")->size() == 214,
           "Vkx retains all 214 values");
    Expect(repository.findFullPinyin("vsx") &&
               repository.findFullPinyin("vsx")->size() == 49,
           "duplicate values are not removed");
    Expect(repository.findDoublePinyin("vhelp") == nullptr,
           "full and double-pinyin tables stay separate");
}

void TestSyntheticParserAndEngine() {
    wchar_t tempRoot[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tempRoot) == 0) {
        Expect(false, "GetTempPathW succeeds");
        return;
    }
    const std::wstring fixtureDir = std::wstring(tempRoot) +
        L"pinyinime_symbols_v_" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(fixtureDir.c_str(), nullptr);
    const std::wstring fullPath = fixtureDir + L"\\symbols_v.yaml";
    const std::wstring capsPath = fixtureDir + L"\\symbols_caps_v.yaml";

    std::string fullYaml = "symbols:\r\n  # comment\r\n  'vhelp': [";
    std::string capsYaml = "symbols:\n  'Vhelp': [";
    for (int i = 0; i < 60; ++i) {
        if (i != 0) {
            fullYaml += ", ";
            capsYaml += ", ";
        }
        char buffer[16] = {};
        std::snprintf(buffer, sizeof(buffer), "S%02d", i);
        fullYaml += std::string("\"") + buffer + "\"";
        std::snprintf(buffer, sizeof(buffer), "V%02d", i);
        capsYaml += std::string("\"") + buffer + "\"";
    }
    fullYaml += ", ] # [comment]\r\n";
    fullYaml += "  'vA': ['>', ≥]\n";
    fullYaml += "  'v10': ['ten']\r";
    fullYaml += "  'vdup': [x, x]\n";
    fullYaml += "  'vquote': ['A,B', 'B''C', \"D\\\\E\"]\r";
    capsYaml += "]\n  'VA': ['>', ≥]\n  'V10': ['TEN']\r";

    const bool written =
        writeUtf8File(fullPath, fullYaml) &&
        writeUtf8File(capsPath, capsYaml);
    Expect(written, "synthetic V dictionaries write");

    SymbolsVRepository repository;
    if (written) repository.initialize(fixtureDir);
    const auto* help = repository.findFullPinyin("vhelp");
    Expect(help && help->size() == 60 &&
               help->front() == "S00" && help->back() == "S59",
           "synthetic Vhelp keeps all 60 entries and skips trailing empty");
    const auto* va = repository.findFullPinyin("vA");
    Expect(va && va->size() == 2 && (*va)[0] == ">" && (*va)[1] == "≥",
           "synthetic marked V key parses");
    const auto* dup = repository.findFullPinyin("vdup");
    Expect(dup && dup->size() == 2 && (*dup)[0] == "x" && (*dup)[1] == "x",
           "synthetic duplicate values remain intact");
    const auto* quote = repository.findFullPinyin("vquote");
    Expect(quote && quote->size() == 3 && (*quote)[0] == "A,B" &&
               (*quote)[1] == "B'C" && (*quote)[2] == "D\\E",
           "synthetic quoted values parse correctly");
    Expect(repository.findDoublePinyin("V10") &&
               repository.findDoublePinyin("V10")->front() == "TEN",
           "synthetic double-pinyin numeric key parses");

    InputSession session;
    Expect(session.insert('A') && session.rawInput() == "a",
           "default insert still lowercases normal pinyin");
    session.clear();
    Expect(session.insert('V', true) && session.insert('h') &&
               session.insert('A', true) && session.insert('1', true),
           "V-mode insert accepts mixed case and digits");
    Expect(session.rawInput() == "VhA1" && session.displayText() == "VhA1",
           "V-mode raw case and digits are preserved");

    PinyinSettings settings;
    settings.inputMode = InputMode::FullPinyin;
    settings.candidateCount = 5;
    settings.enableVMode = true;
    PinyinEngine engine;
    engine.setSettings(&settings);
    engine.setSymbolsV(&repository);

    engine.clear();
    engine.addChar('v');
    Expect(engine.rawInput() == "v" && engine.isVModeInputActive() &&
               engine.isVModeTriggerOnly(),
           "full-pinyin bare v triggers V mode");
    Expect(engine.isVModeCandidatesActive() && engine.m_candidates.size() == 60 &&
               engine.m_candidates.front().text == "S00" &&
               engine.m_candidates.back().text == "S59",
           "full-pinyin bare v immediately shows vhelp candidates");

    engine.session().replaceRawInputForTest("vhelp", 5);
    engine.updateCandidates();
    Expect(engine.isVModeInputActive(), "full-pinyin vhelp enters V mode");
    Expect(engine.isVModeCandidatesActive(), "full-pinyin V candidates active");
    Expect(engine.m_candidates.size() == 60,
           "V candidate list is not truncated at 48");

    std::vector<std::string> paged;
    engine.m_pageIndex = 0;
    for (;;) {
        for (const auto& candidate : engine.getPageCandidates()) {
            paged.push_back(candidate.text);
        }
        const int before = engine.m_pageIndex;
        engine.nextPage();
        if (engine.m_pageIndex == before) break;
    }
    Expect(paged.size() == 60 && paged.front() == "S00" &&
               paged.back() == "S59",
           "V pagination reaches every value without gaps");

    engine.m_pageIndex = 0;
    const auto plan = engine.prepareCandidateCommit(0);
    Expect(plan && !plan->partial, "V candidates commit the whole raw key");
    Expect(engine.selectCandidate(0) == "S00", "V candidate selection returns value");
    Expect(engine.m_userDict.empty(), "V selection does not pollute user dict");

    engine.session().replaceRawInputForTest("vhelp", 5);
    engine.updateCandidates();
    engine.m_pageIndex = 11;
    Expect(engine.selectCandidate(4) == "S59",
           "last V page candidate can be committed");

    engine.clear();
    engine.addChar('v');
    engine.addVModeChar('A');
    Expect(engine.rawInput() == "vA" && engine.isVModeCandidatesActive() &&
               engine.m_candidates.size() == 2,
           "full-pinyin V mode preserves uppercase suffix characters");

    engine.clear();
    engine.addChar('v');
    engine.addVModeChar('1');
    engine.addVModeChar('0');
    Expect(engine.rawInput() == "v10" && engine.isVModeCandidatesActive() &&
               engine.m_candidates.size() == 1 &&
               engine.m_candidates.front().text == "ten",
           "full-pinyin V mode accepts numeric keys");

    engine.clear();
    settings.inputMode = InputMode::DoublePinyin;
    settings.doublePinyinScheme = DoublePinyinScheme::Natural;
    engine.setSettings(&settings);
    engine.addVModeChar('V');
    Expect(engine.rawInput() == "V" && engine.isVModeTriggerOnly(),
           "double-pinyin Shift+V triggers V mode before help is typed");
    Expect(engine.isVModeCandidatesActive() && engine.m_candidates.size() == 60 &&
               engine.m_candidates.front().text == "V00" &&
               engine.m_candidates.back().text == "V59",
           "double-pinyin Shift+V immediately shows Vhelp candidates");
    engine.addChar('h');
    engine.addChar('e');
    engine.addChar('l');
    engine.addChar('p');
    Expect(engine.rawInput() == "Vhelp", "double-pinyin Shift+V preserves capital V");
    Expect(engine.isVModeCandidatesActive() && engine.m_candidates.size() == 60 &&
               engine.m_candidates.front().text == "V00",
           "double-pinyin Vhelp loads values from symbols_caps_v.yaml");

    engine.clear();
    engine.addVModeChar('V');
    engine.addVModeChar('1');
    engine.addVModeChar('0');
    Expect(engine.rawInput() == "V10" && engine.isVModeCandidatesActive() &&
               engine.m_candidates.front().text == "TEN",
           "double-pinyin V mode accepts numeric keys");

    engine.clear();
    engine.addChar('v');
    engine.addChar('h');
    engine.addChar('e');
    engine.addChar('l');
    engine.addChar('p');
    Expect(engine.rawInput() == "vhelp" && !engine.isVModeInputActive(),
           "lowercase vhelp stays in normal double-pinyin mode");

    engine.clear();
    settings.inputMode = InputMode::FullPinyin;
    settings.enableVMode = false;
    engine.setSettings(&settings);
    engine.addChar('v');
    engine.addChar('h');
    engine.addChar('e');
    engine.addChar('l');
    engine.addChar('p');
    Expect(!engine.isVModeInputActive() && !engine.isVModeCandidatesActive(),
           "disabled V mode leaves candidates alone");

    DeleteFileW(fullPath.c_str());
    DeleteFileW(capsPath.c_str());
    RemoveDirectoryW(fixtureDir.c_str());
}

void TestSmartCandidateInsertion(const std::wstring& directory) {
    SmartCandidateDecorator decorator;
    decorator.initialize(directory);
    Expect(decorator.emojiRuleCount() >= 4800 &&
               decorator.otherRuleCount() >= 1400,
           "smart emoji/others dictionaries load from cn_dicts");

    PinyinSettings settings;
    settings.inputMode = InputMode::FullPinyin;
    settings.candidateCount = 5;
    settings.enableVMode = false;
    settings.smartCandidateEmoji = true;
    settings.smartCandidateOthers = true;

    PinyinEngine engine;
    engine.setSettings(&settings);
    engine.setSmartCandidates(&decorator);
    engine.m_userDict["xiamian"] = {
        {"下面", 1000}, {"下面的人", 900}, {"下面呢", 800}
    };
    engine.m_userDictEpoch = 1;
    engine.session().replaceRawInputForTest("xiamian", 7);
    engine.updateCandidates();
    Expect(engine.m_candidates.size() >= 2 &&
               engine.m_candidates[0].text == "下面" &&
               engine.m_candidates[1].text == "👇",
           "xiamian inserts the down-arrow emoji as an independent second candidate");
    Expect(engine.m_candidates.size() >= 2 &&
               engine.m_candidates[1].suppress_learning,
           "inserted emoji candidate is marked as non-learned");

    const auto emojiPlan = engine.prepareCandidateCommit(1);
    Expect(emojiPlan && !emojiPlan->partial &&
               emojiPlan->confirmed_text == "👇" &&
               emojiPlan->candidate.suppress_learning,
           "selecting the inserted emoji commits it directly");
    Expect(engine.selectCandidate(1) == "👇",
           "inserted emoji candidate selection returns the emoji itself");
    bool learnedEmoji = false;
    const auto emojiUserIt = engine.m_userDict.find("xiamian");
    if (emojiUserIt != engine.m_userDict.end()) {
        for (const auto& entry : emojiUserIt->second) {
            if (entry.first == "👇") learnedEmoji = true;
        }
    }
    Expect(!learnedEmoji,
           "selecting an inserted emoji does not pollute the user dictionary");

    engine.clear();
    engine.m_userDict["xingqiyi"] = {
        {"星期一", 1000}, {"星期二", 900}
    };
    engine.m_userDictEpoch++;
    engine.session().replaceRawInputForTest("xingqiyi", 8);
    engine.updateCandidates();
    Expect(engine.m_candidates.size() >= 2 &&
               engine.m_candidates[0].text == "星期一" &&
               engine.m_candidates[1].text == "Mon. Monday",
           "xingqiyi inserts the English weekday value after 星期一");

    settings.smartCandidateOthers = false;
    engine.setSettings(&settings);
    const bool englishRemoved = engine.m_candidates.size() < 2 ||
        engine.m_candidates[1].text != "Mon. Monday";
    Expect(englishRemoved,
           "disabling smart others removes the inserted weekday candidate");
    settings.smartCandidateOthers = true;
    engine.setSettings(&settings);
    Expect(engine.m_candidates.size() >= 2 &&
               engine.m_candidates[1].text == "Mon. Monday",
           "re-enabling smart others restores the inserted weekday candidate");
}

}  // namespace

int main(int argc, char** argv) {
    std::string directory = argc > 1 ? argv[1] : "build/cn_dicts_runtime";
    TestActualDictionaries(asciiToWide(directory));
    TestSyntheticParserAndEngine();
    TestSmartCandidateInsertion(asciiToWide(directory));
    if (g_failures != 0) {
        std::fprintf(stderr, "%d V-mode test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All V-mode symbol tests passed\n");
    return 0;
}
