// test/test_candidate_stability.cpp — Incremental partial-tail regression
//
// Reproduces the candidate-disappearance class where the exact composition
// lattice cannot cover an unfinished final syllable. The built-in checks are
// dictionary-driven and deliberately use ordinary phrases and tails rather
// than the user-reported strings. Optional command-line arguments probe the
// same invariant for every prefix of a supplied pinyin sequence.
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "../shared/dict_binary.h"
#include "test_common.h"

namespace {

using Results = std::vector<std::pair<std::string, int>>;

void printFirstCandidates(const char* key, const Results& results) {
    printf("  %-24s -> %zu result(s)", key, results.size());
    if (!results.empty()) {
        printf(", first=%s", results.front().first.c_str());
    }
    printf("\n");
}

// For every letter whose dictionary has prefix completions, appending it to a
// complete phrase is still an in-progress composition and must not produce an
// empty candidate list.
bool testSeedAgainstOneLetterTails(const BinaryDictReader& reader,
                                   const char* seed) {
    const Results baseline = reader.compose(seed, 16);
    if (baseline.empty()) {
        printf("SKIP: seed is not composable: %s\n", seed);
        return true;
    }

    bool ok = true;
    size_t checked = 0;
    for (char letter = 'a'; letter <= 'z'; ++letter) {
        const std::string tail(1, letter);
        if (reader.query(tail, 1).empty()) continue;

        const std::string partial = std::string(seed) + letter;
        const Results results = reader.compose(partial, 16);
        ++checked;
        if (results.empty()) {
            printf("FAIL: empty candidates for unfinished tail: %s\n",
                   partial.c_str());
            ok = false;
        }
    }

    printf("%s: one-letter tails for %s (%zu checked)\n",
           ok ? "PASS" : "FAIL", seed, checked);
    return ok;
}

bool testSequentialUnfinishedTail(const BinaryDictReader& reader,
                                  const char* seed, const char* tail) {
    if (reader.compose(seed, 16).empty()) {
        printf("SKIP: seed is not composable: %s\n", seed);
        return true;
    }

    bool ok = true;
    std::string partial(seed);
    size_t checked = 0;
    for (const char* p = tail; *p; ++p) {
        partial.push_back(*p);
        const std::string fragment(partial, std::string(seed).size());
        if (reader.query(fragment, 1).empty()) continue;

        const Results results = reader.compose(partial, 16);
        ++checked;
        if (results.empty()) {
            printf("FAIL: empty candidates at %s (tail=%s)\n",
                   partial.c_str(), fragment.c_str());
            ok = false;
        }
    }

    printf("%s: sequential tail %s for %s (%zu checked)\n",
           ok ? "PASS" : "FAIL", tail, seed, checked);
    return ok;
}

// This optional mode is useful for reproducing a concrete typed sequence, but
// the default regression above does not depend on any such sequence.
bool probeProgressiveSequence(const BinaryDictReader& reader, const char* key) {
    bool ok = true;
    std::string prefix;
    for (const char* p = key; *p; ++p) {
        prefix.push_back(*p);
        const Results lookup = reader.query(prefix, 16);
        const Results composed = reader.compose(prefix, 16);
        const bool hasCandidates = !lookup.empty() || !composed.empty();
        printFirstCandidates(prefix.c_str(), lookup.empty() ? composed : lookup);
        if (!hasCandidates) {
            printf("FAIL: no lookup or composition candidates at prefix %s\n",
                   prefix.c_str());
            ok = false;
        }
    }
    return ok;
}

}  // namespace

int main(int argc, char* argv[]) {
    const std::wstring dictPath = defaultDictPath();
    printf("Loading: %ls\n", dictPath.c_str());

    HANDLE file = CreateFileW(dictPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        printf("FAIL: open dictionary (err=%lu)\n", GetLastError());
        return 1;
    }

    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0,
                                        nullptr);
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
    const char* seeds[] = {
        "nihao", "beijing", "zhongguo", "shijie", "xianzai", "xiawu", "haoyou"
    };
    const char* sequentialTails[] = {"zhuang", "jintian"};
    for (const char* seed : seeds) {
        ok = testSeedAgainstOneLetterTails(reader, seed) && ok;
        for (const char* tail : sequentialTails) {
            ok = testSequentialUnfinishedTail(reader, seed, tail) && ok;
        }
    }

    if (argc > 1) {
        printf("\nProgressive sequence probes:\n");
        for (int i = 1; i < argc; ++i) {
            ok = probeProgressiveSequence(reader, argv[i]) && ok;
        }
    }

    UnmapViewOfFile(view);
    CloseHandle(mapping);

    if (!ok) {
        printf("\nCandidate stability regression FAILED.\n");
        return 1;
    }
    printf("\nCandidate stability regression passed.\n");
    return 0;
}
