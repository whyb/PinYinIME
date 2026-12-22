#pragma once
// shared/professional_dictionary_store.h — Maps precompiled WhybPinyinDict
// v3 binaries and queries only the dictionaries selected by the 49-bit mask.
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dict_binary.h"
#include "professional_dictionaries.h"
#include "runtime_paths.h"
#include "unique_handle.h"

class ProfessionalDictionarySet {
public:
    struct LookupCandidates {
        std::vector<std::pair<std::string, int>> exact;
        std::vector<std::pair<std::string, int>> prefix;
    };

    ProfessionalDictionarySet() = default;
    ProfessionalDictionarySet(const ProfessionalDictionarySet&) = delete;
    ProfessionalDictionarySet& operator=(const ProfessionalDictionarySet&) = delete;

    std::size_t loadDirectory(const std::wstring& generationDirectory) {
        reset();
        if (generationDirectory.empty()) return 0;
        const std::wstring professionalDirectory =
            pinyin_paths::JoinPath(generationDirectory, L"professional");
        for (std::size_t i = 0; i < kProfessionalDictionaryCount; ++i) {
            const std::wstring path = pinyin_paths::JoinPath(
                professionalDirectory, kProfessionalDictionaries[i].compiledFileName);
            unique_handle file(CreateFileW(
                path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!file.valid()) continue;
            unique_handle mapping(CreateFileMappingW(
                file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
            if (!mapping.valid()) continue;
            void* view = MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0);
            if (!view) continue;
            BinaryDictReader reader;
            if (!reader.attach(view) || reader.entryCount() == 0) {
                UnmapViewOfFile(view);
                continue;
            }
            Entry& entry = m_entries[i];
            entry.mapping = std::move(mapping);
            entry.view.reset(view);
            entry.reader = reader;
            entry.loaded = true;
        }
        return loadedCount();
    }

    void reset() {
        for (Entry& entry : m_entries) {
            entry.loaded = false;
            entry.reader = BinaryDictReader{};
            entry.view.reset();
            entry.mapping.reset();
        }
    }

    std::size_t loadedCount() const {
        std::size_t count = 0;
        for (const Entry& entry : m_entries) {
            if (entry.loaded) ++count;
        }
        return count;
    }

    bool isLoaded(std::size_t index) const {
        return index < kProfessionalDictionaryCount && m_entries[index].loaded;
    }

    std::vector<std::pair<std::string, int>> queryExact(
        const std::string& key,
        std::uint64_t mask,
        std::size_t maxResults = 64) const {
        return query(key, mask, 0, maxResults, true).exact;
    }

    LookupCandidates queryLookup(const std::string& key,
                                 std::uint64_t mask,
                                 std::size_t perDictionaryLimit = 16,
                                 std::size_t maxResults = 64) const {
        return query(key, mask, perDictionaryLimit, maxResults, false);
    }

private:
    struct Entry {
        unique_handle mapping;
        scoped_unmap view;
        BinaryDictReader reader;
        bool loaded = false;
    };

    LookupCandidates query(const std::string& key,
                           std::uint64_t mask,
                           std::size_t prefixPerDictionaryLimit,
                           std::size_t maxResults,
                           bool exactOnly) const {
        LookupCandidates result;
        if (key.empty() || maxResults == 0) return result;
        const std::uint64_t enabled = NormalizeProfessionalDictionaryMask(mask);
        if (enabled == 0) return result;

        std::unordered_map<std::string, int> exactMap;
        for (std::size_t i = 0; i < kProfessionalDictionaryCount; ++i) {
            if (!IsProfessionalDictionaryEnabled(enabled, i) || !m_entries[i].loaded) continue;
            uint32_t count = 0;
            const DictFileEntry* entries = m_entries[i].reader.find(key, count);
            if (!entries) continue;
            for (uint32_t j = 0; j < count; ++j) {
                const char* word = m_entries[i].reader.getWord(entries[j].word_offset);
                if (!word || !word[0]) continue;
                int& frequency = exactMap[word];
                frequency = (std::max)(frequency, entries[j].frequency);
            }
        }
        result.exact.reserve(exactMap.size());
        for (const auto& item : exactMap) result.exact.push_back(item);
        std::sort(result.exact.begin(), result.exact.end(),
            [](const auto& left, const auto& right) {
                if (left.second != right.second) return left.second > right.second;
                return left.first < right.first;
            });
        if (result.exact.size() > maxResults) result.exact.resize(maxResults);
        if (exactOnly || prefixPerDictionaryLimit == 0) return result;

        std::unordered_map<std::string, int> prefixMap;
        for (std::size_t i = 0; i < kProfessionalDictionaryCount; ++i) {
            if (!IsProfessionalDictionaryEnabled(enabled, i) || !m_entries[i].loaded) continue;
            auto candidates = m_entries[i].reader.queryPrefixTopK(
                key, 8, 0, prefixPerDictionaryLimit);
            for (const auto& item : candidates) {
                if (exactMap.find(item.first) != exactMap.end()) continue;
                int& frequency = prefixMap[item.first];
                frequency = (std::max)(frequency, item.second);
            }
        }
        result.prefix.reserve(prefixMap.size());
        for (const auto& item : prefixMap) result.prefix.push_back(item);
        std::sort(result.prefix.begin(), result.prefix.end(), DictPrefixCompletionLess);
        if (result.prefix.size() > maxResults) result.prefix.resize(maxResults);
        return result;
    }

    std::array<Entry, kProfessionalDictionaryCount> m_entries;
};