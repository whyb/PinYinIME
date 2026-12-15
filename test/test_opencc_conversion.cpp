#include <cstdio>
#include <string>

#include "opencc_converter.h"
#include "smart_candidate_decorator.h"

namespace {

bool writeUtf8File(const std::wstring& path, const std::string& content) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = content.empty() ||
        (WriteFile(file, content.data(), static_cast<DWORD>(content.size()),
                   &written, nullptr) && written == content.size());
    CloseHandle(file);
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    std::string directory = argc > 1 ? argv[1] : "build/opencc_runtime";
    std::wstring wideDirectory(directory.begin(), directory.end());
    std::string cnDictDirectory =
        argc > 2 ? argv[2] : "build/cn_dicts_runtime";
    std::wstring wideCnDictDirectory(cnDictDirectory.begin(), cnDictDirectory.end());
    OpenCCConverter converter;
    converter.initialize(wideDirectory);

    struct Case {
        ChineseConversion mode;
        const char* input;
        const char* expected;
    };
    const Case cases[] = {
        {ChineseConversion::None, "汉字鼠标", "汉字鼠标"},
        {ChineseConversion::OpenCCStandard, "汉字", "漢字"},
        {ChineseConversion::Taiwan, "汉字", "漢字"},
        {ChineseConversion::HongKong, "汉字", "漢字"},
        {ChineseConversion::TaiwanPhrases, "鼠标", "滑鼠"},
    };
    for (const Case& item : cases) {
        const std::string actual = converter.convertUtf8(item.input, item.mode);
        if (actual != item.expected) {
            std::fprintf(stderr, "FAIL: %s -> %s (expected %s)\n",
                         item.input, actual.c_str(), item.expected);
            return 1;
        }
    }

    SmartCandidateDecorator decorator;
    decorator.initialize(wideCnDictDirectory);
    if (decorator.emojiRuleCount() < 4800 || decorator.otherRuleCount() < 1400) {
        std::fprintf(stderr, "FAIL: smart candidate dictionaries were not loaded\n");
        return 1;
    }

    const auto runInsertions = [](const SmartCandidateDecorator& decorator,
                                  const std::vector<std::string>& input,
                                  std::size_t pageSize,
                                  const PinyinSettings& settings) {
        std::vector<CandidateMeta> candidates;
        candidates.reserve(input.size());
        for (const std::string& item : input) {
            CandidateMeta candidate;
            candidate.text = item;
            candidates.push_back(std::move(candidate));
        }
        decorator.insertAfterFirstPageMatches(candidates, pageSize, settings);
        std::vector<std::string> result;
        result.reserve(candidates.size());
        for (const CandidateMeta& candidate : candidates) {
            result.push_back(candidate.text);
        }
        return result;
    };

    struct InsertionCase {
        const char* candidate;
        bool emoji;
        bool others;
        std::vector<std::string> insertions;
    };
    const InsertionCase insertionCases[] = {
        {"扭曲", true, true, {"🫪"}},
        {"舞者", true, true, {"🧑‍🩰 🕺"}},
        {"宝箱", true, true, {"🪎"}},
        {"中国", true, true, {"🇨🇳"}},
        {"变形", true, true, {"🫪"}},
        {"一月", true, true, {"Jan. January"}},
        {"tab", true, true, {"⇥"}},
        {"扭曲世界", true, true, {}},
        {"扭曲", false, true, {}},
        {"一月", true, false, {}},
        {"----------月份星期", true, true, {}},
    };
    for (const InsertionCase& item : insertionCases) {
        PinyinSettings settings;
        settings.smartCandidateEmoji = item.emoji;
        settings.smartCandidateOthers = item.others;
        std::vector<std::string> expected;
        expected.push_back(item.candidate);
        expected.insert(expected.end(), item.insertions.begin(), item.insertions.end());
        const std::vector<std::string> actual = runInsertions(
            decorator, {item.candidate}, 1, settings);
        if (actual != expected) {
            std::fprintf(stderr, "FAIL: smart candidate insertion mismatch for %s\n",
                         item.candidate);
            return 1;
        }
    }

    PinyinSettings bothEnabled;
    bothEnabled.smartCandidateEmoji = true;
    bothEnabled.smartCandidateOthers = true;
    const std::vector<std::string> firstPageInserted = runInsertions(
        decorator, {"下面", "中国", "其他"}, 2, bothEnabled);
    const std::vector<std::string> expectedFirstPage = {
        "下面", "👇", "中国", "🇨🇳", "其他"};
    if (firstPageInserted != expectedFirstPage) {
        std::fprintf(stderr, "FAIL: first-page insertions are not immediately after matches\n");
        return 1;
    }
    const std::vector<std::string> laterPageUntouched = runInsertions(
        decorator, {"甲", "乙", "丙", "丁", "戊", "中国"}, 5, bothEnabled);
    const std::vector<std::string> expectedLaterPage = {
        "甲", "乙", "丙", "丁", "戊", "中国"};
    if (laterPageUntouched != expectedLaterPage) {
        std::fprintf(stderr, "FAIL: matches after the original first page are ignored\n");
        return 1;
    }
    const std::vector<std::string> lastFirstPageMatch = runInsertions(
        decorator, {"甲", "乙", "丙", "丁", "下面", "己"}, 5, bothEnabled);
    const std::vector<std::string> expectedLastMatch = {
        "甲", "乙", "丙", "丁", "下面", "👇", "己"};
    if (lastFirstPageMatch != expectedLastMatch) {
        std::fprintf(stderr, "FAIL: last first-page match inserts immediately after itself\n");
        return 1;
    }

    wchar_t tempRoot[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tempRoot) == 0) {
        std::fprintf(stderr, "FAIL: cannot locate temp directory\n");
        return 1;
    }
    const std::wstring fixtureDir = std::wstring(tempRoot) +
        L"pinyinime_smart_candidate_" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(fixtureDir.c_str(), nullptr);
    const std::wstring emojiPath = fixtureDir + L"\\emoji.txt";
    const std::wstring othersPath = fixtureDir + L"\\others.txt";
    const bool filesWritten =
        writeUtf8File(emojiPath,
                      "\xEF\xBB\xBF"
                      "甲\t甲 A\r\n"
                      "乙\t乙 B\n"
                      "丙\t中间列\t丙 C\r\n"
                      "空\t空\r") &&
        writeUtf8File(othersPath,
                      "----------comment\r\n"
                      "月\t月 Moon\n"
                      "末\t末 Tail \t\r\n"
                      "---\t--- ignorable\r");

    bool fixtureOk = filesWritten;
    if (fixtureOk) {
        SmartCandidateDecorator fixture;
        fixture.initialize(fixtureDir);
        PinyinSettings settings;
        fixtureOk =
            runInsertions(fixture, {"甲"}, 1, settings) ==
                std::vector<std::string>{"甲", "A"} &&
            runInsertions(fixture, {"乙"}, 1, settings) ==
                std::vector<std::string>{"乙", "B"} &&
            runInsertions(fixture, {"丙"}, 1, settings) ==
                std::vector<std::string>{"丙", "C"} &&
            runInsertions(fixture, {"甲鱼"}, 1, settings) ==
                std::vector<std::string>{"甲鱼"} &&
            runInsertions(fixture, {"月"}, 1, settings) ==
                std::vector<std::string>{"月", "Moon"} &&
            runInsertions(fixture, {"末"}, 1, settings) ==
                std::vector<std::string>{"末", "Tail"} &&
            runInsertions(fixture, {"---"}, 1, settings) ==
                std::vector<std::string>{"---"} &&
            runInsertions(fixture, {"空"}, 1, settings) ==
                std::vector<std::string>{"空"};
        std::vector<CandidateMeta> marked;
        CandidateMeta source;
        source.text = "甲";
        marked.push_back(source);
        fixture.insertAfterFirstPageMatches(marked, 1, settings);
        fixtureOk = fixtureOk && marked.size() == 2 &&
            marked[0].text == "甲" && !marked[0].suppress_learning &&
            marked[1].text == "A" && marked[1].suppress_learning;
    }
    DeleteFileW(emojiPath.c_str());
    DeleteFileW(othersPath.c_str());
    RemoveDirectoryW(fixtureDir.c_str());
    if (!fixtureOk) {
        std::fprintf(stderr, "FAIL: smart candidate line parsing fixture\n");
        return 1;
    }

    std::printf("All OpenCC conversion tests passed\n");
    return 0;
}
