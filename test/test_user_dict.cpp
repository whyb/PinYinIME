// User-dictionary normalization, ranking, and deferred persistence test.
#include <windows.h>
#include <cstdio>
#include <fstream>
#include <string>
#include <unordered_set>

#include "../dll/pinyin_engine.h"

HINSTANCE g_hDllInst = nullptr;

namespace {

bool Fail(const char* message) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    return false;
}

bool WriteFile(const std::string& path, const char* text) {
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) return false;
    out << text;
    out.flush();
    return out.good();
}

std::string ReadFile(const std::string& path) {
    std::ifstream in(path);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

CandidateMeta Candidate(const char* text, int frequency) {
    return CandidateAssembler::MakeFallback(text, frequency, 6);
}

}  // namespace


void TestEngineCandidateSnapshotBackspace() {
    PinyinEngine engine;
    engine.m_userDict["ni"] = {{"你", 100000}};
    engine.m_userDict["jin"] = {{"进", 80000}};
    engine.m_userDict["nijin"] = {{"你进", 100000}};
    engine.m_userDict["tian"] = {{"天", 80000}};
    engine.m_userDict["nijintian"] = {{"你今天", 100000}};
    engine.m_userDictEpoch = 1;

    engine.session().replaceRawInputForTest("nijin", 5);
    engine.updateCandidates();
    const auto before = engine.m_candidates;
    if (before.empty()) {
        std::fprintf(stderr, "FAIL: user-dict lattice produced no base candidates\n");
        std::exit(1);
    }

    engine.addChar('t');
    engine.addChar('i');
    engine.addChar('a');
    engine.addChar('n');
    for (int i = 0; i < 4; ++i) engine.backspace();

    if (engine.rawInput() != "nijin") {
        std::fprintf(stderr, "FAIL: incremental test did not restore raw input\n");
        std::exit(1);
    }
    if (engine.m_candidates.size() != before.size()) {
        std::fprintf(stderr, "FAIL: candidate snapshot size was not restored\n");
        std::exit(1);
    }
    for (std::size_t i = 0; i < before.size(); ++i) {
        if (engine.m_candidates[i].text != before[i].text ||
            engine.m_candidates[i].stable_id != before[i].stable_id) {
            std::fprintf(stderr, "FAIL: candidate snapshot order was not restored\n");
            std::exit(1);
        }
    }
}

void TestExactWordPrefixSurvivesIncrementalInput() {
    PinyinEngine engine;
    engine.m_userDict = {
        {"yin", {{"因", 900000}}},
        {"yong", {{"用", 800000}}},
        {"de", {{"的", 1000000}}},
        {"da", {{"大", 700000}}},
        {"dai", {{"带", 600000}}},
        {"ma", {{"码", 500000}}},
        {"yinyong", {{"引用", 500000}}},
        {"yinyongde", {{"引用的", 100000}}},
        {"daima", {{"代码", 400000}}},
    };
    engine.m_userDictEpoch = 1;

    const std::string typed = "yinyongdedaima";
    for (std::size_t i = 0; i < typed.size(); ++i) {
        engine.addChar(typed[i]);
        if (i + 1 < 7) continue;
        if (engine.m_candidates.empty()) {
            std::fprintf(stderr, "FAIL: no candidates at progressive prefix %s\n",
                         engine.rawInput().c_str());
            std::exit(1);
        }
        const std::string& first = engine.m_candidates.front().text;
        if (first.rfind("引用", 0) != 0 || first.rfind("因用", 0) == 0) {
            std::fprintf(stderr,
                         "FAIL: progressive prefix %s ranked %s first\n",
                         engine.rawInput().c_str(), first.c_str());
            std::exit(1);
        }
        const std::string raw = engine.rawInput();
        const char* expected = nullptr;
        if (raw == "yinyongde") expected = "引用的";
        else if (raw == "yinyongded") expected = "引用的";
        else if (raw == "yinyongdeda") expected = "引用的大";
        else if (raw == "yinyongdedai") expected = "引用的带";
        else if (raw == "yinyongdedaim") expected = "引用的带";
        else if (raw == "yinyongdedaima") expected = "引用的代码";
        const bool prefixAllowed = raw == "yinyongdedaim";
        const bool matches = expected &&
            (prefixAllowed
                ? first.rfind(expected, 0) == 0
                : first == expected);
        if (expected && !matches) {
            std::fprintf(stderr, "FAIL: progressive prefix %s ranked %s, expected %s\n",
                         raw.c_str(), first.c_str(), expected);
            std::exit(1);
        }
    }
}

void TestProgressiveCandidateDoesNotShorten() {
    PinyinEngine engine;
    engine.m_userDict = {
        {"w", {{"我", 100000}}},
        {"wo", {{"我", 100000}}},
        {"wowe", {{"我为", 100000}}},
        {"wowei", {{"我为", 100000}}},
        {"weile", {{"为了", 100000}}},
        {"woweile", {{"我为了", 100000}}},
    };
    engine.m_userDictEpoch = 1;

    std::string previous;
    const std::string keys = "woweilen";
    for (char key : keys) {
        engine.addChar(key);
        if (engine.m_candidates.empty()) {
            std::fprintf(stderr, "FAIL: no progressive candidate at %s\n",
                         engine.rawInput().c_str());
            std::exit(1);
        }
        const std::string& current = engine.m_candidates.front().text;
        if (!previous.empty() && current != previous &&
            current.size() < previous.size() &&
            previous.rfind(current, 0) == 0) {
            std::fprintf(stderr,
                         "FAIL: candidate shortened from %s to %s at %s\n",
                         previous.c_str(), current.c_str(),
                         engine.rawInput().c_str());
            std::exit(1);
        }
        previous = current;
    }
}

void ProbeLiveEngineForVerification(const char* keys) {
    PinyinEngine engine;
    engine.m_dict.init();
    if (!engine.m_dict.isReady()) {
        std::printf("live service probe skipped\n");
        return;
    }
    for (const char* p = keys; *p; ++p) {
        engine.addChar(*p);
        // The production input arrives at human key-repeat speed. A short
        // pause prevents this diagnostic from racing through IPC queries and
        // consuming replies after the client's 50 ms timeout.
        Sleep(20);
        std::printf("%s:", engine.rawInput().c_str());
        for (std::size_t i = 0; i < engine.m_candidates.size() && i < 5; ++i) {
            std::printf(" %s", engine.m_candidates[i].text.c_str());
        }
        std::printf("\n");
    }
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--probe-live") {
        ProbeLiveEngineForVerification(argc > 2 ? argv[2] : "woweilen");
        return 0;
    }

    char tempRoot[MAX_PATH]{};
    if (GetTempPathA(MAX_PATH, tempRoot) == 0) return 1;
    const std::string testRoot = std::string(tempRoot) +
        "pinyinime_user_dict_" + std::to_string(GetCurrentProcessId());
    const std::string dataDir = testRoot + "\\PinyinIME";
    if (!CreateDirectoryA(testRoot.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) return 1;
    if (!CreateDirectoryA(dataDir.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) return 1;
    if (!SetEnvironmentVariableA("ProgramData", testRoot.c_str())) return 1;
    const std::string dictPath = dataDir + "\\user.dict";

    if (!WriteFile(dictPath,
        "# legacy duplicate file\n"
        "nihao\t你好\t100\n"
        "nihao\t你好\t200\n"
        "nihao\t拟好\t50\n"
        "nihao\t拟好\t75\n"
        "wo\t我\t29569262\n")) {
        return 1;
    }

    PinyinEngine engine;
    engine.loadUserDict();
    auto it = engine.m_userDict.find("nihao");
    if (it == engine.m_userDict.end() || it->second.size() != 2)
        return Fail("duplicate rows were not collapsed");
    if (it->second[0].first != "你好" || it->second[0].second != 200)
        return Fail("duplicate weight was not merged");
    auto legacy = engine.m_userDict.find("wo");
    if (legacy == engine.m_userDict.end() || legacy->second.size() != 1 ||
        legacy->second[0].second != PinyinEngine::USER_WEIGHT_LEGACY_MAX) {
        return Fail("legacy weight was not migrated");
    }

    WIN32_FILE_ATTRIBUTE_DATA before{};
    if (!GetFileAttributesExA(dictPath.c_str(), GetFileExInfoStandard, &before))
        return Fail("could not inspect dictionary before learning");

    for (int i = 0; i < 40; ++i) {
        engine.m_lookupKey = "nihao";
        engine.m_candidates = {
            Candidate("你好", 200),
            Candidate("拟好", 75),
        };
        if (engine.selectCandidate(i % 2).empty())
            return Fail("selection failed");
    }

    WIN32_FILE_ATTRIBUTE_DATA after{};
    if (!GetFileAttributesExA(dictPath.c_str(), GetFileExInfoStandard, &after))
        return Fail("could not inspect dictionary after learning");
    if (before.ftLastWriteTime.dwLowDateTime != after.ftLastWriteTime.dwLowDateTime ||
        before.ftLastWriteTime.dwHighDateTime != after.ftLastWriteTime.dwHighDateTime) {
        return Fail("candidate selection wrote the dictionary in real time");
    }

    auto learned = engine.m_userDict.find("nihao");
    if (learned == engine.m_userDict.end() || learned->second.size() != 2)
        return Fail("learning created duplicate entries");
    for (size_t i = 0; i < learned->second.size(); ++i) {
        for (size_t j = i + 1; j < learned->second.size(); ++j) {
            if (learned->second[i].first == learned->second[j].first)
                return Fail("learned word appears more than once");
        }
    }
    if (!engine.m_userDictDirty)
        return Fail("learning did not mark the dictionary dirty");

    engine.saveUserDict();
    const std::string saved = ReadFile(dictPath);
    std::ifstream lines(dictPath);
    std::unordered_set<std::string> unique;
    std::string line;
    int dataLines = 0;
    while (std::getline(lines, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t t1 = line.find('\t');
        const size_t t2 = line.find('\t', t1 + 1);
        if (t1 == std::string::npos || t2 == std::string::npos) continue;
        const std::string key = line.substr(0, t1) + "\t" + line.substr(t1 + 1, t2 - t1 - 1);
        if (!unique.insert(key).second) return Fail("saved file still contains duplicates");
        ++dataLines;
    }
    if (dataLines != 3 || saved.find("# PinyinIME user dictionary v2") == std::string::npos)
        return Fail("saved dictionary format is incorrect");

    lines.close();

    auto weightOf = [](const PinyinEngine& value, const char* word) {
        auto keyIt = value.m_userDict.find("nihao");
        if (keyIt == value.m_userDict.end()) return 0;
        for (const auto& entry : keyIt->second) {
            if (entry.first == word) return entry.second;
        }
        return 0;
    };
    const int baselineWeight = weightOf(engine, "你好");

    // Two app processes may learn the same candidate from the same snapshot.
    // Net deltas must both survive sequential deferred saves.
    PinyinEngine first;
    PinyinEngine second;
    first.loadUserDict();
    second.loadUserDict();
    first.m_lookupKey = second.m_lookupKey = "nihao";
    first.m_candidates = {
        Candidate("你好", 200),
        Candidate("拟好", 75),
    };
    second.m_candidates = first.m_candidates;
    first.selectCandidate(0);
    second.selectCandidate(0);
    first.saveUserDict();
    second.saveUserDict();

    PinyinEngine repeated;
    repeated.loadUserDict();
    const int repeatBaseline = weightOf(repeated, "你好");
    for (int i = 0; i < 3; ++i) {
        repeated.m_lookupKey = "nihao";
        repeated.m_candidates = {
            Candidate("你好", 200),
            Candidate("拟好", 75),
        };
        repeated.selectCandidate(0);
    }
    if (weightOf(repeated, "你好") != repeatBaseline + 3000)
        return Fail("repeated selection did not accumulate weight");

    PinyinEngine merged;
    merged.loadUserDict();
    const int mergedWeight = weightOf(merged, "你好");
    if (mergedWeight != baselineWeight + 2000) {
        std::fprintf(stderr, "baseline=%d merged=%d expected=%d\n",
                     baselineWeight, mergedWeight, baselineWeight + 2000);
        return Fail("concurrent learned weights were not merged");
    }

    TestEngineCandidateSnapshotBackspace();
    TestExactWordPrefixSurvivesIncrementalInput();
    TestProgressiveCandidateDoesNotShorten();

    PinyinEngine partial;
    partial.m_lookupKey = "nijintian";
    partial.session().replaceRawInputForTest("nijintian", 9);
    CandidateMeta selected;
    selected.text = "你进";
    selected.type = CandidateType::Prefix;
    selected.consumed_raw = {0, 5, true};
    selected.consumed_syllable = {0, 2, true};
    selected.score.path_score = 20.0;
    selected.score.total_score = 20.0;
    selected.score.token_count = 1;
    selected.stable_id = MakeStableCandidateId(
        selected.type, selected.text, selected.consumed_raw, selected.consumed_syllable);
    partial.m_candidates = {selected};
    const auto plan = partial.prepareCandidateCommit(0);
    if (!plan || !plan->partial || plan->learning_key != "nijin") {
        return Fail("partial commit plan did not use consumed raw span for learning key");
    }
    if (!partial.applyCandidateCommit(*plan)) {
        return Fail("partial candidate commit failed");
    }
    auto partialLearned = partial.m_userDict.find("nijin");
    if (partialLearned == partial.m_userDict.end() ||
        partialLearned->second.empty() ||
        partialLearned->second[0].first != "你进") {
        return Fail("partial commit did not learn nijin -> 你进");
    }
    auto wrongLearning = partial.m_userDict.find("nijintian");
    if (wrongLearning != partial.m_userDict.end()) {
        for (const auto& entry : wrongLearning->second) {
            if (entry.first == "你进") {
                return Fail("partial commit incorrectly learned full composition key");
            }
        }
    }
    if (partial.rawInput() != "tian") {
        return Fail("partial commit did not preserve pending suffix");
    }

    DeleteFileA(dictPath.c_str());
    DeleteFileA((dataDir + "\\user.dict.lock").c_str());
    RemoveDirectoryA(dataDir.c_str());
    RemoveDirectoryA(testRoot.c_str());

    std::printf("All user dictionary tests passed\n");
    return 0;
}
