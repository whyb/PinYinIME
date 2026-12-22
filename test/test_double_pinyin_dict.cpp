// End-to-end double-pinyin mapping + dictionary lookup smoke test.
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "../shared/dict_binary.h"
#include "../shared/double_pinyin.h"
#include "test_common.h"

namespace {

struct Case {
    const char* name;
    DoublePinyinScheme scheme;
    const char* raw;
    const char* fullPinyin;
    const char* expectedWord;
};

bool ContainsWord(const std::vector<std::pair<std::string, int>>& results,
                  const char* word) {
    return std::any_of(results.begin(), results.end(),
                       [word](const auto& item) { return item.first == word; });
}

}  // namespace

int main() {
    const std::wstring dictPath = defaultDictPath();
    HANDLE file = CreateFileW(dictPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "FAIL: cannot open dict.bin\n");
        return 1;
    }

    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping) {
        std::fprintf(stderr, "FAIL: CreateFileMappingW\n");
        return 1;
    }

    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(mapping);
    if (!view) {
        std::fprintf(stderr, "FAIL: MapViewOfFile\n");
        return 1;
    }

    BinaryDictReader reader;
    if (!reader.attach(view)) {
        std::fprintf(stderr, "FAIL: BinaryDictReader::attach\n");
        UnmapViewOfFile(view);
        return 1;
    }

    const Case cases[] = {
        {"自然码", DoublePinyinScheme::Natural, "nihk", "nihao", "你好"},
        {"小鹤", DoublePinyinScheme::Flypy, "nihc", "nihao", "你好"},
        {"微软", DoublePinyinScheme::Mspy, "nihk", "nihao", "你好"},
        {"搜狗", DoublePinyinScheme::Sogou, "nihk", "nihao", "你好"},
        {"智能ABC", DoublePinyinScheme::Abc, "nihk", "nihao", "你好"},
        {"拼音加加", DoublePinyinScheme::Jiajia, "nihd", "nihao", "你好"},
        {"紫光", DoublePinyinScheme::Ziguang, "nihq", "nihao", "你好"},
        {"微软-ing", DoublePinyinScheme::Mspy, "y;", "ying", nullptr},
        {"零声母", DoublePinyinScheme::Mspy, "oa", "a", nullptr},
        {"微软四字成语", DoublePinyinScheme::Mspy, "xrbndovu",
         "xuanbinduozhu", "喧宾夺主"},
    };

    int failures = 0;
    for (const Case& test : cases) {
        std::string decoded;
        if (!DoublePinyin::TryDecodeBest(test.raw, test.scheme, decoded) ||
            decoded != test.fullPinyin) {
            std::fprintf(stderr, "FAIL: %s '%s' expected '%s', got '%s'\n",
                         test.name, test.raw, test.fullPinyin, decoded.c_str());
            ++failures;
            continue;
        }

        const auto results = reader.query(decoded, 256);
        if (results.empty()) {
            std::fprintf(stderr, "FAIL: %s '%s' -> '%s' has no candidates\n",
                         test.name, test.raw, decoded.c_str());
            ++failures;
            continue;
        }
        if (test.expectedWord && !ContainsWord(results, test.expectedWord)) {
            std::fprintf(stderr, "FAIL: %s '%s' missing '%s'\n",
                         test.name, test.raw, test.expectedWord);
            ++failures;
            continue;
        }
        std::printf("PASS: %-8s %-5s -> %-8s (%zu results)\n",
                    test.name, test.raw, decoded.c_str(), results.size());
    }

    UnmapViewOfFile(view);
    if (failures != 0) {
        std::fprintf(stderr, "%d double-pinyin dictionary test(s) failed\n", failures);
        return 1;
    }
    std::printf("All double-pinyin dictionary tests passed\n");
    return 0;
}