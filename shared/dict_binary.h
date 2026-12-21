// shared/dict_binary.h — Binary dictionary format + query engine
// Supports v2 (DAT) and v3 (sorted array) formats.
#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

constexpr uint32_t DICT_BIN_MAGIC       = 0x32424450;
constexpr uint32_t DICT_BIN_VERSION_V2  = 2;
constexpr uint32_t DICT_BIN_VERSION_V3  = 3;
constexpr uint32_t DICT_BIN_VERSION     = DICT_BIN_VERSION_V3;
constexpr uint32_t DICT_BIN_HEADER_SIZE = 64;

inline std::size_t DictUtf8CharacterCount(const std::string& text) {
    std::size_t count = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xC0u) != 0x80u) ++count;
    }
    return count;
}

inline std::size_t DictUtf8CharacterCount(const char* text) {
    std::size_t count = 0;
    if (!text) return count;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text);
         *p; ++p) {
        if ((*p & 0xC0u) != 0x80u) ++count;
    }
    return count;
}

inline bool DictPrefixCompletionLess(
    const std::pair<std::string, int>& left,
    const std::pair<std::string, int>& right) {
    const std::size_t leftChars = DictUtf8CharacterCount(left.first);
    const std::size_t rightChars = DictUtf8CharacterCount(right.first);
    if (leftChars != rightChars) return leftChars < rightChars;
    if (left.second != right.second) return left.second > right.second;
    return left.first < right.first;
}

enum class DictPrefixRankOrder : std::uint8_t {
    CharacterCountThenFrequency = 0,
    FrequencyThenText = 1,
};

namespace pinyin_dict_detail {

struct PrefixCandidateView {
    const char* word = nullptr;
    std::size_t char_count = 0;
    int frequency = 0;
};

inline bool PrefixCandidateBetter(const PrefixCandidateView& left,
                                  const PrefixCandidateView& right,
                                  DictPrefixRankOrder order) {
    if (order == DictPrefixRankOrder::FrequencyThenText) {
        if (left.frequency != right.frequency) {
            return left.frequency > right.frequency;
        }
        return std::strcmp(left.word, right.word) < 0;
    }
    if (left.char_count != right.char_count) {
        return left.char_count < right.char_count;
    }
    if (left.frequency != right.frequency) {
        return left.frequency > right.frequency;
    }
    return std::strcmp(left.word, right.word) < 0;
}

struct CStringHash {
    std::size_t operator()(const char* value) const noexcept {
        std::size_t hash = 1469598103934665603ull;
        if (!value) return hash;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(value);
             *p; ++p) {
            hash ^= static_cast<std::size_t>(*p);
            hash *= 1099511628211ull;
        }
        return hash;
    }
};

struct CStringEqual {
    bool operator()(const char* left, const char* right) const noexcept {
        if (left == right) return true;
        if (!left || !right) return false;
        return std::strcmp(left, right) == 0;
    }
};

// Bounded top-K collector for prefix completions. The word pointers must stay
// valid for the collector's lifetime (they point into the mapped dictionary or
// another stable candidate pool). Keeping at most K entries avoids
// materializing and sorting every prefix match: single-letter queries can
// match tens of thousands of dictionary keys.
class PrefixTopKCollector {
public:
    explicit PrefixTopKCollector(std::size_t maxResults,
                                 DictPrefixRankOrder order)
        : m_limit(maxResults), m_order(order) {
        m_heap.reserve(maxResults + 1);
        m_index.reserve(maxResults * 2 + 1);
    }

    void Add(const char* word, int frequency) {
        if (!word || !word[0] || m_limit == 0) return;
        const PrefixCandidateView candidate{
            word, DictUtf8CharacterCount(word), frequency};
        // When the heap is full, a candidate that cannot beat the worst
        // retained entry cannot improve an existing retained word either:
        // any retained duplicate already ranks at least as well as the worst.
        if (m_heap.size() >= m_limit &&
            !PrefixCandidateBetter(candidate, m_heap.front(), m_order)) {
            return;
        }
        auto existing = m_index.find(word);
        if (existing != m_index.end()) {
            const std::size_t index = existing->second;
            if (frequency > m_heap[index].frequency) {
                m_heap[index].frequency = frequency;
                SiftDown(index);
            }
            return;
        }
        if (m_heap.size() < m_limit) {
            const std::size_t index = m_heap.size();
            m_heap.push_back(candidate);
            m_index.emplace(word, index);
            SiftUp(index);
            return;
        }
        m_index.erase(m_heap.front().word);
        m_heap.front() = candidate;
        m_index.emplace(word, static_cast<std::size_t>(0));
        SiftDown(0);
    }

    std::vector<std::pair<std::string, int>> TakeSorted() {
        std::vector<std::pair<std::string, int>> out;
        out.reserve(m_heap.size());
        for (const PrefixCandidateView& item : m_heap) {
            out.emplace_back(item.word, item.frequency);
        }
        std::sort(out.begin(), out.end(),
                  [this](const auto& left, const auto& right) {
                      if (m_order == DictPrefixRankOrder::FrequencyThenText) {
                          if (left.second != right.second) {
                              return left.second > right.second;
                          }
                          return left.first < right.first;
                      }
                      return DictPrefixCompletionLess(left, right);
                  });
        return out;
    }

private:
    void SwapAt(std::size_t left, std::size_t right) {
        if (left == right) return;
        std::swap(m_heap[left], m_heap[right]);
        m_index[m_heap[left].word] = left;
        m_index[m_heap[right].word] = right;
    }

    // The heap root is the lowest-priority retained candidate. A newly added
    // candidate that is worse than its parent moves up toward the root.
    void SiftUp(std::size_t index) {
        while (index > 0) {
            const std::size_t parent = (index - 1) / 2;
            if (!PrefixCandidateBetter(m_heap[parent], m_heap[index], m_order)) {
                break;
            }
            SwapAt(parent, index);
            index = parent;
        }
    }

    // An improved or newly inserted better candidate moves away from the root
    // until every parent is at least as bad as its children.
    void SiftDown(std::size_t index) {
        for (;;) {
            const std::size_t left = index * 2 + 1;
            if (left >= m_heap.size()) break;
            const std::size_t right = left + 1;
            std::size_t worstChild = left;
            if (right < m_heap.size() &&
                PrefixCandidateBetter(m_heap[left], m_heap[right], m_order)) {
                worstChild = right;
            }
            if (!PrefixCandidateBetter(m_heap[index], m_heap[worstChild], m_order)) {
                break;
            }
            SwapAt(index, worstChild);
            index = worstChild;
        }
    }

    std::size_t m_limit = 0;
    DictPrefixRankOrder m_order =
        DictPrefixRankOrder::CharacterCountThenFrequency;
    std::vector<PrefixCandidateView> m_heap;
    std::unordered_map<const char*, std::size_t,
                       CStringHash, CStringEqual> m_index;
};

} // namespace pinyin_dict_detail

#pragma pack(push, 1)
struct DictFileHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t total_file_size;
    uint32_t root_base;
    uint32_t root_check;
    uint32_t state_count;
    uint32_t entry_count;
    uint32_t string_pool_offset;
    uint32_t string_pool_size;
    uint32_t base_array_offset;
    uint32_t check_array_offset;
    uint32_t entry_offset_array_offset;
    uint32_t entry_index_offset;
    uint32_t reserved[3];
};

struct DictFileEntry {
    uint32_t word_offset;
    int32_t  frequency;
};
#pragma pack(pop)

class BinaryDictReader {
public:
    BinaryDictReader() = default;

    bool attach(void* mappingBase) {
        m_maxKeyLength = 0;
        m_base = static_cast<char*>(mappingBase);
        m_header = static_cast<DictFileHeader*>(mappingBase);
        if (!m_header || m_header->magic != DICT_BIN_MAGIC) { m_base = nullptr; m_header = nullptr; return false; }

        // Get actual mapping size via VirtualQuery for bounds validation
        MEMORY_BASIC_INFORMATION mbi = {};
        if (!VirtualQuery(mappingBase, &mbi, sizeof(mbi)) || mbi.RegionSize < DICT_BIN_HEADER_SIZE) {
            m_base = nullptr; m_header = nullptr; return false;
        }
        size_t mapSize = mbi.RegionSize;

        // Validate total_file_size and exact format version against the mapping.
        if (m_header->total_file_size < DICT_BIN_HEADER_SIZE ||
            m_header->total_file_size > mapSize) {
            m_base = nullptr; m_header = nullptr; return false;
        }
        if (m_header->version != DICT_BIN_VERSION_V2 &&
            m_header->version != DICT_BIN_VERSION_V3) {
            m_base = nullptr; m_header = nullptr; return false;
        }

        m_version = m_header->version;

        // Helper: validate an offset + size fits within the mapping
        auto inBounds = [mapSize](uint32_t offset, uint32_t size) -> bool {
            return offset < mapSize && size <= mapSize - offset;
        };

        if (m_version == DICT_BIN_VERSION_V3) {
            // v3: sorted array format — validate all sections
            m_keyCount   = m_header->root_base;
            if (m_keyCount > (mapSize - DICT_BIN_HEADER_SIZE) / 12) {
                m_base = nullptr; m_header = nullptr; return false;
            }
            uint32_t kiSize = m_keyCount * sizeof(uint32_t);   // keyOffsets[]
            uint32_t ksSize = m_keyCount * sizeof(uint32_t);   // keyStarts[]
            uint32_t kcSize = m_keyCount * sizeof(uint32_t);   // keyCounts[]
            uint32_t kpSize = m_header->reserved[1];           // keyPool size

            if (!inBounds(m_header->base_array_offset, kiSize) ||
                !inBounds(m_header->check_array_offset, ksSize) ||
                !inBounds(m_header->entry_offset_array_offset, kcSize)) {
                m_base = nullptr; m_header = nullptr; return false;
            }

            m_keyOffsets = reinterpret_cast<uint32_t*>(m_base + m_header->base_array_offset);
            m_keyStarts  = reinterpret_cast<uint32_t*>(m_base + m_header->check_array_offset);
            m_keyCounts  = reinterpret_cast<uint32_t*>(m_base + m_header->entry_offset_array_offset);

            // Key pool
            uint32_t kpOff = m_header->reserved[0];
            if (kpOff == 0) {
                // Old compiler didn't write reserved[0]; compute from layout:
                // layout: header(64) + keyOffsets(K*4) + keyStarts(K*4) + keyCounts(K*4) + entries(E*8)
                kpOff = 64 + m_keyCount * 12 + m_header->entry_count * 8;
            }
            if (kpSize == 0) {
                // reserved[1] not set by older compiler — compute from mapping bounds
                kpSize = (uint32_t)(mapSize - kpOff);
            }
            if (!inBounds(kpOff, kpSize)) { m_base = nullptr; m_header = nullptr; return false; }
            m_keyPool = m_base + kpOff;
            m_keyPoolSize = kpSize;

            // New compilers can persist the maximum key length in reserved[2].
            // For older dictionaries, scan the key pool once during attach.
            m_maxKeyLength = m_header->reserved[2];
            if (m_maxKeyLength == 0) {
                size_t maxLen = 0;
                for (uint32_t i = 0; i < m_keyCount; ++i) {
                    uint32_t off = m_keyOffsets[i];
                    if (off >= m_keyPoolSize) continue;
                    size_t len = strnlen(m_keyPool + off, m_keyPoolSize - off);
                    if (len > maxLen) maxLen = len;
                }
                m_maxKeyLength = static_cast<uint32_t>(maxLen);
            }
        } else {
            // v2: DAT format — validate arrays
            uint32_t sc = m_header->state_count;
            uint32_t baSize = sc * sizeof(uint32_t);
            uint32_t caSize = sc * sizeof(uint32_t);
            uint32_t eoSize = sc * 2 * sizeof(uint32_t);

            if (!inBounds(m_header->base_array_offset, baSize) ||
                !inBounds(m_header->check_array_offset, caSize) ||
                !inBounds(m_header->entry_offset_array_offset, eoSize)) {
                m_base = nullptr; m_header = nullptr; return false;
            }
            m_base_array    = reinterpret_cast<uint32_t*>(m_base + m_header->base_array_offset);
            m_check_array   = reinterpret_cast<uint32_t*>(m_base + m_header->check_array_offset);
            m_entry_offsets = reinterpret_cast<uint32_t*>(m_base + m_header->entry_offset_array_offset);
        }

        // Common: entry index + string pool
        uint32_t eiSize = m_header->entry_count * sizeof(DictFileEntry);
        if (!inBounds(m_header->entry_index_offset, eiSize) ||
            !inBounds(m_header->string_pool_offset, m_header->string_pool_size)) {
            m_base = nullptr; m_header = nullptr; return false;
        }
        m_entry_index = reinterpret_cast<DictFileEntry*>(m_base + m_header->entry_index_offset);
        m_string_pool = m_base + m_header->string_pool_offset;
        return true;
    }

    bool isReady() const { return m_base != nullptr && m_header != nullptr; }

    const DictFileEntry* find(const std::string& key, uint32_t& outCount) const {
        if (!isReady() || key.empty()) { outCount = 0; return nullptr; }
        if (m_version == DICT_BIN_VERSION_V3) {
            // Binary search on sorted keys
            uint32_t lo = 0, hi = m_keyCount;
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo) / 2;
                if (m_keyOffsets[mid] >= m_keyPoolSize) { outCount = 0; return nullptr; }
                const char* k = m_keyPool + m_keyOffsets[mid];
                if (strnlen(k, m_keyPoolSize - m_keyOffsets[mid]) ==
                    m_keyPoolSize - m_keyOffsets[mid]) { outCount = 0; return nullptr; }
                int cmp = key.compare(k);
                if (cmp == 0) {
                    const uint64_t start = m_keyStarts[mid];
                    const uint64_t count = m_keyCounts[mid];
                    if (start + count > m_header->entry_count) { outCount = 0; return nullptr; }
                    outCount = static_cast<uint32_t>(count);
                    if (outCount == 0) return nullptr;
                    return &m_entry_index[start];
                } else if (cmp < 0) {
                    hi = mid;
                } else {
                    lo = mid + 1;
                }
            }
            outCount = 0; return nullptr;
        }
        // v2: DAT traversal
        uint32_t s = m_header->root_base;
        for (char ch : key) {
            int c = ch - 'a'; if (c < 0 || c >= 26) { outCount = 0; return nullptr; }
            uint32_t t = m_base_array[s] + (uint32_t)c;
            if (t >= m_header->state_count || m_check_array[t] != s) { outCount = 0; return nullptr; }
            s = t;
        }
        outCount = m_entry_offsets[2 * s + 1];
        if (outCount == 0) return nullptr;
        return &m_entry_index[m_entry_offsets[2 * s]];
    }

    void prefixSearch(const std::string& prefix, std::unordered_map<std::string, int>& out,
                      int maxPerKey = 3, int maxDepth = 0) const {
        if (!isReady() || prefix.empty()) return;
        if (m_version == DICT_BIN_VERSION_V3) {
            // Find first key >= prefix, iterate while key starts with prefix
            uint32_t lo = 0, hi = m_keyCount;
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo) / 2;
                if (m_keyOffsets[mid] >= m_keyPoolSize) return;
                const char* k = m_keyPool + m_keyOffsets[mid];
                if (strnlen(k, m_keyPoolSize - m_keyOffsets[mid]) ==
                    m_keyPoolSize - m_keyOffsets[mid]) return;
                if (prefix.compare(0, prefix.size(), k, prefix.size()) <= 0) {
                    hi = mid;
                } else {
                    lo = mid + 1;
                }
            }
            for (uint32_t i = lo; i < m_keyCount; ++i) {
                if (m_keyOffsets[i] >= m_keyPoolSize) return;
                const char* k = m_keyPool + m_keyOffsets[i];
                if (strnlen(k, m_keyPoolSize - m_keyOffsets[i]) ==
                    m_keyPoolSize - m_keyOffsets[i]) return;
                if (strncmp(k, prefix.c_str(), prefix.size()) != 0) break;
                const uint64_t start = m_keyStarts[i];
                const uint64_t cnt = m_keyCounts[i];
                if (start + cnt > m_header->entry_count) return;
                uint32_t take = cnt < (uint32_t)maxPerKey ? (uint32_t)cnt : (uint32_t)maxPerKey;
                for (uint32_t j = 0; j < take; ++j) {
                    const auto& e = m_entry_index[start + j];
                    const char* w = getWord(e.word_offset);
                    if (!w) continue;
                    std::string ws(w);
                    auto it = out.find(ws);
                    if (it == out.end() || e.frequency > it->second) out[ws] = e.frequency;
                }
            }
            return;
        }
        // v2: DAT prefix search
        uint32_t prefixState = m_header->root_base;
        for (char ch : prefix) {
            int c = ch - 'a'; if (c < 0 || c >= 26) return;
            uint32_t t = m_base_array[prefixState] + (uint32_t)c;
            if (t >= m_header->state_count || m_check_array[t] != prefixState) return;
            prefixState = t;
        }
        struct WorkItem { uint32_t state; int depth; };
        std::vector<WorkItem> worklist; worklist.reserve(1024);
        worklist.push_back({prefixState, 0});
        while (!worklist.empty()) {
            WorkItem item = worklist.back(); worklist.pop_back();
            uint32_t start = m_entry_offsets[2 * item.state];
            uint32_t count = m_entry_offsets[2 * item.state + 1];
            if (count > 0) {
                uint32_t take = count < (uint32_t)maxPerKey ? count : (uint32_t)maxPerKey;
                for (uint32_t i = 0; i < take; ++i) {
                    const char* w = getWord(m_entry_index[start + i].word_offset);
                    if (!w) continue;
                    std::string ws(w);
                    auto it = out.find(ws);
                    if (it == out.end() || m_entry_index[start + i].frequency > it->second)
                        out[ws] = m_entry_index[start + i].frequency;
                }
            }
            if (maxDepth > 0 && item.depth >= maxDepth) continue;
            int nd = maxDepth > 0 ? item.depth + 1 : 0;
            uint32_t b = m_base_array[item.state];
            for (int c = 0; c < 26; ++c) {
                uint32_t t = b + (uint32_t)c;
                if (t < m_header->state_count && m_check_array[t] == item.state)
                    worklist.push_back({t, nd});
            }
        }
    }

    const char* getWord(uint32_t offset) const {
        if (!isReady() || offset >= m_header->string_pool_size) return nullptr;
        const char* word = m_string_pool + offset;
        const size_t available = m_header->string_pool_size - offset;
        return strnlen(word, available) < available ? word : nullptr;
    }

    // Bounded prefix completion query returning at most maxResults unique
    // words ordered like DictPrefixCompletionLess: visible character count
    // ascending, then frequency descending, then text ascending. Callers that
    // also need exact matches should request maxResults plus the number of
    // exact words they will filter out.
    //
    // The v3 sorted-array path scans all keys with the prefix and maintains a
    // small top-K heap instead of materializing every match in an unordered
    // map and sorting the whole pool. Keeping maxPerKey/maxDepth handling
    // identical to prefixSearch preserves existing candidate ordering.
    std::vector<std::pair<std::string, int>> queryPrefixTopK(
        const std::string& prefix,
        std::size_t maxPerKey,
        int maxDepth,
        std::size_t maxResults,
        DictPrefixRankOrder order =
            DictPrefixRankOrder::CharacterCountThenFrequency) const {
        std::vector<std::pair<std::string, int>> out;
        if (!isReady() || prefix.empty() || maxPerKey == 0 ||
            maxResults == 0) {
            return out;
        }
        pinyin_dict_detail::PrefixTopKCollector collector(maxResults, order);
        if (m_version == DICT_BIN_VERSION_V3) {
            uint32_t lo = 0, hi = m_keyCount;
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo) / 2;
                if (m_keyOffsets[mid] >= m_keyPoolSize) return out;
                const char* k = m_keyPool + m_keyOffsets[mid];
                if (strnlen(k, m_keyPoolSize - m_keyOffsets[mid]) ==
                    m_keyPoolSize - m_keyOffsets[mid]) {
                    return out;
                }
                if (prefix.compare(0, prefix.size(), k, prefix.size()) <= 0) {
                    hi = mid;
                } else {
                    lo = mid + 1;
                }
            }
            for (uint32_t i = lo; i < m_keyCount; ++i) {
                if (m_keyOffsets[i] >= m_keyPoolSize) break;
                const char* k = m_keyPool + m_keyOffsets[i];
                if (strnlen(k, m_keyPoolSize - m_keyOffsets[i]) ==
                    m_keyPoolSize - m_keyOffsets[i]) {
                    break;
                }
                if (strncmp(k, prefix.c_str(), prefix.size()) != 0) break;
                const uint64_t start = m_keyStarts[i];
                const uint64_t cnt = m_keyCounts[i];
                if (start + cnt > m_header->entry_count) break;
                const uint32_t take = cnt < static_cast<uint64_t>(maxPerKey)
                    ? static_cast<uint32_t>(cnt)
                    : static_cast<uint32_t>(maxPerKey);
                for (uint32_t j = 0; j < take; ++j) {
                    const auto& e = m_entry_index[start + j];
                    const char* w = getWord(e.word_offset);
                    if (!w) continue;
                    collector.Add(w, e.frequency);
                }
            }
            return collector.TakeSorted();
        }
        // v2: DAT prefix traversal (same maxDepth semantics as prefixSearch).
        uint32_t prefixState = m_header->root_base;
        for (char ch : prefix) {
            int c = ch - 'a'; if (c < 0 || c >= 26) return out;
            uint32_t t = m_base_array[prefixState] + (uint32_t)c;
            if (t >= m_header->state_count || m_check_array[t] != prefixState) {
                return out;
            }
            prefixState = t;
        }
        struct WorkItem { uint32_t state; int depth; };
        std::vector<WorkItem> worklist;
        worklist.reserve(1024);
        worklist.push_back({prefixState, 0});
        while (!worklist.empty()) {
            WorkItem item = worklist.back();
            worklist.pop_back();
            const uint32_t start = m_entry_offsets[2 * item.state];
            const uint32_t count = m_entry_offsets[2 * item.state + 1];
            if (count > 0) {
                const uint32_t take = count < static_cast<uint32_t>(maxPerKey)
                    ? count : static_cast<uint32_t>(maxPerKey);
                for (uint32_t i = 0; i < take; ++i) {
                    const char* w = getWord(m_entry_index[start + i].word_offset);
                    if (!w) continue;
                    collector.Add(w, m_entry_index[start + i].frequency);
                }
            }
            if (maxDepth > 0 && item.depth >= maxDepth) continue;
            const int nd = maxDepth > 0 ? item.depth + 1 : 0;
            const uint32_t b = m_base_array[item.state];
            for (int c = 0; c < 26; ++c) {
                const uint32_t t = b + (uint32_t)c;
                if (t < m_header->state_count && m_check_array[t] == item.state) {
                    worklist.push_back({t, nd});
                }
            }
        }
        return collector.TakeSorted();
    }

    // ── Combined query: exact find + prefix search ──────────────────
    //
    // The canonical dict lookup used by both the production service and
    // test tools. Does exact key lookup first, then prefix search for
    // partial pinyin completion (e.g. "xianz" → "xianzai" → 现在).
    //
    // Exact matches always rank ABOVE prefix matches, regardless of
    // frequency. Exact matches are ordered by frequency desc. Prefix
    // completions are ordered by visible character count first (shorter
    // predictions are closer to the typed input), then frequency desc, then
    // text for deterministic ties.
    //
    // maxResults: clamp output to this size (0 = no limit)
    std::vector<std::pair<std::string, int>> query(const std::string& pinyin,
                                                    size_t maxResults = 0) const {
        std::vector<std::pair<std::string, int>> out;
        if (!isReady() || pinyin.empty()) return out;

        std::unordered_map<std::string, int> exactMap;
        uint32_t exactCount = 0;
        const DictFileEntry* exact = find(pinyin, exactCount);
        if (exact && exactCount > 0) {
            for (uint32_t i = 0; i < exactCount; ++i) {
                const char* w = getWord(exact[i].word_offset);
                if (!w) continue;
                auto& v = exactMap[std::string(w)];
                v = (std::max)(v, exact[i].frequency);
            }
        }

        std::vector<std::pair<std::string, int>> exactList;
        exactList.reserve(exactMap.size());
        for (const auto& kv : exactMap) exactList.push_back(kv);
        std::sort(exactList.begin(), exactList.end(),
                  [](const auto& a, const auto& b) {
                      if (a.second != b.second) return a.second > b.second;
                      return a.first < b.first;
                  });

        const int maxDepth = pinyin.size() == 1 ? 6
            : (pinyin.size() == 2 ? 5 : 0);
        const int maxPerKey = pinyin.size() >= 4 ? 5 : 3;

        if (maxResults == 0) {
            // Preserve the unlimited full-list path for tests/diagnostics.
            std::unordered_map<std::string, int> prefixMap;
            prefixSearch(pinyin, prefixMap, maxPerKey, maxDepth);
            for (auto it = prefixMap.begin(); it != prefixMap.end(); ) {
                if (exactMap.count(it->first)) it = prefixMap.erase(it);
                else ++it;
            }
            out = std::move(exactList);
            const size_t exactSize = out.size();
            out.reserve(out.size() + prefixMap.size());
            for (auto& kv : prefixMap) out.push_back(kv);
            std::sort(out.begin() + exactSize, out.end(),
                      DictPrefixCompletionLess);
            return out;
        }

        if (exactList.size() >= maxResults) {
            exactList.resize(maxResults);
            return exactList;
        }
        out = std::move(exactList);
        const std::size_t remaining = maxResults - out.size();
        // Request extra prefix entries because exact-match words are filtered
        // out below. There are at most exactMap.size() such words.
        const std::size_t prefixPool = remaining + exactMap.size();
        auto prefixList = queryPrefixTopK(
            pinyin, static_cast<std::size_t>(maxPerKey), maxDepth, prefixPool);
        for (const auto& item : prefixList) {
            if (out.size() >= maxResults) break;
            if (exactMap.count(item.first)) continue;
            out.push_back(item);
        }
        return out;
    }

    // Reverse-dictionary query: exact matches first, then prefix completions.
    // Zero frequency means the source had no explicit ranking.
    std::vector<std::pair<std::string, int>> queryMixed(
        const std::string& pinyin, size_t maxExact, size_t maxPrefix) const {
        std::vector<std::pair<std::string, int>> out;
        if (!isReady() || pinyin.empty()) return out;

        std::unordered_map<std::string, int> exactMap;
        uint32_t exactCount = 0;
        const DictFileEntry* exact = find(pinyin, exactCount);
        if (exact) {
            for (uint32_t i = 0; i < exactCount; ++i) {
                const char* word = getWord(exact[i].word_offset);
                if (!word || !word[0]) continue;
                auto& value = exactMap[word];
                value = (std::max)(value, exact[i].frequency);
            }
        }
        for (auto& item : exactMap) {
            if (item.second <= 0) item.second = 1;
        }
        std::vector<std::pair<std::string, int>> exactList(exactMap.begin(), exactMap.end());
        std::stable_sort(exactList.begin(), exactList.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });
        if (exactList.size() > maxExact) exactList.resize(maxExact);
        out = std::move(exactList);

        std::unordered_map<std::string, int> prefixMap;
        prefixSearch(pinyin, prefixMap, 4, 0);
        std::vector<std::pair<std::string, int>> prefixList;
        prefixList.reserve(prefixMap.size());
        for (auto& item : prefixMap) {
            if (item.second <= 0) item.second = 1;
            if (exactMap.find(item.first) == exactMap.end()) prefixList.push_back(item);
        }
        std::stable_sort(prefixList.begin(), prefixList.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });
        if (prefixList.size() > maxPrefix) prefixList.resize(maxPrefix);
        for (auto& item : prefixList) out.push_back(std::move(item));
        return out;
    }

    std::vector<std::pair<std::string, int>> queryExact(const std::string& pinyin,
                                                        size_t maxExact) const {
        std::vector<std::pair<std::string, int>> out;
        if (!isReady() || pinyin.empty()) return out;
        uint32_t exactCount = 0;
        const DictFileEntry* exact = find(pinyin, exactCount);
        if (!exact) return out;
        std::unordered_map<std::string, int> exactMap;
        for (uint32_t i = 0; i < exactCount; ++i) {
            const char* word = getWord(exact[i].word_offset);
            if (!word || !word[0]) continue;
            auto& frequency = exactMap[word];
            frequency = (std::max)(frequency, exact[i].frequency);
        }
        out.assign(exactMap.begin(), exactMap.end());
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second) return a.second > b.second;
            return a.first < b.first;
        });
        if (out.size() > maxExact) out.resize(maxExact);
        return out;
    }

    size_t maxKeyLength() const { return m_maxKeyLength; }

    // ── Generic sentence composition ───────────────────────────────────
    //
    // Treat the input as a lattice: at each position, every exact dictionary
    // key starting there is a token edge. A bounded beam keeps multiple
    // segmentation paths and prefers diverse last-token lengths so long
    // phrases are not discarded merely because single characters are more
    // frequent. This is dictionary-driven and contains no sentence-specific
    // rules.
    std::vector<std::pair<std::string, int>> compose(const std::string& input,
                                                      size_t maxResults = 0) const {
        constexpr size_t kMaxPathsPerPosition = 48;
        constexpr size_t kMaxWordsPerKey = 8;
        constexpr size_t kMaxComposeInput = 256;

        std::vector<std::pair<std::string, int>> out;
        if (!isReady() || input.empty() || maxKeyLength() == 0) return out;

        std::string key;
        key.reserve(input.size());
        for (unsigned char ch : input) {
            if (ch >= 'A' && ch <= 'Z') {
                key.push_back(static_cast<char>(ch - 'A' + 'a'));
            } else if (ch >= 'a' && ch <= 'z') {
                key.push_back(static_cast<char>(ch));
            } else if (ch == '\'' || ch == ' ') {
                // Explicit syllable separators do not affect the canonical
                // concatenated lookup key.
                continue;
            } else {
                return out;
            }
        }
        if (key.empty() || key.size() > kMaxComposeInput) return out;

        struct Path {
            std::string text;
            double score = 0.0;
            uint32_t tokenCount = 0;
            size_t lastKeyLength = 0;
        };

        std::vector<std::vector<Path>> states(key.size() + 1);
        states[0].push_back(Path{});
        const size_t longestKey = (std::min)(key.size(), maxKeyLength());

        auto pruneBeam = [&](std::vector<Path>& paths) {
            if (paths.empty()) return;
            std::sort(paths.begin(), paths.end(), [](const Path& a, const Path& b) {
                return a.score > b.score;
            });

            // Keep the best path for every distinct final-token length first
            // (up to the beam limit), then fill the remaining capacity by score.
            std::vector<Path> beam;
            beam.reserve(kMaxPathsPerPosition);
            std::unordered_set<std::string> beamTexts;
            std::unordered_set<size_t> lastLengths;

            for (const Path& path : paths) {
                if (beam.size() >= kMaxPathsPerPosition) break;
                if (beamTexts.count(path.text)) continue;
                if (!lastLengths.insert(path.lastKeyLength).second) continue;
                beamTexts.insert(path.text);
                beam.push_back(path);
            }
            for (const Path& path : paths) {
                if (beam.size() >= kMaxPathsPerPosition) break;
                if (!beamTexts.insert(path.text).second) continue;
                beam.push_back(path);
            }
            paths = std::move(beam);
        };

        auto appendPath = [&](std::vector<Path>& bucket, Path&& candidate) {
            bucket.push_back(std::move(candidate));
            // Bound memory even before this position becomes the current pos.
            if (bucket.size() > kMaxPathsPerPosition * 4) {
                pruneBeam(bucket);
            }
        };

        for (size_t pos = 0; pos < key.size(); ++pos) {
            pruneBeam(states[pos]);
            if (states[pos].empty()) continue;

            const size_t maxLen = (std::min)(longestKey, key.size() - pos);
            for (const Path& path : states[pos]) {
                for (size_t len = 1; len <= maxLen; ++len) {
                    const size_t nextPos = pos + len;
                    std::string tokenKey = key.substr(pos, len);

                    uint32_t entryCount = 0;
                    const DictFileEntry* entries = find(tokenKey, entryCount);
                    if (!entries || entryCount == 0) continue;

                    uint32_t take = (std::min)(entryCount, static_cast<uint32_t>(kMaxWordsPerKey));
                    for (uint32_t i = 0; i < take; ++i) {
                        const char* rawWord = getWord(entries[i].word_offset);
                        if (!rawWord || rawWord[0] == '\0') continue;

                        std::string word(rawWord);
                        if (word.empty()) continue;

                        const size_t chars = utf8CharLength(word);
                        const int freq = (std::max)(entries[i].frequency, 1);

                        // Normalized log probability plus a length reward and
                        // an explicit per-token insertion cost. Without the
                        // insertion cost, summing many high-frequency single
                        // characters would outrank a correct multi-character
                        // phrase key.
                        constexpr double kFrequencyDenominator = 1.0e7;
                        constexpr double kTokenPenalty = 8.0;
                        constexpr double kCharReward = 1.0;
                        const double tokenScore =
                            std::log((static_cast<double>(freq) + 1.0) /
                                     kFrequencyDenominator) -
                            kTokenPenalty +
                            kCharReward * static_cast<double>(chars);

                        Path candidate = path;
                        candidate.text += word;
                        candidate.score += tokenScore;
                        candidate.tokenCount++;
                        candidate.lastKeyLength = len;

                        // An exact whole-input phrase is a strong signal, but
                        // composition still remains available for other splits.
                        if (nextPos == key.size() && candidate.tokenCount == 1) {
                            candidate.score += 2.0;
                        }
                        appendPath(states[nextPos], std::move(candidate));
                    }
                }
            }
        }

        pruneBeam(states[key.size()]);
        std::vector<Path> completed = std::move(states[key.size()]);

        // Incremental typing often leaves the final syllable unfinished. The
        // exact-token lattice cannot cover that tail, so a complete-only
        // composer would return no candidates until the next letter completes
        // the syllable. Fall back to the longest fully parseable prefix plus
        // prefix-matched completions for the unfinished tail. This is a general
        // property of the dictionary, not a list of accepted input strings.
        if (completed.empty()) {
            size_t prefixEnd = key.size() - 1;
            while (prefixEnd > 0 && states[prefixEnd].empty()) --prefixEnd;

            const std::string unfinishedTail = key.substr(prefixEnd);
            const std::size_t maxPerKey =
                unfinishedTail.size() <= 2 ? 4u : 8u;
            auto tailCandidates = queryPrefixTopK(
                unfinishedTail, maxPerKey, 6, 64,
                DictPrefixRankOrder::FrequencyThenText);

            if (!tailCandidates.empty()) {
                pruneBeam(states[prefixEnd]);
                const size_t baseLimit = (std::min)(states[prefixEnd].size(),
                                                     static_cast<size_t>(12));
                constexpr double kFrequencyDenominator = 1.0e7;
                constexpr double kTokenPenalty = 8.0;
                constexpr double kCharReward = 1.0;
                constexpr double kPartialTailPenalty = 1.0;

                for (size_t baseIndex = 0; baseIndex < baseLimit; ++baseIndex) {
                    const Path& base = states[prefixEnd][baseIndex];
                    for (const auto& match : tailCandidates) {
                        Path candidate = base;
                        candidate.text += match.first;
                        candidate.score +=
                            std::log((static_cast<double>(match.second) + 1.0) /
                                     kFrequencyDenominator) -
                            kTokenPenalty +
                            kCharReward * static_cast<double>(utf8CharLength(match.first)) -
                            kPartialTailPenalty;
                        candidate.tokenCount++;
                        candidate.lastKeyLength = unfinishedTail.size();
                        completed.push_back(std::move(candidate));
                    }
                }
            }
        }

        if (completed.empty()) return out;
        std::sort(completed.begin(), completed.end(), [](const Path& a, const Path& b) {
            return a.score > b.score;
        });

        const size_t limit = maxResults == 0 ? 32 : maxResults;
        std::unordered_set<std::string> emitted;
        for (const Path& path : completed) {
            if (out.size() >= limit) break;
            if (path.text.empty() || !emitted.insert(path.text).second) continue;

            const double scaled = std::llround(path.score * 100.0);
            const long long lo = (std::numeric_limits<int>::min)();
            const long long hi = (std::numeric_limits<int>::max)();
            const long long clamped = (std::max)(lo, (std::min)(hi, static_cast<long long>(scaled)));
            out.emplace_back(path.text, static_cast<int>(clamped));
        }
        return out;
    }

    size_t stateCount() const { return m_version >= 3 ? m_keyCount : (m_header ? m_header->state_count : 0); }
    size_t entryCount() const { return m_header ? m_header->entry_count : 0; }

private:
    static size_t utf8CharLength(const std::string& text) {
        size_t count = 0;
        for (unsigned char ch : text) {
            if ((ch & 0xC0) != 0x80) ++count;
        }
        return count;
    }

    char*            m_base = nullptr;
    DictFileHeader*  m_header = nullptr;
    uint32_t         m_version = 0;

    // v2 DAT
    uint32_t*        m_base_array = nullptr;
    uint32_t*        m_check_array = nullptr;
    uint32_t*        m_entry_offsets = nullptr;

    // v3 sorted array
    uint32_t         m_keyCount = 0;
    uint32_t         m_maxKeyLength = 0;
    uint32_t*        m_keyOffsets = nullptr;
    uint32_t*        m_keyStarts = nullptr;
    uint32_t*        m_keyCounts = nullptr;
    const char*      m_keyPool = nullptr;
    uint32_t         m_keyPoolSize = 0;

    // Common
    DictFileEntry*   m_entry_index = nullptr;
    const char*      m_string_pool = nullptr;
};
