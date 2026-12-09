// dll/pinyin_engine.h — PinyinEngine (从 main.cpp 提取, 适配 DLL)
// 核心拼音搜索引擎: 字典查询 + DP分词 + 自学习
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <fstream>
#include <algorithm>
#include "dict_client.h"
#include "input_session.h"
#include "candidate_assembler.h"
#include "candidate_meta.h"
#include "composition_controller.h"
#include "context_model.h"
#include "high_speed_input_guard.h"
#include "lattice_decoder.h"
#include "syllable_graph.h"
#include "../shared/pinyin_settings.h"
#include "../shared/double_pinyin.h"
#include "../shared/utf_utils.h"
#include "../shared/pinyin_syllables.h"
#include "../shared/runtime_paths.h"

extern HINSTANCE g_hDllInst;

class PinyinEngine {
public:
    using UserDict = std::unordered_map<std::string,
        std::vector<std::pair<std::string, int>>>;

    DictClient m_dict;
    UserDict m_userDict;
    UserDict m_userDictPersisted;
    // InputSession is the single source of truth for raw input, cursor,
    // explicit boundaries, display projection and generation.
    InputSession m_session;
    // Derived canonical full-pinyin key used for dictionary lookup and learning.
    std::string m_lookupKey;
    std::vector<CandidateMeta> m_candidates;
    int m_pageIndex = 0;
    bool m_userDictDirty = false;
    static constexpr int USER_WEIGHT_INITIAL = 1000;
    static constexpr int USER_WEIGHT_INCREMENT = 1000;
    static constexpr int USER_WEIGHT_MAX = 100000;
    static constexpr int USER_WEIGHT_LEGACY_MAX = 4000;
    static constexpr int USER_WEIGHT_DECAY_DIVISOR = 4;
    PinyinSettings* m_pSettings = nullptr;
    // Per-keystroke cache: avoids redundant IPC queries for same syllable
    std::unordered_map<std::string, std::vector<DictClient::Entry>> m_sylCache;
    // High-speed degradation is candidate-only: the session/display projection
    // always updates first, and this guard decides whether the expensive
    // dictionary/lattice/context pass can be skipped this keystroke.
    HighSpeedInputGuard m_highSpeedGuard{HighSpeedInputConfig{false}};
    bool m_highSpeedDegraded = false;
    bool m_candidateResultsStale = false;

    static HighSpeedInputConfig MakeHighSpeedConfig(const PinyinSettings* p) {
        HighSpeedInputConfig config;
        if (!p) {
            config.enabled = false;
            return config;
        }
        const PinyinSettings::HighSpeedConfigValues values =
            p->effectiveHighSpeedConfig();
        config.enabled = values.enabled;
        config.lengthThreshold = values.lengthThreshold;
        config.windowSize = values.windowSize;
        config.inputDecisionCount = values.inputDecisionCount;
        config.backspaceDecisionCount = values.backspaceDecisionCount;
        config.frequencyThresholdMs = values.frequencyThresholdMs;
        config.backspaceFrequencyThresholdMs =
            values.backspaceFrequencyThresholdMs;
        config.inputResumeDelayMs = values.inputResumeDelayMs;
        config.backspaceResumeDelayMs = values.backspaceResumeDelayMs;
        return config;
    }

    void setSettings(PinyinSettings* p) {
        const bool modeChanged =
            !p ||
            m_session.inputMode() != p->inputMode ||
            m_session.doublePinyinScheme() != p->doublePinyinScheme;
        m_pSettings = p;
        if (m_pSettings) {
            m_session.setInputMode(m_pSettings->inputMode, m_pSettings->doublePinyinScheme);
            m_highSpeedGuard.setConfig(MakeHighSpeedConfig(m_pSettings));
            if (modeChanged && m_session.hasInput()) UpdateCandidatesFromEdit();
        } else {
            m_highSpeedGuard.setConfig(MakeHighSpeedConfig(nullptr));
            m_highSpeedDegraded = false;
            m_candidateResultsStale = false;
        }
    }

    InputSession& session() { return m_session; }
    const InputSession& session() const { return m_session; }

    bool hasInput() const { return m_session.hasInput(); }
    std::string rawInput() const { return m_session.rawInput(); }
    size_t rawCursor() const { return m_session.rawCursor(); }
    size_t displayCursorOffset() const { return m_session.displayCursorOffset(); }
    uint64_t generation() const { return m_session.generation(); }
    uint64_t commitGeneration() const { return m_session.commitGeneration(); }

    int getPageSize() const {
        if (m_pSettings) {
            int cnt = m_pSettings->candidateCount;
            return (cnt >= 3 && cnt <= 9) ? cnt : 5;
        }
        return 5;
    }

    void init() {
        m_dict.init();
        loadUserDict();
    }

    bool reloadSettings() {
        if (!m_pSettings) return false;
        PinyinSettings loaded;
        pinyin_paths::EnsurePinyinDataDirectoriesW();
        const std::string path = pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinSettingsPathW());
        if (!loaded.loadFromFile(path)) return false;
        *m_pSettings = loaded;
        m_session.setInputMode(m_pSettings->inputMode, m_pSettings->doublePinyinScheme);
        m_highSpeedGuard.setConfig(MakeHighSpeedConfig(m_pSettings));
        clear();
        return true;
    }

    void shutdown() {
        m_dict.shutdown();
    }

    static bool readUserDictFile(const std::string& path, UserDict& out) {
        out.clear();
        std::ifstream fin(path);
        if (!fin.is_open()) return false;

        bool v2Format = false;
        int loaded = 0;
        std::string line;
        while (std::getline(fin, line)) {
            if (line.empty()) continue;
            if (line[0] == '#') {
                if (line.find("user dictionary v2") != std::string::npos)
                    v2Format = true;
                continue;
            }

            const size_t t1 = line.find('\t');
            const size_t t2 = line.find('\t', t1 + 1);
            if (t1 == std::string::npos || t2 == std::string::npos) continue;
            const std::string key = line.substr(0, t1);
            const std::string word = line.substr(t1 + 1, t2 - t1 - 1);
            int weight = 0;
            try { weight = std::stoi(line.substr(t2 + 1)); } catch (...) { continue; }
            if (key.empty() || word.empty() || weight <= 0) continue;

            const int cap = v2Format ? USER_WEIGHT_MAX : USER_WEIGHT_LEGACY_MAX;
            weight = std::clamp(weight, 1, cap);
            auto& entries = out[key];
            auto existing = std::find_if(entries.begin(), entries.end(),
                [&word](const auto& e) { return e.first == word; });
            if (existing == entries.end()) entries.push_back({word, weight});
            else existing->second = (std::max)(existing->second, weight);
            ++loaded;
        }
        return loaded > 0;
    }

    void loadUserDict() {
        // A failed deferred save must not be discarded when TSF reactivates
        // the same engine instance.
        if (m_userDictDirty) return;

        pinyin_paths::EnsurePinyinDataDirectoriesW();
        const std::wstring runtimeDir = pinyin_paths::GetPinyinDataDirectoryW();
        const std::string userDictPath = pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinUserDictPathW());
        const std::string tempDictPath = pinyin_paths::Utf8FromWide(pinyin_paths::JoinPath(runtimeDir, L"user.dict.tmp"));
        UserDict loaded;
        if (!readUserDictFile(userDictPath, loaded)) {
            readUserDictFile(tempDictPath, loaded);
        }
        m_userDict = std::move(loaded);
        normalizeUserDict();
        m_userDictPersisted = m_userDict;
        m_userDictDirty = false;
    }

    static void addUserWeightDelta(UserDict& dict, const std::string& key,
                                   const std::string& word, int delta) {
        if (key.empty() || word.empty() || delta == 0) return;
        auto& entries = dict[key];
        auto existing = std::find_if(entries.begin(), entries.end(),
            [&word](const auto& entry) { return entry.first == word; });
        const int oldWeight = existing == entries.end() ? 0 : existing->second;
        const int newWeight = std::clamp(oldWeight + delta, 0, USER_WEIGHT_MAX);
        if (newWeight <= 0) {
            if (existing != entries.end()) entries.erase(existing);
            if (entries.empty()) dict.erase(key);
            return;
        }
        if (existing == entries.end()) entries.push_back({word, newWeight});
        else existing->second = newWeight;
    }

    static void normalizeUserEntries(std::vector<std::pair<std::string, int>>& entries) {
        std::unordered_map<std::string, int> merged;
        merged.reserve(entries.size());
        for (const auto& entry : entries) {
            if (entry.first.empty() || entry.second <= 0) continue;
            int& weight = merged[entry.first];
            weight = (std::max)(weight, std::min(entry.second, USER_WEIGHT_MAX));
        }
        entries.clear();
        entries.reserve(merged.size());
        for (const auto& entry : merged) entries.push_back(entry);
        std::sort(entries.begin(), entries.end(),
            [](const auto& a, const auto& b) {
                if (a.second != b.second) return a.second > b.second;
                return a.first < b.first;
            });
    }

    static void normalizeUserMap(UserDict& dict) {
        for (auto it = dict.begin(); it != dict.end(); ) {
            normalizeUserEntries(it->second);
            if (it->second.empty()) it = dict.erase(it);
            else ++it;
        }
    }

    void normalizeUserDict() {
        normalizeUserMap(m_userDict);
    }

    void saveUserDict() {
        if (!m_userDictDirty) return;
        pinyin_paths::EnsurePinyinDataDirectoriesW();
        const std::wstring runtimeDir = pinyin_paths::GetPinyinDataDirectoryW();
        const std::string mainPath = pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinUserDictPathW());
        const std::string tempPath = pinyin_paths::Utf8FromWide(pinyin_paths::JoinPath(runtimeDir, L"user.dict.")) +
            std::to_string(GetCurrentProcessId()) + "." +
            std::to_string(GetCurrentThreadId()) + ".tmp";

        // All injected TSF processes and all interactive sessions share this
        // ProgramData file. An exclusive lock file serializes the whole
        // read-merge-write transaction without relying on session-local names.
        const std::wstring lockPath = pinyin_paths::JoinPath(runtimeDir, L"user.dict.lock");
        HANDLE saveLock = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 40 && saveLock == INVALID_HANDLE_VALUE; ++attempt) {
            saveLock = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (saveLock == INVALID_HANDLE_VALUE) Sleep(50);
        }
        if (saveLock == INVALID_HANDLE_VALUE) return;

        UserDict merged;
        if (!readUserDictFile(mainPath, merged)) {
            readUserDictFile(pinyin_paths::Utf8FromWide(pinyin_paths::JoinPath(runtimeDir, L"user.dict.tmp")), merged);
        }

        // Apply this process's net changes to the latest on-disk state. This
        // preserves learning from other app processes while allowing decays
        // and repeated selections to remain additive instead of being reset
        // by a whole-file max() merge.
        for (const auto& kv : m_userDict) {
            for (const auto& entry : kv.second) {
                const auto baseIt = m_userDictPersisted.find(kv.first);
                int baseWeight = 0;
                if (baseIt != m_userDictPersisted.end()) {
                    const auto& baseEntries = baseIt->second;
                    auto found = std::find_if(baseEntries.begin(), baseEntries.end(),
                        [&entry](const auto& base) { return base.first == entry.first; });
                    if (found != baseEntries.end()) baseWeight = found->second;
                }
                addUserWeightDelta(merged, kv.first, entry.first,
                                   entry.second - baseWeight);
            }
        }
        for (const auto& kv : m_userDictPersisted) {
            const auto currentIt = m_userDict.find(kv.first);
            for (const auto& base : kv.second) {
                bool stillPresent = false;
                if (currentIt != m_userDict.end()) {
                    stillPresent = std::any_of(currentIt->second.begin(), currentIt->second.end(),
                        [&base](const auto& current) { return current.first == base.first; });
                }
                if (!stillPresent) addUserWeightDelta(merged, kv.first, base.first, -base.second);
            }
        }

        normalizeUserMap(merged);

        bool writeOk = false;
        {
            std::ofstream fout(tempPath, std::ios::trunc);
            if (fout.is_open()) {
                fout << "# PinyinIME user dictionary v2 - pinyin\tword\tweight\n";
                std::vector<std::string> keys;
                keys.reserve(merged.size());
                for (const auto& kv : merged) keys.push_back(kv.first);
                std::sort(keys.begin(), keys.end());
                for (const auto& key : keys) {
                    const auto it = merged.find(key);
                    if (it == merged.end()) continue;
                    for (const auto& entry : it->second) {
                        fout << key << "\t" << entry.first << "\t"
                             << entry.second << "\n";
                    }
                }
                writeOk = fout.good();
            }
        }

        if (writeOk) {
            writeOk = MoveFileExA(tempPath.c_str(), mainPath.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
        }
        if (!writeOk) {
            DeleteFileA(tempPath.c_str());
        } else {
            m_userDict = merged;
            m_userDictPersisted = merged;
            m_userDictDirty = false;
        }

        CloseHandle(saveLock);
    }

    void reinforceUserCandidate(const std::string& key, const std::string& word) {
        if (key.empty() || word.empty()) return;
        auto& entries = m_userDict[key];

        auto existing = std::find_if(entries.begin(), entries.end(),
            [&word](const auto& entry) { return entry.first == word; });
        // Recent alternatives fade, but the selected word itself accumulates
        // weight across repeated selections.
        for (auto& entry : entries) {
            if (existing == entries.end() || entry.first != word)
                entry.second /= USER_WEIGHT_DECAY_DIVISOR;
        }
        entries.erase(std::remove_if(entries.begin(), entries.end(),
            [](const auto& entry) { return entry.second <= 0; }), entries.end());

        existing = std::find_if(entries.begin(), entries.end(),
            [&word](const auto& entry) { return entry.first == word; });
        if (existing == entries.end()) {
            entries.push_back({word, USER_WEIGHT_INITIAL});
        } else {
            existing->second = std::min(USER_WEIGHT_MAX,
                existing->second + USER_WEIGHT_INCREMENT);
        }
        normalizeUserEntries(entries);
        m_userDictDirty = true;
    }
    void clear() {
        m_session.clear();
        m_lookupKey.clear();
        m_candidates.clear();
        m_pageIndex = 0;
        m_highSpeedGuard.reset();
        m_highSpeedDegraded = false;
        m_candidateResultsStale = false;
    }

    std::string displayBuffer() const {
        return m_session.displayText();
    }

    enum class EditKind { Input, Backspace };

    void addChar(char c) {
        if (!m_session.insert(c)) return;
        HandleEditEvent(EditKind::Input);
    }

    void backspace() {
        if (!m_session.backspace()) return;
        HandleEditEvent(EditKind::Backspace);
    }

    void deleteForward() {
        if (!m_session.deleteForward()) return;
        HandleEditEvent(EditKind::Backspace);
    }

    bool insertBoundary() {
        if (!m_session.insertBoundary()) return false;
        CancelHighSpeedDegradation();
        updateCandidates();
        return true;
    }

    // Candidate refresh after a pause. Returns true when a full recompute ran.
    bool ResumeHighSpeedDeferredCandidates() {
        if (!m_highSpeedDegraded) return false;
        if (!m_highSpeedGuard.tryResume(NowMs())) return false;
        m_highSpeedDegraded = false;
        if (m_candidateResultsStale && m_session.hasInput()) {
            updateCandidates();
            return true;
        }
        m_candidateResultsStale = false;
        return false;
    }

    void CancelHighSpeedDegradation() {
        m_highSpeedGuard.reset();
        m_highSpeedDegraded = false;
        m_candidateResultsStale = false;
    }

    // A normal (non-edit) candidate refresh, e.g. settings reload or partial
    // commit, supersedes any in-flight pause restore.
    void CancelPendingHighSpeedResume() {
        if (m_highSpeedDegraded) {
            m_highSpeedGuard.reset();
            m_highSpeedDegraded = false;
            m_candidateResultsStale = false;
        }
    }

    // Any explicit candidate action (space/number/punctuation/click) must not
    // use a page computed for an earlier composition. This bypasses the pause
    // timer and performs a full refresh immediately.
    bool ForceResumeHighSpeedCandidates() {
        if (!m_highSpeedDegraded) return false;
        m_highSpeedGuard.reset();
        m_highSpeedDegraded = false;
        m_candidateResultsStale = false;
        if (m_session.hasInput()) updateCandidates();
        return true;
    }

    bool IsHighSpeedDegraded() const { return m_highSpeedDegraded; }
    bool HasStaleCandidateResults() const { return m_candidateResultsStale; }
    int PendingHighSpeedResumeMs() const {
        return m_highSpeedDegraded ? m_highSpeedGuard.pendingResumeMs(NowMs()) : 0;
    }

    static std::int64_t NowMs() {
        return static_cast<std::int64_t>(GetTickCount64());
    }

    bool moveLeft() { return m_session.moveLeft(); }
    bool moveRight() { return m_session.moveRight(); }

    std::string encodeWithExplicitBoundaries() const {
        return m_session.encodeWithExplicitBoundaries();
    }

    std::vector<std::pair<std::string,int>> getTopCandidates(const std::string& syl, int n) {
        m_dict.trySwapBackground();
        std::vector<std::pair<std::string,int>> result;
        std::unordered_set<std::string> seen;

        // Learned entries are stored separately from dictionary frequencies and
        // deliberately lead the list. This makes a recent user choice affect
        // both segmentation and the final candidate order.
        auto uit = m_userDict.find(syl);
        if (uit != m_userDict.end()) {
            for (const auto& entry : uit->second) {
                if (seen.insert(entry.first).second) result.push_back(entry);
            }
        }

        auto cacheIt = m_sylCache.find(syl);
        if (cacheIt != m_sylCache.end()) {
            for (const auto& entry : cacheIt->second) {
                if (seen.insert(entry.word).second) result.push_back({entry.word, entry.freq});
            }
        } else {
            auto entries = m_dict.find(syl);
            m_sylCache[syl] = entries;
            for (const auto& entry : entries) {
                if (seen.insert(entry.word).second) result.push_back({entry.word, entry.freq});
            }
        }

        if (n > 0 && static_cast<int>(result.size()) > n) result.resize(n);
        return result;
    }
    struct Segmentation {
        std::vector<std::string> sylls;
        int totalFreq = 0, minFreq = 0, count = 0;
    };

    std::vector<Segmentation> segmentPinyin(const std::string& buf) {
        int n = (int)buf.size();
        std::vector<std::vector<Segmentation>> dp(n + 1);
        dp[0].push_back({{}, 0, 99999, 0});
        for (int i = 0; i < n; i++) {
            if (dp[i].empty()) continue;
            for (int len = 1; len <= 6 && i + len <= n; len++) {
                std::string syl = buf.substr(i, len);
                if (!pinyin_syllables::IsSyllable(syl)) continue;
                int topFreq = 0;
                auto cands = getTopCandidates(syl, 1);
                topFreq = (!cands.empty()) ? cands[0].second : 1;
                for (auto& seg : dp[i]) {
                    Segmentation ns = seg;
                    ns.sylls.push_back(syl);
                    ns.totalFreq += topFreq;
                    ns.minFreq = (std::min)(seg.minFreq, topFreq);
                    ns.count = seg.count + 1;
                    dp[i + len].push_back(ns);
                }
            }
            if (dp[i].size() > 20) {
                std::sort(dp[i].begin(), dp[i].end(), [](const Segmentation& a, const Segmentation& b) {
                    // Primary: total frequency (prefer commonly-used syllables overall)
                    if (a.totalFreq != b.totalFreq) return a.totalFreq > b.totalFreq;
                    // Secondary: worst syllable frequency (break ties)
                    if (a.minFreq != b.minFreq) return a.minFreq > b.minFreq;
                    return a.count < b.count;
                });
                dp[i].resize(20);
            }
        }
        auto& full = dp[n];
        std::sort(full.begin(), full.end(), [](const Segmentation& a, const Segmentation& b) {
            if (a.totalFreq != b.totalFreq) return a.totalFreq > b.totalFreq;
            if (a.minFreq != b.minFreq) return a.minFreq > b.minFreq;
            return a.count < b.count;
        });
        if (full.size() > 24) full.resize(24);
        return full;
    }

    std::vector<std::pair<std::string,int>> genCombinedCandidates(const std::vector<Segmentation>& segs) {
        std::vector<std::pair<std::string,int>> result;
        std::unordered_set<std::string> seen;
        for (auto& seg : segs) {
            if (seg.sylls.empty()) continue;
            std::vector<std::vector<std::pair<std::string,int>>> perSyl;
            for (auto& syl : seg.sylls) {
                auto cands = getTopCandidates(syl, 5);
                if (cands.empty()) cands.push_back({syl, 1});
                perSyl.push_back(cands);
            }
            {   // Top-1 for each syllable
                std::string combined; int sumFreq = 0;
                for (size_t k = 0; k < perSyl.size(); k++) { combined += perSyl[k][0].first; sumFreq += perSyl[k][0].second; }
                // Use totalFreq directly — don't divide by count (penalizes longer correct results)
                if (seen.insert(combined).second) result.push_back({combined, sumFreq});
            }
            for (size_t v = 0; v < perSyl.size() && result.size() < 60; v++) {
                for (int ci = 1; ci < (int)perSyl[v].size() && ci <= 3; ci++) {
                    std::string combined; int sumFreq = 0;
                    for (size_t k = 0; k < perSyl.size(); k++) { int pick = (k == v) ? ci : 0; combined += perSyl[k][pick].first; sumFreq += perSyl[k][pick].second; }
                    if (seen.insert(combined).second) result.push_back({combined, sumFreq});
                }
            }
            // Two-syllable variants: try alternative for TWO syllables at once
            // characters need non-top-1 candidates to form the desired word.
            for (size_t v1 = 0; v1 < perSyl.size(); v1++) {
                for (size_t v2 = v1 + 1; v2 < perSyl.size(); v2++) {
                    for (int c1 = 1; c1 < (int)perSyl[v1].size() && c1 <= 3; c1++) {
                        for (int c2 = 1; c2 < (int)perSyl[v2].size() && c2 <= 3; c2++) {
                            std::string combined; int sumFreq = 0;
                            for (size_t k = 0; k < perSyl.size(); k++) {
                                int pick = 0;
                                if (k == v1) pick = c1;
                                else if (k == v2) pick = c2;
                                combined += perSyl[k][pick].first;
                                sumFreq += perSyl[k][pick].second;
                            }
                            if (seen.insert(combined).second) result.push_back({combined, sumFreq});
                        }
                    }
                }
            }
            // Boost: if first 2-3 syllables' concatenated pinyin matches
            // a known dict entry, boost ONLY combinations starting with
            if (seg.sylls.size() >= 2) {
                std::string pyPrefix;
                for (size_t si = 0; si < seg.sylls.size() && si < 3; ++si) {
                    pyPrefix += seg.sylls[si];
                    if (si >= 1) {
                        auto de = m_dict.find(pyPrefix);
                        if (!de.empty() && !de[0].word.empty()) {
                            const std::string& dictWord = de[0].word;
                            int boost = de[0].freq;
                            for (auto& c : result) {
                                if (c.first.compare(0, dictWord.size(), dictWord) == 0) {
                                    c.second += boost;
                                }
                            }
                            break;
                        }
                    }
                }
            }
        }
        std::sort(result.begin(), result.end(), [](const auto& a, const auto& b){ return a.second > b.second; });
        if (result.size() > 50) result.resize(50);
        return result;
    }

    // Generate syllable-aware fuzzy pinyin variants for a lookup key.
    std::vector<std::string> getFuzzyVariants(const std::string& key) {
        std::vector<std::string> variants;
        if (!m_pSettings) return variants;
        const auto segments = pinyin_syllables::Segment(key);
        if (segments.empty()) return variants;

        auto rebuild = [&](std::size_t index, const std::string& replacement) {
            std::string candidate;
            candidate.reserve(key.size() + 2);
            for (std::size_t i = 0; i < segments.size(); ++i) {
                if (i == index) candidate += replacement;
                else candidate.append(key, segments[i].begin,
                                      segments[i].end - segments[i].begin);
            }
            return candidate;
        };
        auto addIfValid = [&](std::size_t index, const std::string& replacement) {
            if (replacement.empty() || !pinyin_syllables::IsSyllable(replacement)) return;
            const std::string candidate = rebuild(index, replacement);
            if (candidate != key) variants.push_back(candidate);
        };

        for (std::size_t i = 0; i < segments.size(); ++i) {
            if (!segments[i].complete) continue;
            const std::string syllable =
                key.substr(segments[i].begin, segments[i].end - segments[i].begin);

            if (m_pSettings->fuzzyZ_Zh) {
                if (syllable.rfind("zh", 0) == 0) addIfValid(i, "z" + syllable.substr(2));
                else if (syllable.rfind("z", 0) == 0) addIfValid(i, "zh" + syllable.substr(1));
            }
            if (m_pSettings->fuzzyC_Ch) {
                if (syllable.rfind("ch", 0) == 0) addIfValid(i, "c" + syllable.substr(2));
                else if (syllable.rfind("c", 0) == 0) addIfValid(i, "ch" + syllable.substr(1));
            }
            if (m_pSettings->fuzzyS_Sh) {
                if (syllable.rfind("sh", 0) == 0) addIfValid(i, "s" + syllable.substr(2));
                else if (syllable.rfind("s", 0) == 0) addIfValid(i, "sh" + syllable.substr(1));
            }
            if (m_pSettings->fuzzyN_L) {
                if (syllable.rfind("n", 0) == 0) addIfValid(i, "l" + syllable.substr(1));
                else if (syllable.rfind("l", 0) == 0) addIfValid(i, "n" + syllable.substr(1));
            }
            if (m_pSettings->fuzzyR_L) {
                if (syllable.rfind("r", 0) == 0) addIfValid(i, "l" + syllable.substr(1));
                else if (syllable.rfind("l", 0) == 0) addIfValid(i, "r" + syllable.substr(1));
            }
            if (m_pSettings->fuzzyF_H) {
                if (syllable.rfind("f", 0) == 0) addIfValid(i, "h" + syllable.substr(1));
                else if (syllable.rfind("h", 0) == 0) addIfValid(i, "f" + syllable.substr(1));
            }
            if (m_pSettings->fuzzyAn_Ang) {
                if (syllable.size() >= 3 && syllable.compare(syllable.size() - 3, 3, "ang") == 0) {
                    addIfValid(i, syllable.substr(0, syllable.size() - 1));
                } else if (syllable.size() >= 2 && syllable.compare(syllable.size() - 2, 2, "an") == 0) {
                    addIfValid(i, syllable + "g");
                }
            }
            if (m_pSettings->fuzzyEn_Eng) {
                if (syllable.size() >= 3 && syllable.compare(syllable.size() - 3, 3, "eng") == 0) {
                    addIfValid(i, syllable.substr(0, syllable.size() - 1));
                } else if (syllable.size() >= 2 && syllable.compare(syllable.size() - 2, 2, "en") == 0) {
                    addIfValid(i, syllable + "g");
                }
            }
            if (m_pSettings->fuzzyIn_Ing) {
                if (syllable.size() >= 3 && syllable.compare(syllable.size() - 3, 3, "ing") == 0) {
                    addIfValid(i, syllable.substr(0, syllable.size() - 1));
                } else if (syllable.size() >= 2 && syllable.compare(syllable.size() - 2, 2, "in") == 0) {
                    addIfValid(i, syllable + "g");
                }
            }
            if (m_pSettings->fuzzyHuang_Wang) {
                if (syllable == "huang") addIfValid(i, "wang");
                else if (syllable == "wang") addIfValid(i, "huang");
            }
        }
        // Deduplicate
        std::sort(variants.begin(), variants.end());
        variants.erase(std::unique(variants.begin(), variants.end()), variants.end());
        if (variants.size() > 32) variants.resize(32);
        return variants;
    }

    std::vector<LexiconEntry> lookupExactForLattice(const std::string& key) {
        std::unordered_map<std::string, LexiconEntry> merged;
        for (const auto& entry : m_dict.findExact(key)) {
            auto& item = merged[entry.word];
            item.word = entry.word;
            item.system_frequency =
                (std::max)(item.system_frequency, static_cast<std::int64_t>(entry.freq));
        }
        auto userIt = m_userDict.find(key);
        if (userIt != m_userDict.end()) {
            for (const auto& entry : userIt->second) {
                auto& item = merged[entry.first];
                item.word = entry.first;
                item.user_frequency =
                    (std::max)(item.user_frequency, static_cast<std::int64_t>(entry.second));
            }
        }
        std::vector<LexiconEntry> result;
        result.reserve(merged.size());
        for (auto& kv : merged) {
            result.push_back(std::move(kv.second));
        }
        return result;
    }

    void UpdateCandidatesFromEdit() {
        // A full pass supersedes a pending pause restore; otherwise an old
        // timer could fire after commit and rebuild candidates unexpectedly.
        // Keep the current event's measured window: after a below-threshold
        // recovery, the next event may legitimately begin a new burst.
        m_highSpeedDegraded = false;
        m_candidateResultsStale = false;
        m_dict.trySwapBackground();  // 检查后台词库是否加载完成
        m_candidates.clear();
        m_sylCache.clear();  // Reset per-keystroke syllable cache
        m_pageIndex = 0;
        if (!m_session.hasInput()) {
            m_lookupKey.clear();
            return;
        }

        m_lookupKey.clear();
        if (m_pSettings && m_pSettings->inputMode == InputMode::DoublePinyin) {
            // Double-pinyin mode is strict: never fall back to treating the
            // raw scheme code as full pinyin.
            if (!DoublePinyin::TryDecodeBest(
                    m_session.encodeWithExplicitBoundaries(),
                    m_pSettings->doublePinyinScheme, m_lookupKey)) {
                return;
            }
        } else {
            m_lookupKey = DoublePinyin::NormalizeFullPinyin(m_session.rawInput());
        }
        if (m_lookupKey.empty()) return;
        const std::string& lookup = m_lookupKey;

        // The IPC service returns results in exact-first-then-prefix order
        // (BinaryDictReader::query). We preserve that order — don't re-sort
        // by frequency or prefix results with higher freq would overtake
        // exact matches (e.g. "年" from "nian" before "你" for "ni").
        std::unordered_set<std::string> seen;
        std::vector<std::pair<std::string,int>> dictVec;

        // 1. Learned choices for this exact pinyin key lead the page. Their
        // weight is independent from dictionary frequency, so it cannot be
        // drowned out by a large system-dictionary score.
        auto uit = m_userDict.find(lookup);
        if (uit != m_userDict.end()) {
            for (const auto& entry : uit->second) {
                if (seen.insert(entry.first).second)
                    dictVec.push_back({entry.first, entry.second});
            }
        }

        // 2. Exact + prefix dictionary lookup. Already-learned words are
        // skipped here but remain represented by the higher-priority entry
        // above, so learning an existing dictionary word now actually works.
        DictClient::MixedQuery mixed;
        if (m_pSettings && m_pSettings->mixedChineseEnglishInput) {
            mixed.enabled = true;
            mixed.scheme = m_pSettings->inputMode == InputMode::DoublePinyin
                ? static_cast<uint32_t>(m_pSettings->doublePinyinScheme)
                : IPC_SCHEME_FULL_PINYIN;
            mixed.rawSchemeKey = m_session.encodeWithExplicitBoundaries();
            if (m_pSettings->inputMode == InputMode::FullPinyin) {
                mixed.rawSchemeKey = DoublePinyin::NormalizeFullPinyin(mixed.rawSchemeKey);
            }
        }
        auto entries = m_dict.find(lookup, mixed);
        for (const auto& entry : entries) {
            if (seen.insert(entry.word).second)
                dictVec.push_back({entry.word, entry.freq});
        }

        // 3. Fuzzy pinyin variants — penalized, appended at end
        auto fuzzyVariants = getFuzzyVariants(lookup);
        for (auto& fv : fuzzyVariants) {
            auto fe = m_dict.find(fv);
            for (auto& p : fe) {
                if (seen.insert(p.word).second)
                    dictVec.push_back({p.word, (std::max)(1, p.freq / 3)});
            }
        }

        // 4. Sentence composition for long or otherwise unproductive queries.
        // Compose scores are internal ordering hints, not real dictionary
        // frequencies, so they must not replace normal candidate frequencies.
        if (lookup.size() >= 8 || dictVec.empty()) {
            auto composed = m_dict.compose(lookup);
            std::stable_sort(composed.begin(), composed.end(),
                [](const auto& a, const auto& b) { return a.freq > b.freq; });
            for (auto& p : composed) {
                if (seen.insert(p.word).second)
                    dictVec.push_back({p.word, 1});
            }
        }

        // 5. DP segmentation combinations (appended after all dict results)
        std::vector<std::pair<std::string,int>> dpVec;
        if (lookup.size() >= 3) {
            auto segs = segmentPinyin(lookup);
            if (!segs.empty()) {
                auto combined = genCombinedCandidates(segs);
                for (auto& c : combined) {
                    if (seen.insert(c.first).second)
                        dpVec.push_back(c);
                }
            }
        }

        // Decoder + lattice path: generate structured full-sentence and prefix
        // candidates before appending legacy fallback candidates.
        const bool raw_aligned =
            !m_pSettings || m_pSettings->inputMode != InputMode::DoublePinyin;
        const SyllableGraph graph = SyllableGraph::Build(
            lookup,
            m_session.rawInput().size(),
            m_session.explicitBoundaries(),
            raw_aligned);
        LatticeResult lattice = LatticeDecoder::Decode(
            graph,
            24,
            64,
            [this](const std::string& key) {
                return lookupExactForLattice(key);
            });

        std::vector<CandidateMeta> fallback;
        fallback.reserve(dictVec.size() + dpVec.size());
        const std::size_t raw_length = m_session.rawInput().size();
        for (const auto& entry : dictVec) {
            fallback.push_back(CandidateAssembler::MakeFallback(
                entry.first, entry.second, raw_length));
        }
        for (const auto& entry : dpVec) {
            fallback.push_back(CandidateAssembler::MakeFallback(
                entry.first, entry.second, raw_length));
        }

        ContextModel::Apply(
            lattice.full_sentence, m_session.contextState(), m_lookupKey);
        ContextModel::Apply(
            lattice.prefixes, m_session.contextState(), m_lookupKey);
        ContextModel::Apply(
            fallback, m_session.contextState(), m_lookupKey);

        m_candidates = CandidateAssembler::Assemble(
            std::move(lattice),
            std::move(fallback),
            24,
            16,
            48);
    }

private:
    void HandleEditEvent(EditKind kind) {
        const std::size_t length = m_session.rawInput().size();
        if (!m_session.hasInput()) {
            m_lookupKey.clear();
            m_candidates.clear();
            m_pageIndex = 0;
            CancelHighSpeedDegradation();
            return;
        }

        const std::int64_t now = NowMs();
        const auto decision = m_highSpeedGuard.onEvent(
            now,
            kind == EditKind::Backspace
                ? HighSpeedInputGuard::EventKind::Backspace
                : HighSpeedInputGuard::EventKind::Input,
            length);

        if (decision.degraded) {
            m_highSpeedDegraded = true;
            m_candidateResultsStale = true;
            return;
        }

        if (m_highSpeedDegraded) {
            // Length dropped below the threshold or a slow event closed the
            // burst: recover immediately rather than waiting for the timer.
            m_highSpeedDegraded = false;
            m_candidateResultsStale = false;
            UpdateCandidatesFromEdit();
            return;
        }
        UpdateCandidatesFromEdit();
    }

public:

    void updateCandidates() {
        CancelPendingHighSpeedResume();
        UpdateCandidatesFromEdit();
    }

    std::vector<CandidateMeta> getPageCandidates() {
        std::vector<CandidateMeta> result;
        int ps = getPageSize(), start = m_pageIndex * ps;
        for (int i = start; i < start + ps && i < (int)m_candidates.size(); i++) result.push_back(m_candidates[i]);
        return result;
    }

    // Rendering-only page for degraded typing. It never feeds candidate
    // selection; explicit commit actions force a complete refresh first.
    std::vector<CandidateMeta> getDisplayCandidates() {
        std::vector<CandidateMeta> result = getPageCandidates();
        if (!result.empty() || !m_highSpeedDegraded || !m_session.hasInput()) {
            return result;
        }
        CandidateMeta placeholder;
        placeholder.text = m_session.rawInput();
        placeholder.type = CandidateType::Fallback;
        placeholder.consumed_raw = CandidateSpan{0, m_session.rawInput().size(), true};
        placeholder.consumed_syllable = placeholder.consumed_raw;
        placeholder.stable_id = MakeStableCandidateId(
            placeholder.type, placeholder.text,
            placeholder.consumed_raw, placeholder.consumed_syllable);
        result.push_back(std::move(placeholder));
        return result;
    }

    void nextPage() {
        int ps = getPageSize(), maxPage = ((int)m_candidates.size() + ps - 1) / ps - 1;
        if (maxPage < 0) maxPage = 0;
        if (m_pageIndex < maxPage) m_pageIndex++;
    }

    void prevPage() {
        if (m_pageIndex > 0) m_pageIndex--;
    }

    std::optional<CommitPlan> prepareCandidateCommit(int index) {
        const int globalIdx = m_pageIndex * getPageSize() + index;
        if (globalIdx < 0 || globalIdx >= static_cast<int>(m_candidates.size())) {
            return std::nullopt;
        }

        std::string lowerKey = m_lookupKey;
        if (lowerKey.empty()) {
            if (m_pSettings && m_pSettings->inputMode == InputMode::DoublePinyin) {
                DoublePinyin::TryDecodeBest(
                    m_session.encodeWithExplicitBoundaries(),
                    m_pSettings->doublePinyinScheme, lowerKey);
            } else {
                lowerKey = DoublePinyin::NormalizeFullPinyin(m_session.rawInput());
            }
        }
        return CompositionController::Prepare(
            m_session, lowerKey, m_candidates[globalIdx], m_candidates);
    }

    bool applyCandidateCommit(const CommitPlan& plan) {
        if (!CompositionController::Apply(m_session, plan)) {
            return false;
        }
        reinforceUserCandidate(plan.learning_key, plan.confirmed_text);

        if (plan.partial) {
            m_lookupKey.clear();
            m_candidates.clear();
            m_pageIndex = 0;
            updateCandidates();
        } else {
            m_lookupKey.clear();
            m_candidates.clear();
            m_pageIndex = 0;
        }
        return true;
    }

    std::string selectCandidate(int index) {
        int globalIdx = m_pageIndex * getPageSize() + index;
        if (globalIdx < 0 || globalIdx >= (int)m_candidates.size()) return "";
        auto& selected = m_candidates[globalIdx];
        std::string lowerKey = m_lookupKey;
        if (lowerKey.empty()) {
            if (m_pSettings && m_pSettings->inputMode == InputMode::DoublePinyin) {
                DoublePinyin::TryDecodeBest(
                    m_session.encodeWithExplicitBoundaries(),
                    m_pSettings->doublePinyinScheme, lowerKey);
            } else {
                lowerKey = DoublePinyin::NormalizeFullPinyin(m_session.rawInput());
            }
        }

        // Learning is memory-only here. Persistence is deferred to TSF
        // Deactivate, so candidate commits never perform disk I/O.
        reinforceUserCandidate(lowerKey, selected.text);

        // Committing is centralized in CPinyinTextService so normal and partial
        // commits use exactly one conversion pass.
        std::string result = selected.text;
        clear();
        return result;
    }
};
