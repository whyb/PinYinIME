// test/test_pinyin_typo.cpp - Whyb TSV parser and pinyin typo expansion tests
#include "../shared/pinyin_typo_map.h"
#include "../shared/whyb_tsv.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace {

int failures = 0;

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

void ExpectErrorLine(
    bool ok,
    const std::string& error,
    unsigned line,
    const char* message) {
    if (ok) {
        std::fprintf(stderr, "FAIL: %s (unexpected success)\n", message);
        ++failures;
        return;
    }
    const std::string expected = "line " + std::to_string(line);
    if (error.find(expected) == std::string::npos) {
        std::fprintf(
            stderr,
            "FAIL: %s (error missing %s: %s)\n",
            message,
            expected.c_str(),
            error.c_str());
        ++failures;
    }
}

class TempFile {
public:
    explicit TempFile(const char* tag) {
        std::error_code error;
        std::filesystem::path directory =
            std::filesystem::temp_directory_path(error);
        if (error) {
            directory = ".";
        }
        static std::uint64_t counter = 0;
        const auto stamp = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        path_ = (directory /
                 ("pinyinime_typo_" + std::string(tag) + "_" +
                  std::to_string(stamp) + "_" +
                  std::to_string(++counter) + ".tsv"))
                    .string();
    }

    ~TempFile() {
        std::error_code error;
        std::filesystem::remove(path_, error);
    }

    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;

    const std::string& path() const {
        return path_;
    }

private:
    std::string path_;
};

bool WriteBinary(const std::string& path, const std::string& content) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output.is_open()) {
        return false;
    }
    output.write(
        content.data(), static_cast<std::streamsize>(content.size()));
    output.flush();
    return output.good();
}

std::vector<std::string> Keys(
    const std::vector<pinyin_typo::Expansion>& expansions) {
    std::vector<std::string> keys;
    keys.reserve(expansions.size());
    for (const auto& expansion : expansions) {
        keys.push_back(expansion.key);
    }
    return keys;
}

void ExpectExpansion(
    const pinyin_typo::PinyinTypoMap& map,
    const char* input,
    const std::vector<std::string>& expectedKeys,
    const char* label) {
    const std::vector<pinyin_typo::Expansion> expansions =
        map.expand(input);
    const std::vector<std::string> actualKeys = Keys(expansions);
    if (actualKeys != expectedKeys) {
        std::fprintf(
            stderr,
            "FAIL: %s expected %zu keys, got %zu (first=%s)\n",
            label,
            expectedKeys.size(),
            actualKeys.size(),
            actualKeys.empty() ? "<none>" : actualKeys.front().c_str());
        ++failures;
    }
}

void ExpectCompleteExpansion(
    const pinyin_typo::PinyinTypoMap& map,
    const char* input,
    const std::vector<std::string>& expectedKeys,
    const char* label) {
    const std::vector<pinyin_typo::Expansion> expansions =
        map.expand(input);
    std::vector<std::string> actualKeys;
    for (const auto& expansion : expansions) {
        if (expansion.complete) {
            actualKeys.push_back(expansion.key);
        }
    }
    if (actualKeys != expectedKeys) {
        std::fprintf(
            stderr,
            "FAIL: %s expected %zu complete keys, got %zu\n",
            label,
            expectedKeys.size(),
            actualKeys.size());
        ++failures;
    }
}

void TestUtilities() {
    Expect(
        whyb_tsv::trimAscii(" \tAbC\r\n") == "AbC",
        "trimAscii strips ASCII whitespace");
    Expect(
        whyb_tsv::asciiLower("AbC-12") == "abc-12",
        "asciiLower lowercases only ASCII letters");
    Expect(
        whyb_tsv::asciiLower('Z') == 'z',
        "asciiLower(char) lowercases an ASCII letter");
}

void TestTemporaryFiles() {
    {
        TempFile file("parse");
        const std::string content =
            "\xEF\xBB\xBF  CoRrEcT \t WrOnG  \r\n"
            "\r\n"
            "  CHANG \t CHNG \r\n"
            "lue\tleu\r\n"
            "nue\tneu\r\n"
            "chang\tchng\r\n";
        Expect(
            WriteBinary(file.path(), content),
            "write temporary parse TSV");

        std::vector<whyb_tsv::Row> rows;
        std::string error;
        const bool parsed = whyb_tsv::ParseTwoColumnFile(
            file.path(), "correct\twrong", rows, &error);
        Expect(parsed, "parse BOM/CRLF/blank-line TSV");
        if (parsed) {
            Expect(rows.size() == 4, "skip header and blank lines");
            if (rows.size() == 4) {
                Expect(
                    rows[0].line_number == 3 &&
                        rows[0].first == "CHANG" &&
                        rows[0].second == "CHNG",
                    "trim data columns and preserve physical line number");
            }
        } else {
            std::fprintf(stderr, "parse error: %s\n", error.c_str());
        }

        pinyin_typo::PinyinTypoMap map;
        error.clear();
        const bool loaded = map.loadFromFile(file.path(), &error);
        Expect(loaded, "load pinyin typo map from temporary TSV");
        if (loaded) {
            Expect(map.ruleCount() == 3, "dedupe normalized typo rules");
            Expect(
                map.wrongKeyCount() == 3,
                "count unique wrong keys after normalization");
            ExpectExpansion(map, "chng", {"chang"}, "dedupe chng mapping");
            ExpectExpansion(map, "leu", {"lve"}, "normalize lue to lve");
            ExpectExpansion(map, "neu", {"nve"}, "normalize nue to nve");
        } else {
            std::fprintf(stderr, "load error: %s\n", error.c_str());
        }
        map.clear();
        Expect(map.empty(), "clear empties map");
        Expect(
            map.ruleCount() == 0 && map.wrongKeyCount() == 0,
            "clear resets counts");
    }

    {
        TempFile file("header");
        Expect(
            WriteBinary(file.path(), "wrong\tcorrect\r\n"),
            "write bad-header TSV");
        std::vector<whyb_tsv::Row> rows;
        std::string error;
        const bool ok = whyb_tsv::ParseTwoColumnFile(
            file.path(), "correct\twrong", rows, &error);
        ExpectErrorLine(ok, error, 1, "reject mismatched header");
    }

    {
        TempFile file("columns");
        Expect(
            WriteBinary(
                file.path(),
                "correct\twrong\r\n\r\nonly-one-column\r\n"),
            "write one-column TSV");
        std::vector<whyb_tsv::Row> rows;
        std::string error;
        const bool ok = whyb_tsv::ParseTwoColumnFile(
            file.path(), "correct\twrong", rows, &error);
        ExpectErrorLine(ok, error, 3, "reject row with one column");
    }

    {
        TempFile file("three-columns");
        Expect(
            WriteBinary(
                file.path(),
                "correct\twrong\n\nchang\tchng\textra\n"),
            "write three-column TSV");
        std::vector<whyb_tsv::Row> rows;
        std::string error;
        const bool ok = whyb_tsv::ParseTwoColumnFile(
            file.path(), "correct\twrong", rows, &error);
        ExpectErrorLine(ok, error, 3, "reject row with three columns");
    }

    {
        TempFile file("empty-field");
        Expect(
            WriteBinary(
                file.path(),
                "correct\twrong\r\n\r\nchang\t   \r\n"),
            "write empty-field TSV");
        std::vector<whyb_tsv::Row> rows;
        std::string error;
        const bool ok = whyb_tsv::ParseTwoColumnFile(
            file.path(), "correct\twrong", rows, &error);
        ExpectErrorLine(ok, error, 3, "reject empty TSV field");
    }

    {
        TempFile file("bad-letter");
        Expect(
            WriteBinary(
                file.path(),
                "correct\twrong\r\nch4ng\tchng\r\n"),
            "write non-letter typo TSV");
        pinyin_typo::PinyinTypoMap map;
        std::string error;
        const bool ok = map.loadFromFile(file.path(), &error);
        ExpectErrorLine(ok, error, 2, "reject non-letter correct field");
        Expect(map.empty(), "failed load leaves map empty");
    }

    {
        TempFile file("bad-wrong");
        Expect(
            WriteBinary(
                file.path(),
                "correct\twrong\r\nchang\tch4ng\r\n"),
            "write non-letter wrong TSV");
        pinyin_typo::PinyinTypoMap map;
        std::string error;
        const bool ok = map.loadFromFile(file.path(), &error);
        ExpectErrorLine(ok, error, 2, "reject non-letter wrong field");
    }
}

void TestRepositoryFile() {
#ifdef PINYINIME_TYPO_TSV_PATH
    pinyin_typo::PinyinTypoMap map;
    std::string error;
    const bool loaded =
        map.loadFromFile(PINYINIME_TYPO_TSV_PATH, &error);
    Expect(loaded, "load repository WhybPinyinDict/pinyin_typo.tsv");
    if (!loaded) {
        std::fprintf(stderr, "repository TSV load error: %s\n", error.c_str());
        return;
    }

    Expect(!map.empty(), "repository typo map is non-empty");
    Expect(map.ruleCount() > 0, "repository typo map has rules");
    Expect(
        map.wrongKeyCount() > 0 &&
            map.ruleCount() >= map.wrongKeyCount(),
        "repository typo map counts are consistent");

    ExpectCompleteExpansion(
        map,
        "chng",
        {"chang", "cheng", "chong"},
        "chng expands to chang/cheng/chong");
    ExpectExpansion(
        map,
        "dng",
        {"dang", "deng", "ding", "dong"},
        "dng expands to dang/deng/ding/dong");
    ExpectExpansion(map, "nihao", {}, "legal nihao has no correction");
    ExpectCompleteExpansion(
        map,
        "mngtian",
        {"mangtian", "mengtian", "mingtian"},
        "mng + tian expands to three complete corrected keys");
    ExpectExpansion(
        map,
        "tia",
        {"tai", "tian", "tiao"},
        "tia has a legal ti+a segmentation but still adds typo mappings");
    ExpectExpansion(
        map,
        "tian",
        {},
        "legal tian is not shortened by tia typo prefix");
    const std::vector<pinyin_typo::Expansion> tiaWithTypo =
        map.expand("tiachng");
    bool keptLegalTiaPath = false;
    for (const auto& expansion : tiaWithTypo) {
        if (expansion.complete && expansion.key == "tiachang" &&
            expansion.canonical_syllables == "ti+a+chang") {
            keptLegalTiaPath = true;
            break;
        }
    }
    Expect(
        keptLegalTiaPath,
        "tia keeps ti+a legal path while expanding later chng typo");
    ExpectExpansion(
        map,
        "chngh",
        {"changh", "chengh", "chongh"},
        "incomplete legal prefix after typo is retained");
    const std::vector<pinyin_typo::Expansion> incomplete =
        map.expand("chngh");
    if (!incomplete.empty()) {
        Expect(
            !incomplete[0].complete &&
                incomplete[0].canonical_syllables == "chang+h" &&
                incomplete[0].syllable_count == 2,
            "incomplete tail metadata");
    }
    ExpectExpansion(
        map,
        "chnghao",
        {"changhao", "chenghao", "chonghao"},
        "chnghao composes chng + hao");
    ExpectExpansion(
        map,
        "leu",
        {"lve"},
        "repository lue is normalized to lve");
    ExpectExpansion(
        map,
        "neu",
        {"nve"},
        "repository nue is normalized to nve");

    const std::vector<pinyin_typo::Expansion> dng = map.expand("dng", 2);
    Expect(
        Keys(dng) == std::vector<std::string>({"dang", "deng"}),
        "max_variants limits and preserves deterministic order");

    const std::vector<pinyin_typo::Expansion> chng = map.expand("chng");
    if (!chng.empty()) {
        Expect(chng[0].complete, "chng expansion is complete");
        Expect(
            chng[0].canonical_syllables == "chang" &&
                chng[0].syllable_count == 1,
            "chng canonical syllables and count");
    }

    const std::vector<pinyin_typo::Expansion> combo =
        map.expand("chnghao");
    if (!combo.empty()) {
        Expect(
            combo[0].complete && combo[0].key == "changhao" &&
                combo[0].canonical_syllables == "chang+hao" &&
                combo[0].syllable_count == 2,
            "chnghao canonical composition metadata");
    }
#else
    std::fprintf(
        stderr,
        "FAIL: PINYINIME_TYPO_TSV_PATH is not defined; "
        "repository TSV test skipped\n");
    ++failures;
#endif
}

}  // namespace

int main() {
    TestUtilities();
    TestTemporaryFiles();
    TestRepositoryFile();

    if (failures == 0) {
        std::puts("Pinyin typo map tests passed");
        return 0;
    }
    std::fprintf(stderr, "%d test(s) failed\n", failures);
    return 1;
}