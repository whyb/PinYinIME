// shared/mixed_index.h — T1 mixed-pinyin sidecar format and validated reader.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#pragma push_macro("min")
#undef min
#pragma push_macro("max")
#undef max
#include "dict_binary.h"
#include "dictionary_build.h"
#include "pinyin_syllables.h"
#pragma pop_macro("max")
#pragma pop_macro("min")

namespace pinyin_mixed {

inline constexpr uint32_t kMixedIndexMagic = 0x58494D50u; // "PMIX", little-endian
inline constexpr uint32_t kMixedIndexFormatVersion = 1;
inline constexpr size_t kMixedIndexMaxSyllables = 16;
inline constexpr size_t kMixedIndexMaxCanonicalBytes = 128;
inline constexpr uint64_t kFnvOffset64 = 14695981039346656037ull;
inline constexpr uint32_t kFnvOffset32 = 2166136261u;
inline constexpr uint64_t kFnvPrime64 = 1099511628211ull;
inline constexpr uint32_t kFnvPrime32 = 16777619u;

#pragma pack(push, 1)
struct MixedIndexHeader {
    uint32_t magic = 0;
    uint32_t format_version = 0;
    uint32_t header_size = 0;
    uint32_t total_file_size = 0;

    uint32_t source_dict_version = 0;
    uint32_t source_dict_entry_count = 0;
    uint32_t source_dict_key_count = 0;
    uint32_t source_dict_string_pool_size = 0;
    uint32_t syllable_table_version = 0;
    uint32_t flags = 0;

    uint64_t source_dict_checksum = 0;
    uint64_t source_dict_header_fingerprint = 0;
    uint64_t file_checksum = 0;

    uint32_t node_count = 0;
    uint32_t edge_count = 0;
    uint32_t term_count = 0;
    uint32_t nodes_offset = 0;
    uint32_t edges_offset = 0;
    uint32_t terms_offset = 0;
    uint32_t reserved[2] = {};

    char source_dict_revision[32] = {};
};

struct MixedIndexNode {
    uint32_t edge_begin = 0;
    uint32_t edge_count = 0;
    uint32_t term_begin = 0;
    uint32_t term_count = 0;
    uint32_t max_subtree_frequency = 0;
};

struct MixedIndexEdge {
    uint32_t child = 0;
    uint16_t syllable_id = 0;
    uint8_t first_char = 0;
    uint8_t reserved = 0;
};

struct MixedIndexTerm {
    uint32_t word_offset = 0;         // offset in dict.bin string pool (word ID)
    uint32_t source_entry_index = 0;  // index in dict.bin v3 entry_index
    uint32_t source_key_index = 0;    // index in dict.bin v3 sorted key array
    int32_t frequency = 0;
};
#pragma pack(pop)

static_assert(sizeof(MixedIndexHeader) == 128, "MixedIndexHeader must stay 128 bytes");
static_assert(sizeof(MixedIndexNode) == 20, "MixedIndexNode layout changed");
static_assert(sizeof(MixedIndexEdge) == 8, "MixedIndexEdge layout changed");
static_assert(sizeof(MixedIndexTerm) == 16, "MixedIndexTerm layout changed");
static_assert(sizeof(DictFileHeader) == 64, "DictFileHeader layout changed");
static_assert(offsetof(MixedIndexHeader, source_dict_checksum) == 40,
              "MixedIndexHeader checksum offset changed");
static_assert(offsetof(MixedIndexHeader, file_checksum) == 56,
              "MixedIndexHeader file checksum offset changed");
static_assert(offsetof(MixedIndexHeader, source_dict_revision) == 96,
              "MixedIndexHeader revision offset changed");

inline void SetMixedError(std::string* error, const std::string& message) {
    if (error) *error = message;
}

inline uint64_t FnvUpdate64(uint64_t hash, const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= kFnvPrime64;
    }
    return hash;
}

inline uint64_t Fnv1a64(const void* data, size_t size) {
    return FnvUpdate64(kFnvOffset64, data, size);
}

inline uint32_t FnvUpdate32(uint32_t hash, const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= kFnvPrime32;
    }
    return hash;
}

inline uint32_t Fnv1a32(const void* data, size_t size) {
    return FnvUpdate32(kFnvOffset32, data, size);
}

// Checksum covers the complete sidecar file with file_checksum treated as zero.
inline uint64_t ComputeMixedFileChecksum(const void* mapping, size_t size) {
    if (!mapping || size < sizeof(MixedIndexHeader)) return 0;
    const auto* bytes = static_cast<const uint8_t*>(mapping);
    const size_t checksumOffset = offsetof(MixedIndexHeader, file_checksum);
    uint64_t hash = kFnvOffset64;
    hash = FnvUpdate64(hash, bytes, checksumOffset);
    const uint8_t zero[sizeof(uint64_t)] = {};
    hash = FnvUpdate64(hash, zero, sizeof(zero));
    const size_t after = checksumOffset + sizeof(uint64_t);
    if (after < size) hash = FnvUpdate64(hash, bytes + after, size - after);
    return hash;
}

inline std::string DictionaryRevisionAscii() {
    std::string result;
    for (wchar_t ch : kPinyinDictionaryRevision) {
        if (ch == 0) break;
        if (ch > 0x7F) return {};
        result.push_back(static_cast<char>(ch));
    }
    return result;
}

inline uint32_t SyllableTableVersion() {
    uint32_t hash = kFnvOffset32;
    for (std::string_view syllable : pinyin_syllables::kSyllables) {
        hash = FnvUpdate32(hash, syllable.data(), syllable.size());
        const uint8_t separator = 0xFFu;
        hash = FnvUpdate32(hash, &separator, 1);
    }
    return hash;
}

inline uint64_t SourceDictHeaderFingerprint(const DictFileHeader& header,
                                            std::string_view revision) {
    uint64_t hash = FnvUpdate64(kFnvOffset64, &header, sizeof(header));
    hash = FnvUpdate64(hash, revision.data(), revision.size());
    return hash;
}

struct MixedBuildEntry {
    uint16_t syllables[kMixedIndexMaxSyllables] = {};
    uint8_t syllable_count = 0;
    uint32_t source_entry_index = 0;
    uint32_t word_offset = 0;
    uint32_t source_key_index = 0;
    int32_t frequency = 1;
};

struct MixedBuildStats {
    uint64_t input_entries = 0;
    uint64_t unique_entries = 0;
    uint64_t skipped_invalid_sequence = 0;
    uint64_t nodes = 0;
    uint64_t edges = 0;
    uint64_t terms = 0;
    uint64_t file_bytes = 0;
};

class MixedIndexReader {
public:
    bool attach(const void* mixedMapping, size_t mixedMappingSize,
                const void* dictMapping, size_t dictMappingSize,
                std::string* error = nullptr) {
        m_ready = false;
        m_header = MixedIndexHeader{};
        m_nodes = nullptr;
        m_edges = nullptr;
        m_terms = nullptr;
        m_mappingBase = nullptr;
        SetMixedError(error, {});

        auto fail = [&](const char* message) -> bool {
            SetMixedError(error, message);
            return false;
        };
        auto in_bounds = [](uint64_t offset, uint64_t length, size_t size) -> bool {
            return offset <= static_cast<uint64_t>(size) &&
                   length <= static_cast<uint64_t>(size) - offset;
        };

        if (!mixedMapping || !dictMapping ||
            mixedMappingSize < sizeof(MixedIndexHeader) ||
            dictMappingSize < sizeof(DictFileHeader)) {
            return fail("mixed index or source dictionary mapping is too small");
        }

        MixedIndexHeader fileHeader{};
        DictFileHeader dictHeader{};
        std::memcpy(&fileHeader, mixedMapping, sizeof(fileHeader));
        std::memcpy(&dictHeader, dictMapping, sizeof(dictHeader));

        if (fileHeader.magic != kMixedIndexMagic) return fail("mixed index magic mismatch");
        if (fileHeader.format_version != kMixedIndexFormatVersion) {
            return fail("mixed index format version mismatch");
        }
        if (fileHeader.header_size != sizeof(MixedIndexHeader)) {
            return fail("mixed index header size mismatch");
        }
        if (fileHeader.total_file_size != mixedMappingSize) {
            return fail("mixed index file size mismatch");
        }
        if (fileHeader.flags != 0 || fileHeader.reserved[0] != 0 ||
            fileHeader.reserved[1] != 0) {
            return fail("unsupported mixed index flags or reserved fields");
        }

        if (dictHeader.magic != DICT_BIN_MAGIC) return fail("source dict magic mismatch");
        if (dictHeader.version != DICT_BIN_VERSION_V3) {
            return fail("source dict is not v3");
        }
        if (dictHeader.total_file_size != dictMappingSize) {
            return fail("source dict file size mismatch");
        }
        if (dictHeader.root_base == 0 || dictHeader.entry_count == 0 ||
            dictHeader.string_pool_size == 0) {
            return fail("source dict is empty");
        }
        if (fileHeader.source_dict_version != dictHeader.version ||
            fileHeader.source_dict_entry_count != dictHeader.entry_count ||
            fileHeader.source_dict_key_count != dictHeader.root_base ||
            fileHeader.source_dict_string_pool_size != dictHeader.string_pool_size) {
            return fail("mixed index source dictionary header mismatch");
        }

        const std::string revision = DictionaryRevisionAscii();
        const size_t revisionLength = strnlen(fileHeader.source_dict_revision,
                                              sizeof(fileHeader.source_dict_revision));
        if (revision.empty() || revisionLength >= sizeof(fileHeader.source_dict_revision) ||
            std::string_view(fileHeader.source_dict_revision, revisionLength) != revision) {
            return fail("mixed index dictionary revision mismatch");
        }
        if (fileHeader.syllable_table_version != SyllableTableVersion()) {
            return fail("mixed index syllable table version mismatch");
        }
        if (fileHeader.source_dict_header_fingerprint !=
            SourceDictHeaderFingerprint(dictHeader, revision)) {
            return fail("mixed index source dictionary header fingerprint mismatch");
        }
        if (fileHeader.source_dict_checksum !=
            Fnv1a64(dictMapping, dictMappingSize)) {
            return fail("mixed index source dictionary checksum mismatch");
        }
        if (fileHeader.file_checksum !=
            ComputeMixedFileChecksum(mixedMapping, mixedMappingSize)) {
            return fail("mixed index file checksum mismatch");
        }

        // Validate all source dictionary ranges that the sidecar references.
        const uint64_t dictKeyCount = dictHeader.root_base;
        if (!in_bounds(dictHeader.base_array_offset, dictKeyCount * 4, dictMappingSize) ||
            !in_bounds(dictHeader.check_array_offset, dictKeyCount * 4, dictMappingSize) ||
            !in_bounds(dictHeader.entry_offset_array_offset, dictKeyCount * 4, dictMappingSize) ||
            !in_bounds(dictHeader.entry_index_offset,
                       static_cast<uint64_t>(dictHeader.entry_count) * sizeof(DictFileEntry),
                       dictMappingSize) ||
            !in_bounds(dictHeader.string_pool_offset, dictHeader.string_pool_size,
                       dictMappingSize)) {
            return fail("source dict layout is out of bounds");
        }
        if (dictHeader.reserved[1] == 0 ||
            !in_bounds(dictHeader.reserved[0], dictHeader.reserved[1], dictMappingSize)) {
            return fail("source dict key pool is out of bounds");
        }

        const uint64_t nodeBytes =
            static_cast<uint64_t>(fileHeader.node_count) * sizeof(MixedIndexNode);
        const uint64_t edgeBytes =
            static_cast<uint64_t>(fileHeader.edge_count) * sizeof(MixedIndexEdge);
        const uint64_t termBytes =
            static_cast<uint64_t>(fileHeader.term_count) * sizeof(MixedIndexTerm);
        if (fileHeader.nodes_offset != sizeof(MixedIndexHeader) ||
            fileHeader.edges_offset != fileHeader.nodes_offset + nodeBytes ||
            fileHeader.terms_offset != fileHeader.edges_offset + edgeBytes ||
            fileHeader.total_file_size != fileHeader.terms_offset + termBytes) {
            return fail("mixed index section layout mismatch");
        }
        if (fileHeader.node_count < 2 || fileHeader.edge_count == 0 ||
            fileHeader.term_count == 0 ||
            static_cast<uint64_t>(fileHeader.edge_count) + 1 != fileHeader.node_count) {
            return fail("mixed index contains invalid node/edge/term counts");
        }

        const auto* bytes = static_cast<const uint8_t*>(mixedMapping);
        const auto* nodes = reinterpret_cast<const MixedIndexNode*>(
            bytes + fileHeader.nodes_offset);
        const auto* edges = reinterpret_cast<const MixedIndexEdge*>(
            bytes + fileHeader.edges_offset);
        const auto* terms = reinterpret_cast<const MixedIndexTerm*>(
            bytes + fileHeader.terms_offset);

        // Nodes own contiguous CSR ranges in index order.
        uint64_t edgeCursor = 0;
        uint64_t termCursor = 0;
        for (uint32_t i = 0; i < fileHeader.node_count; ++i) {
            const MixedIndexNode& node = nodes[i];
            if (node.edge_begin > fileHeader.edge_count ||
                node.edge_count > fileHeader.edge_count - node.edge_begin ||
                node.term_begin > fileHeader.term_count ||
                node.term_count > fileHeader.term_count - node.term_begin) {
                return fail("mixed index node range is out of bounds");
            }
            if (node.edge_count == 0 && node.edge_begin != 0) {
                return fail("mixed index empty edge range has a nonzero begin");
            }
            if (node.term_count == 0 && node.term_begin != 0) {
                return fail("mixed index empty term range has a nonzero begin");
            }
            if (node.edge_count > 0) {
                if (node.edge_begin != edgeCursor) {
                    return fail("mixed index edge CSR ranges are not contiguous");
                }
                edgeCursor += node.edge_count;
            }
            if (node.term_count > 0) {
                if (node.term_begin != termCursor) {
                    return fail("mixed index term CSR ranges are not contiguous");
                }
                termCursor += node.term_count;
            }
        }
        if (edgeCursor != fileHeader.edge_count || termCursor != fileHeader.term_count) {
            return fail("mixed index CSR ranges do not cover all entries");
        }

        for (uint32_t i = 0; i < fileHeader.edge_count; ++i) {
            const MixedIndexEdge& edge = edges[i];
            if (edge.child >= fileHeader.node_count ||
                edge.syllable_id >= std::size(pinyin_syllables::kSyllables) ||
                edge.reserved != 0 ||
                edge.first_char !=
                    static_cast<uint8_t>(pinyin_syllables::kSyllables[edge.syllable_id][0])) {
                return fail("mixed index edge is invalid");
            }
        }

        const auto* dictBytes = static_cast<const uint8_t*>(dictMapping);
        const uint8_t* stringPool = dictBytes + dictHeader.string_pool_offset;
        const uint8_t* keyPool = dictBytes + dictHeader.reserved[0];
        const uint32_t keyPoolSize = dictHeader.reserved[1];

        std::vector<uint8_t> seen;
        try {
            seen.assign(fileHeader.node_count, 0);
        } catch (...) {
            return fail("cannot allocate mixed index validation state");
        }

        std::array<uint16_t, kMixedIndexMaxSyllables> path{};
        uint64_t visitedNodes = 0;
        bool structureOk = true;
        std::string structureError;

        auto reject = [&](const char* message) -> uint32_t {
            if (structureOk) {
                structureOk = false;
                structureError = message;
            }
            return 0;
        };

        auto validate_node = [&](auto&& self, uint32_t nodeIndex,
                                 uint32_t depth) -> uint32_t {
            if (!structureOk) return 0;
            if (nodeIndex >= fileHeader.node_count || depth > kMixedIndexMaxSyllables) {
                return reject("mixed index trie node depth is invalid");
            }
            if (seen[nodeIndex]) {
                return reject("mixed index node has multiple parents");
            }
            seen[nodeIndex] = 1;
            ++visitedNodes;

            const MixedIndexNode& node = nodes[nodeIndex];
            uint32_t maxFrequency = 0;

            char flatKey[kMixedIndexMaxCanonicalBytes];
            size_t flatKeyLength = 0;
            for (uint32_t i = 0; i < depth; ++i) {
                const std::string_view syllable = pinyin_syllables::kSyllables[path[i]];
                if (flatKeyLength + syllable.size() > sizeof(flatKey)) {
                    return reject("mixed index canonical key is too long");
                }
                std::memcpy(flatKey + flatKeyLength, syllable.data(), syllable.size());
                flatKeyLength += syllable.size();
            }

            uint32_t previousTermFrequency = 0;
            uint32_t previousTermWordOffset = 0;
            for (uint32_t i = 0; i < node.term_count; ++i) {
                const MixedIndexTerm& term = terms[node.term_begin + i];
                if (term.frequency <= 0) {
                    return reject("mixed index term frequency is invalid");
                }
                if (i > 0 &&
                    (static_cast<uint32_t>(term.frequency) > previousTermFrequency ||
                     (static_cast<uint32_t>(term.frequency) == previousTermFrequency &&
                      term.word_offset < previousTermWordOffset))) {
                    return reject("mixed index terms are not canonically ordered");
                }
                previousTermFrequency = static_cast<uint32_t>(term.frequency);
                previousTermWordOffset = term.word_offset;

                if (term.word_offset >= dictHeader.string_pool_size ||
                    term.source_entry_index >= dictHeader.entry_count ||
                    term.source_key_index >= dictKeyCount) {
                    return reject("mixed index term reference is out of bounds");
                }

                const char* word = reinterpret_cast<const char*>(
                    stringPool + term.word_offset);
                const size_t available = dictHeader.string_pool_size - term.word_offset;
                if (available == 0 || word[0] == 0 ||
                    std::memchr(word, 0, available) == nullptr) {
                    return reject("mixed index term word is not NUL-terminated");
                }
                const size_t wordLength = strnlen(word, available);
                size_t wordCharacters = 0;
                for (size_t j = 0; j < wordLength; ++j) {
                    if ((static_cast<uint8_t>(word[j]) & 0xC0u) != 0x80u) {
                        ++wordCharacters;
                    }
                }
                if (wordCharacters != depth) {
                    return reject("mixed index term word length does not match trie depth");
                }

                uint32_t keyOffset = 0;
                uint32_t keyStart = 0;
                uint32_t keyCount = 0;
                std::memcpy(&keyOffset,
                            dictBytes + dictHeader.base_array_offset +
                                static_cast<size_t>(term.source_key_index) * 4,
                            sizeof(keyOffset));
                std::memcpy(&keyStart,
                            dictBytes + dictHeader.check_array_offset +
                                static_cast<size_t>(term.source_key_index) * 4,
                            sizeof(keyStart));
                std::memcpy(&keyCount,
                            dictBytes + dictHeader.entry_offset_array_offset +
                                static_cast<size_t>(term.source_key_index) * 4,
                            sizeof(keyCount));
                if (keyOffset >= keyPoolSize) {
                    return reject("mixed index term source key is out of bounds");
                }
                const uint8_t* key = keyPool + keyOffset;
                const size_t keyAvailable = keyPoolSize - keyOffset;
                const void* keyEnd = std::memchr(key, 0, keyAvailable);
                if (!keyEnd || key == keyEnd) {
                    return reject("mixed index term source key is not NUL-terminated");
                }
                const size_t keyLength =
                    static_cast<const uint8_t*>(keyEnd) - key;
                if (keyCount == 0 || keyStart > dictHeader.entry_count ||
                    keyCount > dictHeader.entry_count - keyStart ||
                    term.source_entry_index < keyStart ||
                    term.source_entry_index - keyStart >= keyCount) {
                    return reject("mixed index term is outside its source key range");
                }
                if (std::string_view(reinterpret_cast<const char*>(key), keyLength) !=
                    std::string_view(flatKey, flatKeyLength)) {
                    return reject("mixed index term source key does not match trie path");
                }

                DictFileEntry sourceEntry{};
                const size_t entryOffset = dictHeader.entry_index_offset +
                    static_cast<size_t>(term.source_entry_index) * sizeof(DictFileEntry);
                std::memcpy(&sourceEntry, dictBytes + entryOffset, sizeof(sourceEntry));
                if (sourceEntry.word_offset != term.word_offset ||
                    sourceEntry.frequency != term.frequency) {
                    return reject("mixed index term does not match source dict entry");
                }
                maxFrequency = (std::max)(maxFrequency,
                                          static_cast<uint32_t>(term.frequency));
            }

            uint32_t previousSyllable = 0;
            for (uint32_t i = 0; i < node.edge_count; ++i) {
                const MixedIndexEdge& edge = edges[node.edge_begin + i];
                if (i > 0 && edge.syllable_id <= previousSyllable) {
                    return reject("mixed index node edges are not strictly sorted");
                }
                previousSyllable = edge.syllable_id;
                if (edge.child <= nodeIndex) {
                    return reject("mixed index edge does not point forward");
                }
                if (depth >= kMixedIndexMaxSyllables) {
                    return reject("mixed index trie exceeds maximum syllable depth");
                }
            }
            for (uint32_t i = 0; i < node.edge_count; ++i) {
                const MixedIndexEdge& edge = edges[node.edge_begin + i];
                path[depth] = edge.syllable_id;
                const uint32_t childMax = self(self, edge.child, depth + 1);
                if (!structureOk) return 0;
                maxFrequency = (std::max)(maxFrequency, childMax);
            }

            if (maxFrequency == 0 ||
                node.max_subtree_frequency != maxFrequency) {
                return reject("mixed index subtree frequency is inconsistent");
            }
            return maxFrequency;
        };

        validate_node(validate_node, 0, 0);
        if (!structureOk) {
            return fail(structureError.empty() ? "mixed index trie is invalid"
                                               : structureError.c_str());
        }
        if (visitedNodes != fileHeader.node_count) {
            return fail("mixed index contains unreachable nodes");
        }

        m_header = fileHeader;
        m_nodes = nodes;
        m_edges = edges;
        m_terms = terms;
        m_mappingBase = mixedMapping;
        m_ready = true;
        return true;
    }

    bool isReady() const { return m_ready; }
    const MixedIndexHeader& header() const { return m_header; }
    const MixedIndexNode* nodes() const { return m_nodes; }
    const MixedIndexEdge* edges() const { return m_edges; }
    const MixedIndexTerm* terms() const { return m_terms; }
    const void* mappingBase() const { return m_mappingBase; }

    // Edges within a node are sorted by syllable_id, so child lookup is O(log degree).
    bool find_child(uint32_t nodeIndex, uint16_t syllableId, uint32_t* child) const {
        if (!m_ready || !child || nodeIndex >= m_header.node_count) return false;
        const MixedIndexNode& node = m_nodes[nodeIndex];
        uint32_t begin = 0;
        uint32_t end = node.edge_count;
        while (begin < end) {
            const uint32_t middle = begin + (end - begin) / 2;
            const MixedIndexEdge& edge = m_edges[node.edge_begin + middle];
            if (edge.syllable_id < syllableId) {
                begin = middle + 1;
            } else if (edge.syllable_id > syllableId) {
                end = middle;
            } else {
                *child = edge.child;
                return true;
            }
        }
        return false;
    }

private:
    bool m_ready = false;
    MixedIndexHeader m_header{};
    const MixedIndexNode* m_nodes = nullptr;
    const MixedIndexEdge* m_edges = nullptr;
    const MixedIndexTerm* m_terms = nullptr;
    const void* m_mappingBase = nullptr;
};

} // namespace pinyin_mixed
