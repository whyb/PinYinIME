// test/test_compose.cpp — Generic dictionary composition verification
//
// Usage: test_compose.exe [path\to\dict.bin]
// The dictionary must contain the long word keys used by these checks and
// must be produced by the current dictionary build policy.
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "../shared/dict_binary.h"
#include "test_common.h"

namespace {

bool containsText(const std::vector<std::pair<std::string, int>>& results,
                  const char* expected) {
    for (const auto& result : results) {
        if (result.first == expected) return true;
    }
    return false;
}

bool hasExactWord(const BinaryDictReader& reader, const char* key,
                  const char* expected) {
    uint32_t count = 0;
    const DictFileEntry* entries = reader.find(key, count);
    if (!entries) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const char* word = reader.getWord(entries[i].word_offset);
        if (word && strcmp(word, expected) == 0) return true;
    }
    return false;
}

void printResults(const char* key,
                  const std::vector<std::pair<std::string, int>>& results) {
    printf("  \"%s\" -> %zu result(s)\n", key, results.size());
    const size_t shown = (std::min)(results.size(), static_cast<size_t>(8));
    for (size_t i = 0; i < shown; ++i) {
        printf("    [%zu] %s (%d)\n", i, results[i].first.c_str(), results[i].second);
    }
}

bool expectCompose(BinaryDictReader& reader, const char* key,
                   const char* expected) {
    const auto results = reader.compose(key, 64);
    printResults(key, results);
    if (!results.empty() && results.front().first == expected) {
        printf("  PASS (top): %s\n", expected);
        return true;
    }
    printf("  FAIL: expected top candidate %s\n", expected);
    return false;
}

}  // namespace

int main(int argc, char* argv[]) {
    std::wstring dictPath = defaultDictPath();
    if (argc >= 2) {
        const int wideLen = MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, nullptr, 0);
        if (wideLen <= 0) {
            printf("FAIL: invalid UTF-8 dictionary path\n");
            return 1;
        }
        std::vector<wchar_t> widePath(static_cast<size_t>(wideLen));
        MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, widePath.data(), wideLen);
        dictPath.assign(widePath.data());
    }

    printf("Loading: %ls\n", dictPath.c_str());
    HANDLE file = CreateFileW(dictPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        printf("FAIL: open dictionary (err=%lu)\n", GetLastError());
        return 1;
    }

    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping) {
        printf("FAIL: CreateFileMappingW (err=%lu)\n", GetLastError());
        return 1;
    }

    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        printf("FAIL: MapViewOfFile (err=%lu)\n", GetLastError());
        CloseHandle(mapping);
        return 1;
    }

    BinaryDictReader reader;
    if (!reader.attach(view)) {
        printf("FAIL: attach dictionary\n");
        UnmapViewOfFile(view);
        CloseHandle(mapping);
        return 1;
    }

    printf("Loaded: %zu keys, %zu entries, maxKeyLength=%zu\n\n",
           reader.stateCount(), reader.entryCount(), reader.maxKeyLength());

    bool ok = true;

    // Ordinary lookup must remain unchanged.
    const auto normal = reader.query("nihao", 16);
    printResults("nihao (lookup)", normal);
    if (!containsText(normal, "你好")) {
        printf("  FAIL: ordinary lookup lost 你好\n");
        ok = false;
    } else {
        printf("  PASS: ordinary lookup\n");
    }

    ok = expectCompose(reader, "chuangqianmingyueguang", "床前明月光") && ok;
    ok = expectCompose(reader, "cqmyg", "床前明月光") && ok;
    ok = expectCompose(reader, "ysdss", "疑是地上霜") && ok;

    uint32_t singleTokenCount = 0;
    if (reader.find("yishidishangshuang", singleTokenCount) == nullptr) {
        printf("  FAIL: yishidishangshuang is not an exact single-token key\n");
        ok = false;
    }
    ok = expectCompose(reader, "yishidishangshuang", "疑是地上霜") && ok;

    uint32_t wholeSentenceCount = 0;
    const bool wholeSentenceKey =
        reader.find("chuangqianmingyueguangysdss", wholeSentenceCount) != nullptr;
    const bool twoPhraseKeys =
        hasExactWord(reader, "chuangqianmingyueguang", "床前明月光") &&
        hasExactWord(reader, "ysdss", "疑是地上霜");
    if (wholeSentenceKey || !twoPhraseKeys) {
        printf("  FAIL: expected a true two-phrase, non-whole-key sentence case\n");
        ok = false;
    }
    ok = expectCompose(reader, "chuangqianmingyueguangysdss",
                       "床前明月光疑是地上霜") && ok;

    // Verify true multi-token composition: the complete input is not a
    // dictionary key, while both constituent keys are exact dictionary hits.
    struct MultiTokenCase {
        const char* key;
        const char* leftKey;
        const char* leftWord;
        const char* rightKey;
        const char* rightWord;
        const char* expected;
    };
    const MultiTokenCase generalCases[] = {
        {"beijingnihao", "beijing", "北京", "nihao", "你好", "北京你好"},
        {"chifanshuijiao", "chifan", "吃饭", "shuijiao", "睡觉", "吃饭睡觉"},
        {"xianzaibeijing", "xianzai", "现在", "beijing", "北京", "现在北京"},
    };
    bool generalPassed = false;
    for (const auto& test : generalCases) {
        uint32_t exactCount = 0;
        if (reader.find(test.key, exactCount) != nullptr && exactCount > 0) {
            printf("  SKIP: %s already exists as one key\n", test.key);
            continue;
        }
        if (!hasExactWord(reader, test.leftKey, test.leftWord) ||
            !hasExactWord(reader, test.rightKey, test.rightWord)) {
            printf("  SKIP: constituent tokens unavailable for %s\n", test.key);
            continue;
        }

        const auto results = reader.compose(test.key, 64);
        printResults(test.key, results);
        if (!results.empty() && results.front().first == test.expected) {
            printf("  PASS (top multi-token): %s + %s -> %s\n",
                   test.leftWord, test.rightWord, test.expected);
            generalPassed = true;
            break;
        }
        printf("  FAIL: multi-token composition top candidate is not %s\n", test.expected);
    }
    if (!generalPassed) {
        printf("  FAIL: no non-whole-key general composition passed\n");
        ok = false;
    }
    ok = expectCompose(reader, "jiangzeminzhuxi", "\u6c5f\u6cfd\u6c11\u4e3b\u5e2d") && ok;

    UnmapViewOfFile(view);
    CloseHandle(mapping);
    if (!ok) {
        printf("\nSome composition tests FAILED. The dictionary may lack long-word keys.\n");
        return 1;
    }

    printf("\nAll composition tests passed.\n");
    return 0;
}
