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
#include <memory>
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
#include "legacy_evidence.h"
#include "mixed_pinyin_types.h"
#include "learned_mixed_recall.h"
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
#include "../shared/pinyin_typo_map.h"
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
    const pinyin_typo::PinyinTypoMap* m_pinyinTypoMap = nullptr;
    bool m_vModeCandidates = false;
    bool m_userDictDirty = false;
    static constexpr int USER_WEIGHT_INITIAL = 1000;
    static constexpr int USER_WEIGHT_INCREMENT = 1000;
    static constexpr int USER_WEIGHT_MAX = 100000;
    static constexpr int USER_WEIGHT_LEGACY_MAX = 4000;
    static constexpr int USER_WEIGHT_DECAY_DIVISOR = 4;
    PinyinSettings* m_pSettings = nullptr;
    std::uint32_t m_appliedPolicyBits = 0;
    std::uint64_t m_appliedProfessionalDictionaryMask = 0;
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
    struct LegacyEvidenceCacheEntry {
        LegacyEvidence evidence;
        std::list<std::string>::iterator lru;
    };
    std::unordered_map<std::string, LegacyEvidenceCacheEntry> m_legacyEvidenceCache;
    std::list<std::string> m_legacyEvidenceLru;
    std::uint64_t m_legacyEvidenceCacheEvictions = 0;
    static constexpr std::size_t CANDIDATE_CACHE_LIMIT = 256;
    static constexpr std::size_t LEGACY_EVIDENCE_CACHE_LIMIT = 256;
    bool m_legacyQueryBlockedByMixed = false;

    // ── T3 mixed-pinyin side channel (never mixed into m_candidates) ──────
    // T3 stores mode-3 results in an independent snapshot/cache so legacy
    // ordering, pagination, partial commit and learning remain untouched.
    bool m_mixedPinyinSchedulingEnabled = true;
    LegacyEvidence m_lastLegacyEvidence;
    MixedQueryDispatchState m_lastMixedDispatchState = MixedQueryDispatchState::Idle;
    MixedPinyinSnapshot m_lastMixedSnapshot;
    std::unordered_map<std::string, MixedPinyinReply> m_mixedCache;
    std::deque<std::string> m_mixedCacheOrder;
    std::size_t m_mixedCacheBytes = 0;
    mutable std::unique_ptr<pinyin_learned_recall::LearnedMixedRecallIndex>
        m_learnedMixedRecallIndex;
    mutable std::uint64_t m_learnedMixedRecallIndexEpoch = 0;
    static constexpr std::size_t MIXED_CACHE_LIMIT = 64;
    static constexpr std::size_t MIXED_CACHE_MAX_BYTES = 1024 * 1024;
    static constexpr uint32_t MIXED_SEARCH_RULES_VERSION = 1;
    std::uint64_t m_mixedRequestSequence = 0;
    std::uint64_t m_mixedQueryAttempts = 0;
    std::uint64_t m_mixedQuerySuccesses = 0;
    std::uint64_t m_mixedQueryTimeouts = 0;
    std::uint64_t m_mixedCacheHits = 0;
    std::uint64_t m_mixedCacheClears = 0;
    std::uint64_t m_mixedStaleRepliesDropped = 0;
    std::uint64_t m_mixedLocalDeferred = 0;
    ULONGLONG m_mixedBackoffUntilMs = 0;
    uint32_t m_mixedBackoffMs = 0;
    struct ObservedServiceIdentity {
        bool known = false;
        uint32_t capability = 0;
        uint64_t fingerprint = 0;
        uint32_t index_version = 0;
    };
    ObservedServiceIdentity m_observedServiceIdentity;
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
        policy |= settings->autoPinyinCorrection ? (1u << 14) : 0u;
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
        const std::uint64_t professionalDictionaryMask = p
            ? NormalizeProfessionalDictionaryMask(p->professionalDictionaryMask)
            : 0;
        const int candidateCount = normalizedCandidateCount(p);
        const bool policyChanged = m_appliedPolicyBits != policyBits;
        const bool professionalChanged =
            m_appliedProfessionalDictionaryMask != professionalDictionaryMask;
        const bool candidateCountChanged = m_appliedCandidateCount != candidateCount;
        m_pSettings = p;
        m_dict.setProfessionalDictionaryMask(professionalDictionaryMask);
        if (!m_pSettings) {
            m_appliedPolicyBits = 0;
            m_appliedProfessionalDictionaryMask = 0;
            m_appliedCandidateCount = 5;
            return;
        }
        m_appliedPolicyBits = policyBits;
        m_appliedProfessionalDictionaryMask = professionalDictionaryMask;
        m_appliedCandidateCount = candidateCount;
        m_session.setInputMode(m_pSettings->inputMode, m_pSettings->doublePinyinScheme);
        const bool recomputeCandidates =
            modeChanged || policyChanged || professionalChanged ||
            candidateCountChanged;
        if (modeChanged || policyChanged || professionalChanged) {
            clearSyllableCache();
        }
        if (recomputeCandidates) {
            m_incrementalDecoder.reset();
            clearCandidateCache();
            clearMixedCache();
            clearMixedSnapshotState();
            m_mixedBackoffUntilMs = 0;
            m_mixedBackoffMs = 0;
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

    std::size_t mixedCacheSize() const { return m_mixedCache.size(); }
    std::size_t mixedCacheBytes() const { return m_mixedCacheBytes; }
    std::uint64_t mixedCacheClears() const { return m_mixedCacheClears; }
    std::uint64_t mixedCacheHits() const { return m_mixedCacheHits; }
    std::size_t candidateCacheSize() const { return m_candidateCache.size(); }
    static constexpr std::size_t candidateCacheMaxEntries() {
        return CANDIDATE_CACHE_LIMIT;
    }
    bool hasCandidateCacheEntry(const std::string& key) const {
        return m_candidateCache.find(key) != m_candidateCache.end();
    }
    std::size_t legacyEvidenceCacheSize() const { return m_legacyEvidenceCache.size(); }
    bool hasLegacyEvidenceCacheEntry(const std::string& key) const {
        return m_legacyEvidenceCache.find(key) != m_legacyEvidenceCache.end();
    }
    static constexpr std::size_t legacyEvidenceCacheMaxEntries() {
        return LEGACY_EVIDENCE_CACHE_LIMIT;
    }
    std::uint64_t legacyEvidenceCacheEvictions() const {
        return m_legacyEvidenceCacheEvictions;
    }
    std::size_t legacyEvidenceCacheApproxBytes() const {
        std::size_t bytes = 0;
        for (const auto& item : m_legacyEvidenceCache) {
            bytes += sizeof(LegacyEvidenceCacheEntry) + item.first.capacity() + 64;
        }
        return bytes;
    }
    bool legacyQueryBlockedByMixed() const {
        return m_legacyQueryBlockedByMixed;
    }

    // Returns true only when a captured request still matches the current raw
    // input, lookup, session/commit generation, input mode and dictionary epoch.
    bool isMixedRequestCurrent(const MixedQueryRequestContext& request) const {
        if (!request.valid || !m_pSettings || !m_session.hasInput()) return false;
        if (m_session.generation() != request.session_generation ||
            m_session.commitGeneration() != request.commit_generation) {
            return false;
        }
        if (m_session.rawInput() != request.raw_input ||
            m_session.encodeWithExplicitBoundaries() != request.encoded_input ||
            m_lookupKey != request.lookup_key ||
            m_dict.dataEpoch() != request.dict_data_epoch) {
            return false;
        }
        return static_cast<uint32_t>(m_pSettings->inputMode) == request.input_mode &&
               static_cast<uint32_t>(m_pSettings->doublePinyinScheme) ==
                   request.double_pinyin_scheme;
    }

    InputSession& session() { return m_session; }
    const InputSession& session() const { return m_session; }

    bool hasInput() const { return m_session.hasInput(); }
    bool tryConnectDictionary() { return m_dict.tryConnect(); }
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
    void setPinyinTypoMap(const pinyin_typo::PinyinTypoMap* typoMap) {
        m_pinyinTypoMap = typoMap;
        clearCandidateCache();
        if (m_session.hasInput()) UpdateCandidatesFromEdit();
    }
    size_t rawCursor() const { return m_session.rawCursor(); }
    size_t displayCursorOffset() const { return m_session.displayCursorOffset(); }
    uint64_t generation() const { return m_session.generation(); }
    uint64_t commitGeneration() const { return m_session.commitGeneration(); }

    struct CandidateSnapshot {
        std::vector<CandidateMeta> candidates;
        int page_index = 0;
        int page_size = 5;
        bool v_mode = false;
    };

    int getPageSize() const {
        return normalizedCandidateCount(m_pSettings);
    }

    // Read-only snapshot for platform adapters (IMM32/TSF) that need the full
    // candidate list and its global page coordinates. Never mutates learning
    // state or the active composition.
    CandidateSnapshot candidateSnapshot() const {
        CandidateSnapshot snapshot;
        snapshot.candidates = m_candidates;
        snapshot.page_size = getPageSize();
        snapshot.page_index = std::max(0, m_pageIndex);
        snapshot.v_mode = m_vModeCandidates;
        return snapshot;
    }

    void init() {
        m_dict.setProfessionalDictionaryMask(m_pSettings
            ? NormalizeProfessionalDictionaryMask(m_pSettings->professionalDictionaryMask)
            : 0);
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
        clearMixedCache();
        clearMixedSnapshotState();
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
               std::to_string(policy) + "|" +
               std::to_string(m_appliedProfessionalDictionaryMask) + "|" +
               context.confirmed_text + "|" +
               context.continuation_raw_key + "|" + contextHints;
    }

    std::string makeMixedCacheKey(const std::string& lookup) const {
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
               std::to_string(m_dict.dataEpoch()) + "|" +
               std::to_string(m_dict.serviceGenerationFingerprint()) + "|" +
               std::to_string(m_dict.mixedIndexVersion()) + "|" +
               std::to_string(MIXED_SEARCH_RULES_VERSION) + "|" +
               std::to_string(m_session.commitGeneration()) + "|" +
               std::to_string(policy) + "|" +
               std::to_string(m_appliedProfessionalDictionaryMask) + "|" +
               context.confirmed_text + "|" +
               context.continuation_raw_key + "|" + contextHints;
    }

    static std::size_t EstimateMixedReplyBytes(const MixedPinyinReply& reply) {
        std::size_t bytes = sizeof(MixedPinyinReply) + 64;
        bytes += reply.candidates.capacity() * sizeof(MixedPinyinCandidate);
        for (const auto& candidate : reply.candidates) {
            bytes += candidate.word.capacity() +
                     candidate.canonical_key.capacity() +
                     candidate.canonical_syllables.capacity();
        }
        return bytes;
    }

    void clearMixedSnapshotState() {
        m_lastMixedSnapshot = MixedPinyinSnapshot{};
        m_lastMixedDispatchState = MixedQueryDispatchState::Idle;
    }

    void clearMixedCache() {
        if (!m_mixedCache.empty()) ++m_mixedCacheClears;
        m_mixedCache.clear();
        m_mixedCacheOrder.clear();
        m_mixedCacheBytes = 0;
    }

    bool restoreCachedMixed(const std::string& key, MixedPinyinReply* out) const {
        if (!out) return false;
        auto it = m_mixedCache.find(key);
        if (it == m_mixedCache.end()) return false;
        *out = it->second;
        return true;
    }

    void storeCachedMixed(const std::string& key, const MixedPinyinReply& reply) {
        if (key.empty() || !reply.IsCacheable()) return;
        const std::size_t bytes = EstimateMixedReplyBytes(reply);
        if (bytes > MIXED_CACHE_MAX_BYTES) return;
        auto existing = m_mixedCache.find(key);
        if (existing != m_mixedCache.end()) {
            m_mixedCacheBytes -= EstimateMixedReplyBytes(existing->second);
            m_mixedCacheBytes += bytes;
            existing->second = reply;
            return;
        }
        while (!m_mixedCacheOrder.empty() &&
               (m_mixedCache.size() >= MIXED_CACHE_LIMIT ||
                m_mixedCacheBytes + bytes > MIXED_CACHE_MAX_BYTES)) {
            const std::string oldest = m_mixedCacheOrder.front();
            m_mixedCacheOrder.pop_front();
            auto it = m_mixedCache.find(oldest);
            if (it != m_mixedCache.end()) {
                m_mixedCacheBytes -= EstimateMixedReplyBytes(it->second);
                m_mixedCache.erase(it);
            }
        }
        m_mixedCache.emplace(key, reply);
        m_mixedCacheOrder.push_back(key);
        m_mixedCacheBytes += bytes;
    }

    void storeCachedLegacyEvidence(const std::string& key, const LegacyEvidence& evidence) {
        if (key.empty()) return;
        auto existing = m_legacyEvidenceCache.find(key);
        if (existing != m_legacyEvidenceCache.end()) {
            existing->second.evidence = evidence;
            m_legacyEvidenceLru.splice(
                m_legacyEvidenceLru.begin(), m_legacyEvidenceLru,
                existing->second.lru);
            return;
        }
        while (m_legacyEvidenceCache.size() >= LEGACY_EVIDENCE_CACHE_LIMIT) {
            if (m_legacyEvidenceLru.empty()) return;
            const std::string victim = m_legacyEvidenceLru.back();
            m_legacyEvidenceLru.pop_back();
            auto victimIt = m_legacyEvidenceCache.find(victim);
            if (victimIt == m_legacyEvidenceCache.end()) continue;
            m_legacyEvidenceCache.erase(victimIt);
            ++m_legacyEvidenceCacheEvictions;
        }
        auto lruIt = m_legacyEvidenceLru.insert(m_legacyEvidenceLru.begin(), key);
        m_legacyEvidenceCache.emplace(
            key, LegacyEvidenceCacheEntry{evidence, lruIt});
    }

    bool restoreCachedLegacyEvidence(const std::string& key, LegacyEvidence* out) {
        if (!out) return false;
        auto it = m_legacyEvidenceCache.find(key);
        if (it == m_legacyEvidenceCache.end()) return false;
        *out = it->second.evidence;
        m_legacyEvidenceLru.splice(
            m_legacyEvidenceLru.begin(), m_legacyEvidenceLru,
            it->second.lru);
        return true;
    }

    void SynchronizeServiceIdentity() {
        if (!m_dict.serviceMetadataKnown()) return;
        ObservedServiceIdentity current;
        current.known = true;
        current.capability = m_dict.serviceCapability();
        current.fingerprint = m_dict.serviceGenerationFingerprint();
        current.index_version = m_dict.mixedIndexVersion();
        if (m_observedServiceIdentity.known &&
            (current.capability != m_observedServiceIdentity.capability ||
             current.fingerprint != m_observedServiceIdentity.fingerprint ||
             current.index_version != m_observedServiceIdentity.index_version)) {
            clearCandidateCache();
            clearMixedCache();
            clearMixedSnapshotState();
            m_mixedBackoffUntilMs = 0;
            m_mixedBackoffMs = 0;
            m_incrementalDecoder.reset();
            resetContinuationState();
        }
        m_observedServiceIdentity = current;
    }

    void TryScheduleMixedPinyin(bool legacyTransportHealthy,
                                bool allow_network_query = true) {
        if (!m_mixedPinyinSchedulingEnabled) {
            m_lastMixedDispatchState = MixedQueryDispatchState::Disabled;
            return;
        }
        if (!m_pSettings || m_pSettings->inputMode != InputMode::FullPinyin ||
            isVModeInputActive() || !m_session.hasInput()) {
            m_lastMixedDispatchState = MixedQueryDispatchState::NotApplicable;
            return;
        }
        if (!legacyTransportHealthy) {
            m_lastMixedDispatchState =
                MixedQueryDispatchState::LegacyTransportUnhealthy;
            return;
        }
        if (!ShouldQueryMixedPinyin(m_lastLegacyEvidence, true, true, false,
                                    m_session.rawInput().empty(), true)) {
            m_lastMixedDispatchState = MixedQueryDispatchState::ProtectedByEvidence;
            return;
        }
        if (!m_dict.serviceMetadataKnown()) {
            m_lastMixedDispatchState = MixedQueryDispatchState::NotProbed;
            return;
        }
        if (!m_dict.mixedQuerySupported()) {
            m_lastMixedDispatchState = MixedQueryDispatchState::UnsupportedService;
            return;
        }

        const std::string encoded = m_session.encodeWithExplicitBoundaries();
        MixedQueryRequestContext request;
        request.raw_input = m_session.rawInput();
        request.encoded_input = encoded;
        request.lookup_key = m_lookupKey;
        request.session_generation = m_session.generation();
        request.commit_generation = m_session.commitGeneration();
        request.dict_data_epoch = m_dict.dataEpoch();
        request.input_mode = static_cast<uint32_t>(m_pSettings->inputMode);
        request.double_pinyin_scheme =
            static_cast<uint32_t>(m_pSettings->doublePinyinScheme);
        request.valid = true;

        if (request.raw_input.size() > IPC_MAX_MIXED_RAW_LEN ||
            request.encoded_input.size() + 1 > IPC_MIXED_REQUEST_DATA_SIZE) {
            ++m_mixedLocalDeferred;
            MixedPinyinReply deferred;
            deferred.transport = MixedQueryTransport::LocalDeferred;
            deferred.status = MixedSearchStatus::Deferred;
            deferred.flags = IPC_MIXED_REPLY_DEFERRED;
            deferred.error_code = IPC_ERROR_NONE;
            m_lastMixedSnapshot.valid = true;
            m_lastMixedSnapshot.request = request;
            m_lastMixedSnapshot.legacy_evidence_kind =
                static_cast<uint32_t>(m_lastLegacyEvidence.kind);
            m_lastMixedSnapshot.reply = std::move(deferred);
            m_lastMixedDispatchState = MixedQueryDispatchState::LocalDeferred;
            return;
        }

        const std::string cacheKey = makeMixedCacheKey(m_lookupKey);
        MixedPinyinReply cached;
        if (restoreCachedMixed(cacheKey, &cached)) {
            ++m_mixedCacheHits;
            m_lastMixedSnapshot.valid = true;
            m_lastMixedSnapshot.request = request;
            m_lastMixedSnapshot.cache_key = cacheKey;
            m_lastMixedSnapshot.legacy_evidence_kind =
                static_cast<uint32_t>(m_lastLegacyEvidence.kind);
            m_lastMixedSnapshot.reply = std::move(cached);
            m_lastMixedDispatchState = MixedQueryDispatchState::CacheHit;
            return;
        }

        if (!allow_network_query) {
            // Candidate-cache restore already contains the final mixed
            // candidates. If the smaller mixed cache was evicted, do not issue
            // an extra IPC request just to rebuild diagnostics.
            return;
        }
        if (m_mixedBackoffUntilMs != 0 &&
            GetTickCount64() < m_mixedBackoffUntilMs) {
            m_lastMixedDispatchState = MixedQueryDispatchState::Backoff;
            return;
        }

        request.request_sequence = ++m_mixedRequestSequence;
        const uint64_t sentBefore = m_dict.mixedRequestsSent();
        MixedPinyinReply reply = m_dict.queryMixedPinyin(encoded);
        if (m_dict.mixedRequestsSent() > sentBefore) ++m_mixedQueryAttempts;

        if (m_mixedRequestSequence != request.request_sequence ||
            !isMixedRequestCurrent(request)) {
            ++m_mixedStaleRepliesDropped;
            SynchronizeServiceIdentity();
            clearMixedSnapshotState();
            m_lastMixedDispatchState = MixedQueryDispatchState::StaleDiscarded;
            return;
        }

        m_lastMixedSnapshot.valid = true;
        m_lastMixedSnapshot.request = request;
        m_lastMixedSnapshot.cache_key = cacheKey;
        m_lastMixedSnapshot.legacy_evidence_kind =
            static_cast<uint32_t>(m_lastLegacyEvidence.kind);
        m_lastMixedSnapshot.reply = reply;
        m_lastMixedDispatchState = MixedQueryDispatchState::Queried;

        if (reply.transport == MixedQueryTransport::Unsupported) {
            m_lastMixedDispatchState =
                MixedQueryDispatchState::UnsupportedService;
        } else if (reply.transport == MixedQueryTransport::LocalDeferred) {
            ++m_mixedLocalDeferred;
            m_lastMixedDispatchState = MixedQueryDispatchState::LocalDeferred;
        } else if (reply.transport == MixedQueryTransport::Ok &&
                   reply.HasUsableSearch()) {
            ++m_mixedQuerySuccesses;
            m_mixedBackoffUntilMs = 0;
            m_mixedBackoffMs = 0;
            if (reply.IsCacheable()) storeCachedMixed(cacheKey, reply);
        } else {
            if (reply.transport == MixedQueryTransport::Timeout) {
                ++m_mixedQueryTimeouts;
            }
            m_mixedBackoffMs = m_mixedBackoffMs == 0
                ? 250u : (std::min)(2000u, m_mixedBackoffMs * 2u);
            m_mixedBackoffUntilMs = GetTickCount64() + m_mixedBackoffMs;
        }
    }

    static CandidateSearchStatus MapMixedSearchStatus(MixedSearchStatus status) {
        switch (status) {
            case MixedSearchStatus::Complete:
                return CandidateSearchStatus::Complete;
            case MixedSearchStatus::Partial:
                return CandidateSearchStatus::Partial;
            case MixedSearchStatus::Deferred:
                return CandidateSearchStatus::Deferred;
            case MixedSearchStatus::Unsupported:
            case MixedSearchStatus::Error:
            case MixedSearchStatus::InvalidInput:
            default:
                return CandidateSearchStatus::Unavailable;
        }
    }

    static CandidateMatchKind MapMixedMatchKind(std::uint8_t kind) {
        switch (static_cast<MixedCandidateKind>(kind)) {
            case MixedCandidateKind::FullDictionaryWord:
                return CandidateMatchKind::MixedDictionaryWord;
            case MixedCandidateKind::ComposedSentence:
                return CandidateMatchKind::MixedComposedSentence;
            case MixedCandidateKind::Prefix:
                return CandidateMatchKind::MixedPrefix;
            default:
                return CandidateMatchKind::Legacy;
        }
    }

    int mixedUserFrequency(const std::string& canonical_key,
                           const std::string& word) const {
        if (canonical_key.empty() || word.empty()) return 0;
        auto it = m_userDict.find(canonical_key);
        if (it == m_userDict.end()) return 0;
        int best = 0;
        for (const auto& entry : it->second) {
            if (entry.first == word) best = (std::max)(best, entry.second);
        }
        return best;
    }

    std::vector<CandidateMeta> BuildMixedCandidates(
        std::size_t raw_length,
        const std::string& continuation_anchor) const {
        std::vector<CandidateMeta> result;
        if (!m_lastMixedSnapshot.valid ||
            !m_lastMixedSnapshot.reply.HasUsableSearch()) {
            return result;
        }
        const MixedPinyinReply& reply = m_lastMixedSnapshot.reply;
        const CandidateSearchStatus searchStatus =
            MapMixedSearchStatus(reply.status);
        auto spanKey = [](const std::string& word, std::size_t rawEnd) {
            std::string key = word;
            key.push_back('\0');
            key.append(std::to_string(rawEnd));
            return key;
        };
        std::unordered_set<std::string> emittedSpans;
        emittedSpans.reserve(reply.candidates.size() + 16);
        result.reserve(reply.candidates.size());
        for (std::size_t sourceIndex = 0;
             sourceIndex < reply.candidates.size(); ++sourceIndex) {
            const auto& source = reply.candidates[sourceIndex];
            if (source.word.empty() || source.canonical_key.empty() ||
                source.canonical_syllables.empty()) {
                continue;
            }
            if (source.raw_begin != 0 || source.raw_end == 0 ||
                source.raw_end > raw_length || source.syllable_count == 0 ||
                source.token_count == 0) {
                continue;
            }
            const CandidateMatchKind matchKind =
                MapMixedMatchKind(source.kind);
            if (matchKind == CandidateMatchKind::Legacy) continue;

            MixedCandidateInput input;
            input.text = source.word;
            input.canonical_key = source.canonical_key;
            input.canonical_syllables = source.canonical_syllables;
            input.system_frequency = source.frequency;
            input.user_frequency =
                mixedUserFrequency(source.canonical_key, source.word);
            input.raw_begin = source.raw_begin;
            input.raw_end = source.raw_end;
            input.syllable_count = source.syllable_count;
            input.token_count = source.token_count;
            input.initial_count = source.initial_count;
            input.match_kind = matchKind;
            input.search_status = searchStatus;
            input.search_flags = reply.flags;
            input.mixed_source_rank = static_cast<std::uint32_t>(sourceIndex);
            input.continuation_match =
                !continuation_anchor.empty() &&
                source.word.rfind(continuation_anchor, 0) == 0;
            input.continuation_exact =
                !continuation_anchor.empty() &&
                source.word == continuation_anchor;
            result.push_back(CandidateAssembler::MakeMixedCandidate(input));
            emittedSpans.insert(spanKey(source.word, source.raw_end));
        }

        // M4: the Service has already truncated its system candidates.  Rebuild
        // learned words from canonical keys locally and let them enter the
        // existing assembler/dedupe/quota pipeline without enlarging Service.
        const bool usableForRecall =
            reply.transport == MixedQueryTransport::Ok &&
            (reply.status == MixedSearchStatus::Complete ||
             reply.status == MixedSearchStatus::Partial);
        if (!usableForRecall || m_userDict.empty() || raw_length == 0) {
            return result;
        }
        MixedInput parsed;
        if (!ParseMixedInput(m_session.encodeWithExplicitBoundaries(), &parsed) ||
            parsed.raw.size() != raw_length) {
            return result;
        }

        struct LearnedRecall {
            std::string word;
            std::string canonical_key;
            std::string canonical_syllables;
            int user_frequency = 0;
            int initial_count = 0;
            std::size_t raw_end = 0;
            std::size_t syllable_count = 0;
            bool complete_raw = false;
        };
        if (!m_learnedMixedRecallIndex ||
            m_learnedMixedRecallIndexEpoch != m_userDictEpoch) {
            m_learnedMixedRecallIndex =
                std::make_unique<pinyin_learned_recall::LearnedMixedRecallIndex>();
            m_learnedMixedRecallIndex->Build(m_userDict);
            m_learnedMixedRecallIndexEpoch = m_userDictEpoch;
        }
        std::vector<pinyin_learned_recall::LearnedMixedEntry> matches;
        m_learnedMixedRecallIndex->Match(parsed, &matches);
        std::vector<LearnedRecall> learned;
        learned.reserve(matches.size());
        for (const auto& matched : matches) {
            if (matched.word.empty() || matched.user_frequency <= 0) continue;
            if (pinyin_learned_recall::Utf8CharCount(matched.word) !=
                matched.syllable_count) {
                continue;
            }
            LearnedRecall recall;
            recall.word = matched.word;
            recall.canonical_key = matched.canonical_key;
            recall.canonical_syllables = matched.canonical_syllables;
            recall.user_frequency = matched.user_frequency;
            recall.initial_count = matched.initial_count;
            recall.raw_end = matched.raw_end;
            recall.syllable_count = matched.syllable_count;
            recall.complete_raw = matched.complete_raw;
            learned.push_back(std::move(recall));
        }
        if (learned.empty()) return result;
        std::sort(learned.begin(), learned.end(),
                  [](const LearnedRecall& left, const LearnedRecall& right) {
                      if (left.complete_raw != right.complete_raw) {
                          return left.complete_raw;
                      }
                      if (left.raw_end != right.raw_end) {
                          return left.raw_end > right.raw_end;
                      }
                      if (left.user_frequency != right.user_frequency) {
                          return left.user_frequency > right.user_frequency;
                      }
                      if (left.canonical_key != right.canonical_key) {
                          return left.canonical_key < right.canonical_key;
                      }
                      return left.word < right.word;
                  });
        constexpr std::size_t kMaxLearnedRecall = 64;
        std::unordered_set<std::string> addedSpans;
        addedSpans.reserve((std::min)(learned.size(), kMaxLearnedRecall));
        std::size_t added = 0;
        for (const LearnedRecall& recall : learned) {
            if (added >= kMaxLearnedRecall) break;
            const std::string key = spanKey(recall.word, recall.raw_end);
            if (emittedSpans.count(key) != 0 || !addedSpans.insert(key).second) {
                continue;
            }
            MixedCandidateInput input;
            input.text = recall.word;
            input.canonical_key = recall.canonical_key;
            input.canonical_syllables = recall.canonical_syllables;
            input.system_frequency = 0;
            input.user_frequency = recall.user_frequency;
            input.raw_begin = 0;
            input.raw_end = recall.raw_end;
            input.syllable_count = recall.syllable_count;
            input.token_count = 1;
            input.initial_count = recall.initial_count;
            input.match_kind = recall.complete_raw
                ? CandidateMatchKind::MixedDictionaryWord
                : CandidateMatchKind::MixedPrefix;
            input.search_status = searchStatus;
            input.search_flags = reply.flags;
            input.continuation_match =
                !continuation_anchor.empty() &&
                recall.word.rfind(continuation_anchor, 0) == 0;
            input.continuation_exact =
                !continuation_anchor.empty() &&
                recall.word == continuation_anchor;
            result.push_back(CandidateAssembler::MakeMixedCandidate(input));
            ++added;
        }
        return result;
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
        m_legacyEvidenceCache.clear();
        m_legacyEvidenceLru.clear();
    }

    bool MixedDispatchAllowsCandidateCache() const {
        if (!m_mixedPinyinSchedulingEnabled) return true;
        switch (m_lastMixedDispatchState) {
            case MixedQueryDispatchState::Idle:
            case MixedQueryDispatchState::Disabled:
            case MixedQueryDispatchState::NotApplicable:
            case MixedQueryDispatchState::ProtectedByEvidence:
            case MixedQueryDispatchState::UnsupportedService:
            case MixedQueryDispatchState::CacheHit:
                return true;
            case MixedQueryDispatchState::Queried:
                return m_lastMixedSnapshot.valid &&
                       m_lastMixedSnapshot.reply.IsCacheable();
            case MixedQueryDispatchState::NotProbed:
            case MixedQueryDispatchState::LegacyTransportUnhealthy:
            case MixedQueryDispatchState::LocalDeferred:
            case MixedQueryDispatchState::StaleDiscarded:
            case MixedQueryDispatchState::Backoff:
            default:
                return false;
        }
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
        clearMixedCache();
        clearMixedSnapshotState();
        m_mixedBackoffUntilMs = 0;
        m_mixedBackoffMs = 0;
        m_observedServiceIdentity = {};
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
        const std::uint64_t dictEpoch = m_dict.dataEpoch();
        auto cacheIt = m_sylCache.find(syl);
        if (cacheIt != m_sylCache.end() &&
            cacheIt->second.queryEpoch == dictEpoch) {
            ++m_sylCacheStats.hits;
            cachedEntries = &cacheIt->second.entries;
            TouchSyllableCache(cacheIt);
        } else {
            if (cacheIt == m_sylCache.end()) {
                ++m_sylCacheStats.misses;
            } else {
                ++m_sylCacheStats.revalidations;
                ++m_sylCacheStats.stale_hits;
                // Never feed an old-epoch syllable snapshot into the current
                // candidate graph. It may only be replaced by a successful
                // lookup in the current epoch.
            }
            if (m_dict.isReady() &&
                dictEpoch != m_sylCacheFailedEpoch) {
                auto entries = m_dict.find(syl);
                if (m_dict.lastQuerySucceeded()) {
                    m_sylCacheFailedEpoch = 0;
                    cachedEntries = StoreSyllableCacheEntry(
                        syl, std::move(entries));
                } else if (m_dict.lastQueryBlockedByPending()) {
                    // A mixed request still owns the IPC channel. Treat this
                    // update as temporary: do not use stale-epoch data and do
                    // not cache the resulting fallback candidate list.
                    m_legacyQueryBlockedByMixed = true;
                    ++m_sylCacheStats.rejected_failures;
                } else {
                    m_sylCacheFailedEpoch = dictEpoch;
                    ++m_sylCacheStats.rejected_failures;
                }
            } else {
                ++m_sylCacheStats.rejected_failures;
                if (m_dict.lastQueryBlockedByPending()) {
                    m_legacyQueryBlockedByMixed = true;
                }
            }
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

        m_candidates.clear();
        m_legacyQueryBlockedByMixed = false;
        m_lastMixedSnapshot = MixedPinyinSnapshot{};
        m_lastMixedDispatchState = MixedQueryDispatchState::Idle;
        m_lastLegacyEvidence = LegacyEvidence{};
        m_pageIndex = 0;
        m_vModeCandidates = false;
        if (!m_session.hasInput()) {
            m_lookupKey.clear();
            resetContinuationState();
            return;
        }

        m_lookupKey.clear();
        if (isVModeInputActive()) {
            m_lastMixedDispatchState = MixedQueryDispatchState::NotApplicable;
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
            m_lastMixedDispatchState = MixedQueryDispatchState::NotApplicable;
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
        std::vector<pinyin_syllables::SyllableSegment> segments =
            pinyin_syllables::Segment(lookup);
        bool explicitBoundaryCompatible = false;
        const bool fullPinyinMode =
            !m_pSettings || m_pSettings->inputMode != InputMode::DoublePinyin;
        if (fullPinyinMode && !m_session.explicitBoundaries().empty()) {
            std::set<std::size_t> cuts = m_session.explicitBoundaries();
            cuts.insert(0);
            cuts.insert(lookup.size());
            std::vector<pinyin_syllables::SyllableSegment> boundarySegments;
            bool valid = true;
            std::size_t previous = 0;
            for (std::size_t cut : cuts) {
                if (cut <= previous) continue;
                if (cut > lookup.size()) {
                    valid = false;
                    break;
                }
                const std::string_view chunk(
                    lookup.data() + previous, cut - previous);
                std::vector<pinyin_syllables::SyllableSegment> part =
                    pinyin_syllables::Segment(chunk);
                if (part.empty()) {
                    valid = false;
                    break;
                }
                for (pinyin_syllables::SyllableSegment segment : part) {
                    if (segment.begin > segment.end ||
                        segment.end > chunk.size()) {
                        valid = false;
                        break;
                    }
                    segment.begin += previous;
                    segment.end += previous;
                    boundarySegments.push_back(segment);
                }
                if (!valid) break;
                previous = cut;
            }
            if (valid && previous == lookup.size() &&
                !boundarySegments.empty()) {
                segments = std::move(boundarySegments);
                explicitBoundaryCompatible = true;
            }
        }
        const std::size_t syllableCount = (std::max)(
            static_cast<std::size_t>(1), segments.size());
        const bool completeKey =
            !segments.empty() &&
            std::all_of(segments.begin(), segments.end(),
                [](const auto& segment) { return segment.complete; });
        const bool incompleteTail =
            !segments.empty() && !segments.back().complete;
        const auto boundaryCompatibleWord = [&](const std::string& word) {
            if (!explicitBoundaryCompatible) return true;
            return pinyin_learned_recall::Utf8CharCount(word) == syllableCount;
        };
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
        bool auxiliaryExactQueryFailed = false;
        auto recordLegacyQuery = [&]() -> bool {
            if (m_dict.lastQuerySucceeded()) return true;
            if (m_dict.lastQueryBlockedByPending()) {
                m_legacyQueryBlockedByMixed = true;
                return true;
            }
            return false;
        };
        const std::string candidateCacheKey = makeCandidateCacheKey(lookup);
        if (!appendCompatible && m_dict.isReady() &&
            m_legacyEvidenceCache.find(candidateCacheKey) !=
                m_legacyEvidenceCache.end() &&
            restoreCachedCandidates(candidateCacheKey)) {
            restoreCachedLegacyEvidence(candidateCacheKey, &m_lastLegacyEvidence);
            rememberCandidateState(
                lookup, rawLength, completeKey, appendCompatible);
            TryScheduleMixedPinyin(true, false);
            return;
        }

        // The service returns exact-first-then-prefix order. Complete keys
        // track exact words separately; incomplete keys rerank completion
        // results by frequency and the last stable phrase.
        std::unordered_set<std::string> seen;
        std::vector<std::pair<std::string,int>> dictVec;
        std::vector<std::pair<std::string,int>> fuzzyVec;
        std::vector<CandidateMeta> typoCompletions;
        std::unordered_set<std::string> exactWords;
        std::unordered_set<std::string> evidenceExactWords;
        std::unordered_map<std::string, int> learnedWeights;
        std::unordered_map<std::string, int> dictionaryFrequencies;
        bool hasUserExact = false;
        bool hasSystemExact = false;
        bool exactClassificationUnknown = false;

        // 1. Learned choices for this exact pinyin key lead the page. Their
        // weight is independent from dictionary frequency, so it cannot be
        // drowned out by a large system-dictionary score.
        auto uit = m_userDict.find(lookup);
        if (uit != m_userDict.end()) {
            for (const auto& entry : uit->second) {
                if (!boundaryCompatibleWord(entry.first)) continue;
                hasUserExact = true;
                evidenceExactWords.insert(entry.first);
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
                                 recordLegacyQuery();
        if (explicitBoundaryCompatible) {
            entries.erase(
                std::remove_if(entries.begin(), entries.end(),
                    [&](const auto& entry) {
                        return !boundaryCompatibleWord(entry.word);
                    }),
                entries.end());
        }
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
                                     recordLegacyQuery();
            if (explicitBoundaryCompatible) {
                exactEntries.erase(
                    std::remove_if(exactEntries.begin(), exactEntries.end(),
                        [&](const auto& entry) {
                            return !boundaryCompatibleWord(entry.word);
                        }),
                    exactEntries.end());
            }
            hasSystemExact = !exactEntries.empty();
            for (const auto& entry : exactEntries) {
                evidenceExactWords.insert(entry.word);
                int& systemFrequency = dictionaryFrequencies[entry.word];
                systemFrequency = (std::max)(systemFrequency, entry.freq);
                exactWords.insert(entry.word);
                if (seen.insert(entry.word).second)
                    dictVec.push_back({entry.word, entry.freq});
            }
        } else if (!hasUserExact && !entries.empty()) {
            // Explicit abbreviation keys are stored as ordinary exact keys.
            // For a non-complete key, the primary query cannot distinguish an
            // exact abbreviation such as "xz" from a prefix. Perform a
            // classification-only exact lookup; it never changes dictVec or
            // candidate scores. If it fails/blocked, treat the result as
            // prefix evidence and let mixed decoding remain available.
            auto exactEntries = m_dict.findExact(lookup);
            if (m_dict.lastQueryBlockedByPending()) {
                m_legacyQueryBlockedByMixed = true;
                auxiliaryExactQueryFailed = true;
                exactClassificationUnknown = true;
            } else if (!m_dict.lastQuerySucceeded()) {
                // This lookup is classification-only: failure must not alter
                // the already-computed legacy candidate set or decoder state.
                auxiliaryExactQueryFailed = true;
                exactClassificationUnknown = true;
            } else {
                hasSystemExact = !exactEntries.empty();
                for (const auto& entry : exactEntries) {
                    evidenceExactWords.insert(entry.word);
                }
            }
        }
        for (const auto& entry : exactWords) {
            evidenceExactWords.insert(entry);
        }

        // 3b. Automatic full-pinyin typo correction. Expand each wrong token
        // through pinyin_typo.tsv, then reuse the normal legacy dictionary
        // query/scoring path for every corrected key. Ambiguous wrong spellings
        // deliberately fan out to all corrected syllables; dictionary frequency
        // and the existing context model decide which words are shown.
        if (fullPinyinMode && m_pSettings &&
            m_pSettings->autoPinyinCorrection && m_pinyinTypoMap &&
            !m_pinyinTypoMap->empty()) {
            constexpr std::size_t kMaxTypoVariants = 32;
            constexpr double kAutoCorrectionPenalty = 0.25;
            struct TypoWordChoice {
                std::string word;
                int system_frequency = 0;
                int user_frequency = 0;
                bool exact = false;
                std::string canonical_key;
                std::string canonical_syllables;
                std::size_t syllable_count = 0;
            };
            std::unordered_map<std::string, TypoWordChoice> typoChoices;
            auto consider = [&](const std::string& word,
                                int systemFrequency,
                                int userFrequency,
                                bool exact,
                                const pinyin_typo::Expansion& variant) {
                if (word.empty() || seen.find(word) != seen.end()) return;
                TypoWordChoice& current = typoChoices[word];
                const bool first = current.word.empty();
                const int previousSystem = current.system_frequency;
                const int previousUser = current.user_frequency;
                if (first) current.word = word;
                current.system_frequency =
                    (std::max)(current.system_frequency, systemFrequency);
                current.user_frequency =
                    (std::max)(current.user_frequency, userFrequency);
                bool preferMetadata = first;
                if (!preferMetadata) {
                    if (exact != current.exact) {
                        preferMetadata = exact;
                    } else if (systemFrequency != previousSystem) {
                        preferMetadata = systemFrequency > previousSystem;
                    } else if (userFrequency != previousUser) {
                        preferMetadata = userFrequency > previousUser;
                    } else {
                        preferMetadata = variant.key < current.canonical_key;
                    }
                }
                if (preferMetadata) {
                    current.exact = exact;
                    current.canonical_key =
                        variant.complete ? variant.key : std::string();
                    current.canonical_syllables =
                        variant.complete ? variant.canonical_syllables : std::string();
                    current.syllable_count = variant.syllable_count;
                } else {
                    current.exact = current.exact || exact;
                }
            };

            const auto variants =
                m_pinyinTypoMap->expand(lookup, kMaxTypoVariants);
            for (const auto& variant : variants) {
                if (variant.key.empty() || variant.syllable_count == 0) continue;
                auto variantEntries = m_dict.find(variant.key);
                const bool variantQueryOk = recordLegacyQuery();
                m_dictQueriesSucceeded = m_dictQueriesSucceeded && variantQueryOk;
                if (!variantQueryOk) break;

                std::unordered_set<std::string> exactForVariant;
                if (variant.complete && !variantEntries.empty()) {
                    auto exactEntries = m_dict.findExact(variant.key);
                    const bool exactQueryOk = recordLegacyQuery();
                    m_dictQueriesSucceeded = m_dictQueriesSucceeded && exactQueryOk;
                    if (!exactQueryOk) break;
                    for (const auto& exact : exactEntries) {
                        exactForVariant.insert(exact.word);
                    }
                }
                for (const auto& entry : variantEntries) {
                    const bool exactWord = variant.complete &&
                        exactForVariant.find(entry.word) != exactForVariant.end();
                    consider(entry.word, entry.freq, 0, exactWord, variant);
                }
                auto userIt = m_userDict.find(variant.key);
                if (userIt != m_userDict.end()) {
                    for (const auto& learned : userIt->second) {
                        consider(learned.first, 0, learned.second,
                                 variant.complete, variant);
                    }
                }
            }

            for (auto& kv : typoChoices) {
                TypoWordChoice& choice = kv.second;
                const bool continuationMatch =
                    !continuationAnchor.empty() &&
                    choice.word.rfind(continuationAnchor, 0) == 0;
                CandidateMeta candidate = CandidateAssembler::MakeInputCompletion(
                    choice.word, choice.system_frequency, rawLength,
                    choice.syllable_count, choice.exact, continuationMatch,
                    choice.user_frequency);
                // Keep the original spelling ahead without suppressing a real
                // correction. Corrections remain exact words in their own tier.
                candidate.score.path_score -= kAutoCorrectionPenalty;
                candidate.score.total_score = candidate.score.path_score;
                candidate.score.continuation_exact =
                    !continuationAnchor.empty() &&
                    choice.word == continuationAnchor;
                candidate.canonical_key = choice.canonical_key;
                candidate.canonical_syllables = choice.canonical_syllables;
                typoCompletions.push_back(std::move(candidate));
                seen.insert(choice.word);
            }
        }

        bool hasPrefixEntries = false;
        if (!entries.empty()) {
            if (exactClassificationUnknown) {
                hasPrefixEntries = true;
            } else {
                for (const auto& entry : entries) {
                    if (evidenceExactWords.find(entry.word) ==
                        evidenceExactWords.end()) {
                        hasPrefixEntries = true;
                        break;
                    }
                }
            }
        }

        // 4. Fuzzy pinyin variants — penalized fallback only.
        auto fuzzyVariants = getFuzzyVariants(lookup);
        for (auto& fv : fuzzyVariants) {
            auto fe = m_dict.find(fv);
            m_dictQueriesSucceeded = m_dictQueriesSucceeded &&
                                     recordLegacyQuery();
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
            [this, &recordLegacyQuery](const std::string& key) {
                auto entries = lookupExactForLattice(key);
                m_dictQueriesSucceeded = m_dictQueriesSucceeded &&
                                         recordLegacyQuery();
                return entries;
            });
        const bool hasCoherentComposition = !lattice.full_sentence.empty();
        std::size_t bestFullRawEnd = 0;
        for (const auto& candidate : lattice.full_sentence) {
            if (candidate.consumed_raw.valid) {
                bestFullRawEnd = (std::max)(
                    bestFullRawEnd,
                    (std::min)(candidate.consumed_raw.end, rawLength));
            }
        }
        std::size_t bestPrefixRawEnd = 0;
        for (const auto& candidate : lattice.prefixes) {
            if (candidate.consumed_raw.valid) {
                bestPrefixRawEnd = (std::max)(
                    bestPrefixRawEnd,
                    (std::min)(candidate.consumed_raw.end, rawLength));
            }
        }

        // 6. Compose unfinished tails into full-span predictions. The previous
        // stable segmentation receives a small ranking bonus below, but it is
        // not a hard gate: a stronger whole-word completion may use a different
        // segmentation once newly typed letters make it competitive.
        std::vector<std::pair<std::string, int>> composedVec;
        if (incompleteTail || lookup.size() >= 8 || dictVec.empty()) {
            auto composed = m_dict.compose(lookup);
            m_dictQueriesSucceeded = m_dictQueriesSucceeded &&
                                     recordLegacyQuery();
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
        lattice.full_sentence.insert(
            lattice.full_sentence.end(),
            std::make_move_iterator(typoCompletions.begin()),
            std::make_move_iterator(typoCompletions.end()));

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

        // Synchronize the Service dictionary identity after all legacy
        // queries. A seamless generation switch invalidates both legacy and
        // mixed caches before this update stores or schedules new results.
        SynchronizeServiceIdentity();

        const bool hasPrefixResults = hasPrefixEntries || !lattice.prefixes.empty();
        LegacyEvidenceInput evidenceInput;
        evidenceInput.complete_key = completeKey;
        evidenceInput.incomplete_tail = incompleteTail;
        evidenceInput.has_exact_full = completeKey && (hasSystemExact || hasUserExact);
        evidenceInput.has_exact_abbrev = !completeKey && (hasSystemExact || hasUserExact);
        evidenceInput.has_prefix_results = hasPrefixResults;
        evidenceInput.has_coherent_composition = hasCoherentComposition;
        evidenceInput.has_speculative_composition = !composedVec.empty();
        evidenceInput.has_dp_fallback = !dpVec.empty();
        evidenceInput.has_fuzzy_fallback = !fuzzyVec.empty();
        evidenceInput.raw_length = rawLength;
        evidenceInput.best_full_raw_end = bestFullRawEnd;
        evidenceInput.best_prefix_raw_end = bestPrefixRawEnd;
        m_lastLegacyEvidence = ClassifyLegacyEvidence(evidenceInput);

        // T4: schedule mode 3 before final assembly so mixed candidates can
        // participate in the same dedupe/ranking/quota pipeline as legacy
        // candidates, without changing m_lookupKey or the legacy pools.
        TryScheduleMixedPinyin(
            m_dictQueriesSucceeded && !m_legacyQueryBlockedByMixed &&
                !auxiliaryExactQueryFailed);
        std::vector<CandidateMeta> mixedCandidates =
            BuildMixedCandidates(rawLength, continuationAnchor);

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
        ContextModel::Apply(
            mixedCandidates, m_session.contextState(), m_lookupKey);

        std::vector<CandidateMeta> assembled = CandidateAssembler::Assemble(
            std::move(lattice),
            std::move(fallback),
            std::move(mixedCandidates),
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
        } else if (!m_legacyQueryBlockedByMixed &&
                   MixedDispatchAllowsCandidateCache()) {
            storeCachedCandidates(candidateCacheKey);
            storeCachedLegacyEvidence(candidateCacheKey, m_lastLegacyEvidence);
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

    std::optional<CommitPlan> prepareCandidateCommitGlobal(int globalIdx) {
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

    std::optional<CommitPlan> prepareCandidateCommit(int index) {
        return prepareCandidateCommitGlobal(m_pageIndex * getPageSize() + index);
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
            std::string learningKey;
            if (!selected.canonical_key.empty()) {
                // Use the complete canonical pronunciation for mixed or
                // mixed-deduped candidates; never persist the raw mixed key.
                learningKey = CompositionController::CanonicalLearningKey(selected);
            } else {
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
                learningKey = std::move(lowerKey);
            }

            // Learning is memory-only here. Persistence is deferred to TSF
            // Deactivate, so candidate commits never perform disk I/O.
            if (!learningKey.empty()) {
                reinforceUserCandidate(learningKey, selected.text);
            }
        }

        // Committing is centralized in CPinyinTextService so normal and partial
        // commits use exactly one conversion pass.
        std::string result = selected.text;
        clear();
        return result;
    }
};
