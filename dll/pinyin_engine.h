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
#include <deque>
#include <list>
#include <iterator>
#include <set>
#include <algorithm>
#include "dict_client.h"
#include "input_session.h"
#include "candidate_assembler.h"
#include "candidate_meta.h"
#include "composition_controller.h"
#include "context_model.h"
#include "lattice_decoder.h"
#include "incremental_decoder.h"
#include "syllable_graph.h"
#include "symbols_v_repository.h"
#include "smart_candidate_decorator.h"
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
    std::uint64_t m_userDictEpoch = 0;
    bool m_dictQueriesSucceeded = true;
    IncrementalDecoder m_incrementalDecoder;
    // InputSession is the single source of truth for raw input, cursor,
    // explicit boundaries, display projection and generation.
    InputSession m_session;
    // Derived canonical full-pinyin key used for dictionary lookup and learning.
    std::string m_lookupKey;
    std::vector<CandidateMeta> m_candidates;
    int m_pageIndex = 0;
    const SymbolsVRepository* m_symbolsV = nullptr;
    const SmartCandidateDecorator* m_smartCandidates = nullptr;
    bool m_vModeCandidates = false;
    bool m_userDictDirty = false;
    static constexpr int USER_WEIGHT_INITIAL = 1000;
    static constexpr int USER_WEIGHT_INCREMENT = 1000;
    static constexpr int USER_WEIGHT_MAX = 100000;
    static constexpr int USER_WEIGHT_LEGACY_MAX = 4000;
    static constexpr int USER_WEIGHT_DECAY_DIVISOR = 4;
    PinyinSettings* m_pSettings = nullptr;
    std::uint32_t m_appliedPolicyBits = 0;
    int m_appliedCandidateCount = 5;
    struct SyllableCacheStats {
        std::uint64_t hits = 0;
        std::uint64_t misses = 0;
        std::uint64_t revalidations = 0;
        std::uint64_t stale_hits = 0;
        std::uint64_t stores = 0;
        std::uint64_t rejected_failures = 0;
        std::uint64_t evictions = 0;
        std::uint64_t clears = 0;
        std::size_t entries = 0;
        std::size_t bytes = 0;
    };
    struct SyllableCacheEntry {
        std::vector<DictClient::Entry> entries;
        std::uint64_t queryEpoch = 0;
        std::size_t bytes = 0;
        std::list<std::string>::iterator lru;
    };
    // Engine-local, cross-session cache for canonical syllable lookups.
    // User-dictionary entries are merged at query time and are not cached here.
    std::unordered_map<std::string, SyllableCacheEntry> m_sylCache;
    std::list<std::string> m_sylCacheLru;
    std::size_t m_sylCacheBytes = 0;
    std::uint64_t m_sylCacheFailedEpoch = 0;
    SyllableCacheStats m_sylCacheStats;
    static constexpr std::size_t SYLLABLE_CACHE_MAX_ENTRIES = 2048;
    static constexpr std::size_t SYLLABLE_CACHE_MAX_BYTES = 4 * 1024 * 1024;
    // Bounded exact-input candidate snapshots for fast Backspace restore.
    std::unordered_map<std::string, std::vector<CandidateMeta>> m_candidateCache;
    std::deque<std::string> m_candidateCacheOrder;
    static constexpr std::size_t CANDIDATE_CACHE_LIMIT = 256;
    std::string m_lastCandidateLookup;
    std::string m_lastCandidateLeadingText;
    std::size_t m_lastCandidateRawLength = 0;
    std::string m_lastStableLookup;
    std::string m_lastStableLeadingText;
    bool m_lastCandidateWasComplete = false;
    bool m_lastCandidateWasPredictive = false;
    static std::uint32_t candidatePolicyBits(const PinyinSettings* settings) {
        std::uint32_t policy = 0;
        if (!settings) return policy;
        policy |= settings->mixedChineseEnglishInput ? (1u << 0) : 0u;
        policy |= settings->fuzzyZ_Zh ? (1u << 1) : 0u;
        policy |= settings->fuzzyC_Ch ? (1u << 2) : 0u;
        policy |= settings->fuzzyS_Sh ? (1u << 3) : 0u;
        policy |= settings->fuzzyN_L ? (1u << 4) : 0u;
        policy |= settings->fuzzyF_H ? (1u << 5) : 0u;
        policy |= settings->fuzzyR_L ? (1u << 6) : 0u;
        policy |= settings->fuzzyAn_Ang ? (1u << 7) : 0u;
        policy |= settings->fuzzyEn_Eng ? (1u << 8) : 0u;
        policy |= settings->fuzzyIn_Ing ? (1u << 9) : 0u;
        policy |= settings->fuzzyHuang_Wang ? (1u << 10) : 0u;
        policy |= settings->enableVMode ? (1u << 11) : 0u;
        policy |= settings->smartCandidateEmoji ? (1u << 12) : 0u;
        policy |= settings->smartCandidateOthers ? (1u << 13) : 0u;
        return policy;
    }

    static int normalizedCandidateCount(const PinyinSettings* settings) {
        const int count = settings ? settings->candidateCount : 5;
        return (count >= 3 && count <= 9) ? count : 5;
    }

    void setSettings(PinyinSettings* p) {
        const bool modeChanged =
            !p ||
            m_session.inputMode() != p->inputMode ||
            m_session.doublePinyinScheme() != p->doublePinyinScheme;
        const std::uint32_t policyBits = candidatePolicyBits(p);
        const int candidateCount = normalizedCandidateCount(p);
        const bool policyChanged = m_appliedPolicyBits != policyBits;
        const bool candidateCountChanged = m_appliedCandidateCount != candidateCount;
        m_pSettings = p;
        if (!m_pSettings) {
            m_appliedPolicyBits = 0;
            m_appliedCandidateCount = 5;
            return;
        }
        m_appliedPolicyBits = policyBits;
        m_appliedCandidateCount = candidateCount;
        m_session.setInputMode(m_pSettings->inputMode, m_pSettings->doublePinyinScheme);
        const bool recomputeCandidates =
            modeChanged || policyChanged || candidateCountChanged;
        if (recomputeCandidates) {
            m_incrementalDecoder.reset();
            clearCandidateCache();
            resetContinuationState();
            m_pageIndex = 0;
        }
        if (recomputeCandidates && m_session.hasInput()) UpdateCandidatesFromEdit();
    }

    const SyllableCacheStats& syllableCacheStats() const {
        return m_sylCacheStats;
    }

    static constexpr std::size_t syllableCacheMaxEntries() {
        return SYLLABLE_CACHE_MAX_ENTRIES;
    }

    static constexpr std::size_t syllableCacheMaxBytes() {
        return SYLLABLE_CACHE_MAX_BYTES;
    }

    InputSession& session() { return m_session; }
    const InputSession& session() const { return m_session; }

    bool hasInput() const { return m_session.hasInput(); }
    std::string rawInput() const { return m_session.rawInput(); }
    bool isVModeInputActive() const {
        if (!m_pSettings || !m_pSettings->enableVMode || !m_session.hasInput()) {
            return false;
        }
        const std::string& raw = m_session.rawInput();
        if (raw.empty()) return false;
        if (m_pSettings->inputMode == InputMode::FullPinyin) return raw.front() == 'v';
        if (m_pSettings->inputMode == InputMode::DoublePinyin) return raw.front() == 'V';
        return false;
    }
    bool isVModeCandidatesActive() const { return m_vModeCandidates; }
    bool isVModeTriggerOnly() const {
        return isVModeInputActive() && m_session.rawInput().size() == 1;
    }
    void setSymbolsV(const SymbolsVRepository* symbols) {
        m_symbolsV = symbols;
        if (m_symbolsV && m_session.hasInput()) UpdateCandidatesFromEdit();
    }
    void setSmartCandidates(const SmartCandidateDecorator* smartCandidates) {
        m_smartCandidates = smartCandidates;
        if (m_smartCandidates && m_session.hasInput()) UpdateCandidatesFromEdit();
    }
    size_t rawCursor() const { return m_session.rawCursor(); }
    size_t displayCursorOffset() const { return m_session.displayCursorOffset(); }
    uint64_t generation() const { return m_session.generation(); }
    uint64_t commitGeneration() const { return m_session.commitGeneration(); }

    int getPageSize() const {
        return normalizedCandidateCount(m_pSettings);
    }

    void init() {
        m_dict.init();
        loadUserDict();
    }

    bool reloadSettings(const std::string& path) {
        if (!m_pSettings) return false;
        PinyinSettings loaded;
        if (!loaded.loadFromFile(path)) return false;
        *m_pSettings = loaded;
        setSettings(m_pSettings);
        return true;
    }

    bool reloadSettings() {
        pinyin_paths::EnsurePinyinDataDirectoriesW();
        return reloadSettings(
            pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinSettingsPathW()));
    }

    void shutdown() {
        m_dict.shutdown();
        m_incrementalDecoder.reset();
        clearCandidateCache();
        resetContinuationState();
        clearSyllableCache();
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
        ++m_userDictEpoch;
        clearCandidateCache();
        resetContinuationState();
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
            ++m_userDictEpoch;
            m_incrementalDecoder.reset();
            clearCandidateCache();
            resetContinuationState();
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
        ++m_userDictEpoch;
        m_userDictDirty = true;
        clearCandidateCache();
    }

    std::string makeCandidateCacheKey(const std::string& lookup) const {
        const std::uint32_t policy = candidatePolicyBits(m_pSettings);
        const ContextState& context = m_session.contextState();
        std::vector<std::pair<std::string, double>> sortedHints(
            context.continuation_hints.begin(), context.continuation_hints.end());
        std::sort(sortedHints.begin(), sortedHints.end(),
            [](const auto& left, const auto& right) { return left.first < right.first; });
        std::string contextHints;
        for (const auto& hint : sortedHints) {
            contextHints += hint.first + "=" + std::to_string(hint.second) + ";";
        }
        return m_session.encodeWithExplicitBoundaries() + "|" + lookup + "|" +
               std::to_string(static_cast<int>(m_session.inputMode())) + "|" +
               std::to_string(static_cast<int>(m_session.doublePinyinScheme())) + "|" +
               std::to_string(m_userDictEpoch) + "|" +
               std::to_string(m_dict.dataEpoch()) + "|" +
               std::to_string(m_session.commitGeneration()) + "|" +
               std::to_string(policy) + "|" + context.confirmed_text + "|" +
               context.continuation_raw_key + "|" + contextHints;
    }

    std::uint64_t decoderVersion() const {
        return m_userDictEpoch ^
               (m_dict.dataEpoch() * 1099511628211ull);
    }
    std::set<std::size_t> decoderBoundaries() const {
        if (!m_pSettings || m_pSettings->inputMode != InputMode::DoublePinyin) {
            return m_session.explicitBoundaries();
        }
        // InputSession stores boundaries in raw double-pinyin positions; the
        // decoder consumes canonical full-pinyin positions. Map each complete
        // raw prefix through the same double-pinyin decoder used for the key.
        std::set<std::size_t> canonical;
        const std::string raw = m_session.rawInput();
        for (std::size_t boundary : m_session.explicitBoundaries()) {
            if (boundary == 0 || boundary > raw.size()) continue;
            std::string prefixKey;
            if (DoublePinyin::TryDecodeBest(
                    raw.substr(0, boundary),
                    m_pSettings->doublePinyinScheme,
                    prefixKey)) {
                canonical.insert(prefixKey.size());
            }
        }
        return canonical;
    }

    bool restoreCachedCandidates(const std::string& key) {
        auto it = m_candidateCache.find(key);
        if (it == m_candidateCache.end()) return false;
        m_candidates = it->second;
        return true;
    }

    void storeCachedCandidates(const std::string& key) {
        if (key.empty()) return;
        if (m_candidateCache.find(key) == m_candidateCache.end()) {
            if (m_candidateCache.size() >= CANDIDATE_CACHE_LIMIT) {
                const std::string oldest = m_candidateCacheOrder.front();
                m_candidateCacheOrder.pop_front();
                m_candidateCache.erase(oldest);
            }
            m_candidateCacheOrder.push_back(key);
        }
        m_candidateCache[key] = m_candidates;
    }

    void clearCandidateCache() {
        m_candidateCache.clear();
        m_candidateCacheOrder.clear();
    }

    void resetContinuationState() {
        m_lastCandidateLookup.clear();
        m_lastCandidateLeadingText.clear();
        m_lastCandidateRawLength = 0;
        m_lastStableLookup.clear();
        m_lastStableLeadingText.clear();
        m_lastCandidateWasComplete = false;
        m_lastCandidateWasPredictive = false;
    }

    void rememberCandidateState(
        const std::string& lookup,
        std::size_t rawLength,
        bool completeKey,
        bool appendCompatible) {
        m_lastCandidateLookup = lookup;
        m_lastCandidateRawLength = rawLength;
        m_lastCandidateLeadingText =
            m_candidates.empty() ? std::string() : m_candidates.front().text;
        m_lastCandidateWasComplete = completeKey;
        m_lastCandidateWasPredictive =
            !m_candidates.empty() &&
            m_candidates.front().score.predictive_completion;
        if (completeKey) {
            m_lastStableLookup = lookup;
            m_lastStableLeadingText = m_lastCandidateLeadingText;
        } else if (!appendCompatible) {
            m_lastStableLookup.clear();
            m_lastStableLeadingText.clear();
        }
    }

    void clear() {
        m_session.clear();
        m_incrementalDecoder.reset();
        clearCandidateCache();
        resetContinuationState();
        m_dictQueriesSucceeded = true;
        m_lookupKey.clear();
        m_candidates.clear();
        m_pageIndex = 0;
        m_vModeCandidates = false;
    }

    std::string displayBuffer() const {
        return m_session.displayText();
    }

    void addChar(char c) {
        if (m_session.insert(c)) HandleEditEvent();
    }

    void addVModeChar(char c) {
        if (m_session.insert(c, true)) HandleEditEvent();
    }

    void backspace() {
        if (m_session.backspace()) HandleEditEvent();
    }

    void deleteForward() {
        if (m_session.deleteForward()) HandleEditEvent();
    }

    bool insertBoundary() {
        if (!m_session.insertBoundary()) return false;
        updateCandidates();
        return true;
    }

    bool moveLeft() { return m_session.moveLeft(); }
    bool moveRight() { return m_session.moveRight(); }

    std::string encodeWithExplicitBoundaries() const {
        return m_session.encodeWithExplicitBoundaries();
    }

    void clearSyllableCache() {
        if (!m_sylCache.empty()) ++m_sylCacheStats.clears;
        m_sylCache.clear();
        m_sylCacheLru.clear();
        m_sylCacheBytes = 0;
        m_sylCacheFailedEpoch = 0;
        m_sylCacheStats.entries = 0;
        m_sylCacheStats.bytes = 0;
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

        const std::vector<DictClient::Entry>* cachedEntries = nullptr;
        auto cacheIt = m_sylCache.find(syl);
        if (cacheIt == m_sylCache.end()) {
            ++m_sylCacheStats.misses;
            if (m_dict.isReady() &&
                m_dict.dataEpoch() != m_sylCacheFailedEpoch) {
                auto entries = m_dict.find(syl);
                if (m_dict.lastQuerySucceeded()) {
                    m_sylCacheFailedEpoch = 0;
                    cachedEntries = StoreSyllableCacheEntry(
                        syl, std::move(entries));
                } else {
                    m_sylCacheFailedEpoch = m_dict.dataEpoch();
                    ++m_sylCacheStats.rejected_failures;
                }
            } else {
                ++m_sylCacheStats.rejected_failures;
            }
        } else if (cacheIt->second.queryEpoch != m_dict.dataEpoch()) {
            ++m_sylCacheStats.revalidations;
            if (m_dict.isReady() &&
                m_dict.dataEpoch() != m_sylCacheFailedEpoch) {
                auto entries = m_dict.find(syl);
                if (m_dict.lastQuerySucceeded()) {
                    m_sylCacheFailedEpoch = 0;
                    cachedEntries = StoreSyllableCacheEntry(
                        syl, std::move(entries));
                } else {
                    m_sylCacheFailedEpoch = m_dict.dataEpoch();
                    ++m_sylCacheStats.rejected_failures;
                    ++m_sylCacheStats.stale_hits;
                    cachedEntries = &cacheIt->second.entries;
                    TouchSyllableCache(cacheIt);
                }
            } else {
                ++m_sylCacheStats.stale_hits;
                cachedEntries = &cacheIt->second.entries;
                TouchSyllableCache(cacheIt);
            }
        } else {
            ++m_sylCacheStats.hits;
            cachedEntries = &cacheIt->second.entries;
            TouchSyllableCache(cacheIt);
        }

        if (cachedEntries) {
            for (const auto& entry : *cachedEntries) {
                if (seen.insert(entry.word).second) {
                    result.push_back({entry.word, entry.freq});
                }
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
        const std::string previousLookup = m_lastCandidateLookup;
        const std::string previousLeadingText = m_lastCandidateLeadingText;
        const std::string previousStableLeadingText = m_lastStableLeadingText;
        const std::size_t previousRawLength = m_lastCandidateRawLength;
        const bool previousCandidateWasComplete = m_lastCandidateWasComplete;
        const bool previousCandidateWasPredictive =
            m_lastCandidateWasPredictive;

        m_dict.trySwapBackground();  // 检查后台词库是否加载完成
        m_candidates.clear();
        m_pageIndex = 0;
        m_vModeCandidates = false;
        if (!m_session.hasInput()) {
            m_lookupKey.clear();
            resetContinuationState();
            return;
        }

        m_lookupKey.clear();
        if (isVModeInputActive()) {
            resetContinuationState();
            const std::string& raw = m_session.rawInput();
            // Bare v/V shows the help table immediately; full vhelp/Vhelp still works.
            const std::string symbolKey = isVModeTriggerOnly()
                ? (m_pSettings->inputMode == InputMode::FullPinyin
                    ? std::string("vhelp") : std::string("Vhelp"))
                : raw;
            const std::vector<std::string>* values = nullptr;
            if (m_symbolsV) {
                values = m_pSettings->inputMode == InputMode::FullPinyin
                    ? m_symbolsV->findFullPinyin(symbolKey)
                    : m_symbolsV->findDoublePinyin(symbolKey);
            }
            if (!values || values->empty()) return;
            m_candidates.reserve(values->size());
            for (std::size_t i = 0; i < values->size(); ++i) {
                CandidateMeta candidate;
                candidate.text = (*values)[i];
                candidate.type = CandidateType::Fallback;
                candidate.consumed_raw = CandidateSpan{0, raw.size(), true};
                candidate.score.total_score =
                    static_cast<double>(values->size() - i);
                candidate.stable_id = MakeStableCandidateId(
                    candidate.type, candidate.text,
                    candidate.consumed_raw, candidate.consumed_syllable);
                m_candidates.push_back(std::move(candidate));
            }
            m_vModeCandidates = true;
            return;
        }
        if (m_pSettings && m_pSettings->inputMode == InputMode::DoublePinyin) {
            // Double-pinyin mode is strict: never fall back to treating the
            // raw scheme code as full pinyin.
            if (!DoublePinyin::TryDecodeBest(
                    m_session.encodeWithExplicitBoundaries(),
                    m_pSettings->doublePinyinScheme, m_lookupKey)) {
                resetContinuationState();
                return;
            }
        } else {
            m_lookupKey = DoublePinyin::NormalizeFullPinyin(m_session.rawInput());
        }
        if (m_lookupKey.empty()) {
            resetContinuationState();
            return;
        }
        const std::string& lookup = m_lookupKey;
        const std::size_t rawLength = m_session.rawInput().size();
        const std::vector<pinyin_syllables::SyllableSegment> segments =
            pinyin_syllables::Segment(lookup);
        const std::size_t syllableCount = (std::max)(
            static_cast<std::size_t>(1), segments.size());
        const bool completeKey =
            !segments.empty() &&
            std::all_of(segments.begin(), segments.end(),
                [](const auto& segment) { return segment.complete; });
        const bool incompleteTail =
            !segments.empty() && !segments.back().complete;
        const bool appendCompatible =
            !previousLookup.empty() &&
            lookup.size() >= previousLookup.size() &&
            lookup.compare(0, previousLookup.size(), previousLookup) == 0 &&
            rawLength >= previousRawLength;
        const std::string continuationAnchor = appendCompatible
            ? (previousCandidateWasComplete || previousCandidateWasPredictive
                ? previousLeadingText
                : previousStableLeadingText)
            : std::string();

        m_dictQueriesSucceeded = true;
        const std::string candidateCacheKey = makeCandidateCacheKey(lookup);
        if (!appendCompatible && m_dict.isReady() &&
            restoreCachedCandidates(candidateCacheKey)) {
            rememberCandidateState(
                lookup, rawLength, completeKey, appendCompatible);
            return;
        }

        // The service returns exact-first-then-prefix order. Complete keys
        // track exact words separately; incomplete keys rerank completion
        // results by frequency and the last stable phrase.
        std::unordered_set<std::string> seen;
        std::vector<std::pair<std::string,int>> dictVec;
        std::vector<std::pair<std::string,int>> fuzzyVec;
        std::unordered_set<std::string> exactWords;
        std::unordered_map<std::string, int> learnedWeights;
        std::unordered_map<std::string, int> dictionaryFrequencies;

        // 1. Learned choices for this exact pinyin key lead the page. Their
        // weight is independent from dictionary frequency, so it cannot be
        // drowned out by a large system-dictionary score.
        auto uit = m_userDict.find(lookup);
        if (uit != m_userDict.end()) {
            for (const auto& entry : uit->second) {
                int& learnedWeight = learnedWeights[entry.first];
                learnedWeight = (std::max)(learnedWeight, entry.second);
                if (seen.insert(entry.first).second) {
                    dictVec.push_back({entry.first, entry.second});
                    exactWords.insert(entry.first);
                }
            }
        }

        // 2. Exact + prefix dictionary lookup is the primary source for both
        // complete and incomplete keys. Running it before the auxiliary exact
        // lookup prevents a missed IPC reply from discarding useful prefix
        // completions on a complete-but-not-yet-exact input key.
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
        m_dictQueriesSucceeded = m_dictQueriesSucceeded &&
                                 m_dict.lastQuerySucceeded();
        for (const auto& entry : entries) {
            int& systemFrequency = dictionaryFrequencies[entry.word];
            systemFrequency = (std::max)(systemFrequency, entry.freq);
            if (seen.insert(entry.word).second)
                dictVec.push_back({entry.word, entry.freq});
        }

        // 3. On a complete key, classify exact matches as high-confidence
        // single-token candidates. The combined query above already returns
        // them first; this auxiliary query only adds metadata and fills in
        // exact entries if the primary query missed them.
        if (completeKey) {
            auto exactEntries = m_dict.findExact(lookup);
            m_dictQueriesSucceeded = m_dictQueriesSucceeded &&
                                     m_dict.lastQuerySucceeded();
            for (const auto& entry : exactEntries) {
                int& systemFrequency = dictionaryFrequencies[entry.word];
                systemFrequency = (std::max)(systemFrequency, entry.freq);
                exactWords.insert(entry.word);
                if (seen.insert(entry.word).second)
                    dictVec.push_back({entry.word, entry.freq});
            }
        }

        // 4. Fuzzy pinyin variants — penalized fallback only.
        auto fuzzyVariants = getFuzzyVariants(lookup);
        for (auto& fv : fuzzyVariants) {
            auto fe = m_dict.find(fv);
            m_dictQueriesSucceeded = m_dictQueriesSucceeded &&
                                     m_dict.lastQuerySucceeded();
            for (auto& p : fe) {
                if (seen.insert(p.word).second)
                    fuzzyVec.push_back({p.word, (std::max)(1, p.freq / 3)});
            }
        }

        // 5. Stateful decoder + lattice path. Decode before speculative
        // fallback sources so the next keystroke can reuse its checkpoints;
        // compose/DP remain in the candidate union for quality parity.
        const bool raw_aligned =
            !m_pSettings || m_pSettings->inputMode != InputMode::DoublePinyin;
        LatticeResult lattice = m_incrementalDecoder.decode(
            lookup,
            rawLength,
            decoderBoundaries(),
            raw_aligned,
            decoderVersion(),
            [this](const std::string& key) {
                auto entries = lookupExactForLattice(key);
                m_dictQueriesSucceeded = m_dictQueriesSucceeded &&
                                         m_dict.lastQuerySucceeded();
                return entries;
            });

        // 6. Compose unfinished tails into full-span predictions. The previous
        // stable segmentation receives a small ranking bonus below, but it is
        // not a hard gate: a stronger whole-word completion may use a different
        // segmentation once newly typed letters make it competitive.
        std::vector<std::pair<std::string, int>> composedVec;
        if (incompleteTail || lookup.size() >= 8 || dictVec.empty()) {
            auto composed = m_dict.compose(lookup);
            m_dictQueriesSucceeded = m_dictQueriesSucceeded &&
                                     m_dict.lastQuerySucceeded();
            std::stable_sort(composed.begin(), composed.end(),
                [](const auto& a, const auto& b) { return a.freq > b.freq; });
            for (auto& p : composed) {
                if (!seen.insert(p.word).second) continue;
                // Sentence composition is more speculative than a direct
                // dictionary key. Keep it anchored to the current leading
                // phrase so a weak cross-boundary composition cannot replace a
                // word the user has already seen. Direct dictionary prefix
                // completions remain eligible and are ranked below.
                if (!continuationAnchor.empty() &&
                    p.word.rfind(continuationAnchor, 0) != 0) {
                    continue;
                }
                composedVec.push_back({std::move(p.word), p.freq});
            }
        }

        std::vector<CandidateMeta> inputCompletions;
        inputCompletions.reserve(dictVec.size() + composedVec.size());
        for (const auto& entry : dictVec) {
            const bool exactWord = exactWords.count(entry.first) != 0;
            const bool continuationMatch =
                !continuationAnchor.empty() &&
                entry.first.rfind(continuationAnchor, 0) == 0;
            int systemFrequency = entry.second;
            int userFrequency = 0;
            auto learnedIt = learnedWeights.find(entry.first);
            if (learnedIt != learnedWeights.end()) {
                userFrequency = learnedIt->second;
                auto systemIt = dictionaryFrequencies.find(entry.first);
                systemFrequency = systemIt != dictionaryFrequencies.end()
                    ? systemIt->second
                    : 0;
            }
            CandidateMeta completion = CandidateAssembler::MakeInputCompletion(
                entry.first, systemFrequency, rawLength, syllableCount,
                exactWord, continuationMatch, userFrequency);
            completion.score.continuation_exact =
                !continuationAnchor.empty() && entry.first == continuationAnchor;
            inputCompletions.push_back(std::move(completion));
        }
        for (std::size_t i = 0; i < composedVec.size(); ++i) {
            const bool continuationMatch =
                !continuationAnchor.empty() &&
                composedVec[i].first.rfind(continuationAnchor, 0) == 0;
            CandidateMeta completion = CandidateAssembler::MakeComposedCompletion(
                composedVec[i].first, i, rawLength, syllableCount,
                continuationMatch);
            completion.score.continuation_exact =
                !continuationAnchor.empty() &&
                composedVec[i].first == continuationAnchor;
            inputCompletions.push_back(std::move(completion));
        }
        lattice.full_sentence.insert(
            lattice.full_sentence.end(),
            std::make_move_iterator(inputCompletions.begin()),
            std::make_move_iterator(inputCompletions.end()));

        // 7. Legacy DP segmentation remains in the candidate union. Until
        // the lattice is proven to be a strict superset of every legacy
        // candidate source, it must not be skipped based on a single hit.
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

        std::vector<CandidateMeta> fallback;
        fallback.reserve(fuzzyVec.size() + dpVec.size());
        for (const auto& entry : fuzzyVec) {
            fallback.push_back(CandidateAssembler::MakeFallback(
                entry.first, entry.second, rawLength));
        }
        for (const auto& entry : dpVec) {
            fallback.push_back(CandidateAssembler::MakeFallback(
                entry.first, entry.second, rawLength));
        }

        ContextModel::Apply(
            lattice.full_sentence, m_session.contextState(), m_lookupKey);
        ContextModel::Apply(
            lattice.prefixes, m_session.contextState(), m_lookupKey);
        ContextModel::Apply(
            fallback, m_session.contextState(), m_lookupKey);

        std::vector<CandidateMeta> assembled = CandidateAssembler::Assemble(
            std::move(lattice),
            std::move(fallback),
            24,
            16,
            48);
        m_candidates = std::move(assembled);
        if (m_smartCandidates && m_pSettings) {
            m_smartCandidates->insertAfterFirstPageMatches(
                m_candidates,
                static_cast<std::size_t>(getPageSize()),
                *m_pSettings);
        }
        rememberCandidateState(
            lookup, rawLength, completeKey, appendCompatible);
        if (!m_dictQueriesSucceeded) {
            m_incrementalDecoder.reset();
        } else {
            storeCachedCandidates(makeCandidateCacheKey(lookup));
        }
    }

private:
    static std::size_t EstimateSyllableCacheBytes(
        const std::string& key,
        const std::vector<DictClient::Entry>& entries) {
        std::size_t bytes = sizeof(SyllableCacheEntry) +
                            key.capacity() + 64;
        bytes += entries.capacity() * sizeof(DictClient::Entry);
        for (const auto& entry : entries) {
            bytes += entry.word.capacity();
        }
        return bytes;
    }

    void TouchSyllableCache(
        std::unordered_map<std::string, SyllableCacheEntry>::iterator it) {
        if (it->second.lru == m_sylCacheLru.end()) return;
        m_sylCacheLru.splice(
            m_sylCacheLru.begin(), m_sylCacheLru, it->second.lru);
    }

    void TrimSyllableCache() {
        while (!m_sylCacheLru.empty() &&
               (m_sylCache.size() > SYLLABLE_CACHE_MAX_ENTRIES ||
                m_sylCacheBytes > SYLLABLE_CACHE_MAX_BYTES)) {
            const std::string victim = m_sylCacheLru.back();
            auto it = m_sylCache.find(victim);
            if (it != m_sylCache.end()) {
                m_sylCacheBytes -= it->second.bytes;
                m_sylCache.erase(it);
                ++m_sylCacheStats.evictions;
            }
            m_sylCacheLru.pop_back();
        }
        m_sylCacheStats.entries = m_sylCache.size();
        m_sylCacheStats.bytes = m_sylCacheBytes;
    }

    const std::vector<DictClient::Entry>* StoreSyllableCacheEntry(
        const std::string& key,
        std::vector<DictClient::Entry> entries) {
        auto it = m_sylCache.find(key);
        if (it == m_sylCache.end()) {
            auto inserted = m_sylCache.emplace(
                key, SyllableCacheEntry{});
            it = inserted.first;
            it->second.lru = m_sylCacheLru.insert(
                m_sylCacheLru.begin(), key);
        } else {
            m_sylCacheBytes -= it->second.bytes;
            TouchSyllableCache(it);
        }

        it->second.entries = std::move(entries);
        it->second.queryEpoch = m_dict.dataEpoch();
        it->second.bytes = EstimateSyllableCacheBytes(
            key, it->second.entries);
        m_sylCacheBytes += it->second.bytes;
        ++m_sylCacheStats.stores;
        TrimSyllableCache();

        auto stored = m_sylCache.find(key);
        return stored == m_sylCache.end()
            ? nullptr
            : &stored->second.entries;
    }

    void HandleEditEvent() {
        if (!m_session.hasInput()) {
            m_lookupKey.clear();
            m_candidates.clear();
            m_pageIndex = 0;
            m_vModeCandidates = false;
            resetContinuationState();
            return;
        }
        UpdateCandidatesFromEdit();
    }

public:

    void updateCandidates() {
        UpdateCandidatesFromEdit();
    }

    std::vector<CandidateMeta> getPageCandidates() {
        std::vector<CandidateMeta> result;
        int ps = getPageSize(), start = m_pageIndex * ps;
        for (int i = start; i < start + ps && i < (int)m_candidates.size(); i++) result.push_back(m_candidates[i]);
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

        if (m_vModeCandidates) {
            return CompositionController::Prepare(
                m_session, std::string(), m_candidates[globalIdx], m_candidates);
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
        if (!m_vModeCandidates && !plan.candidate.suppress_learning) {
            reinforceUserCandidate(plan.learning_key, plan.confirmed_text);
        }

        if (plan.partial) {
            m_lookupKey.clear();
            m_candidates.clear();
            m_pageIndex = 0;
            m_vModeCandidates = false;
            updateCandidates();
        } else {
            m_lookupKey.clear();
            m_candidates.clear();
            m_pageIndex = 0;
            m_vModeCandidates = false;
        }
        return true;
    }

    std::string selectCandidate(int index) {
        int globalIdx = m_pageIndex * getPageSize() + index;
        if (globalIdx < 0 || globalIdx >= (int)m_candidates.size()) return "";
        auto& selected = m_candidates[globalIdx];
        const bool vMode = m_vModeCandidates;
        if (!vMode && !selected.suppress_learning) {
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
        }

        // Committing is centralized in CPinyinTextService so normal and partial
        // commits use exactly one conversion pass.
        std::string result = selected.text;
        clear();
        return result;
    }
};
