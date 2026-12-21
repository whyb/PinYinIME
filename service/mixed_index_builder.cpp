// service/mixed_index_builder.cpp — T1 offline compact syllable-trie writer.
#include "mixed_index_builder.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace pinyin_mixed {
namespace {

struct RawEdge {
    uint32_t parent = 0;
    uint32_t child = 0;
    uint16_t syllable_id = 0;
    uint8_t first_char = 0;
};

struct RawTerm {
    uint32_t node = 0;
    MixedIndexTerm term;
};

struct SequenceRecord {
    uint16_t syllables[kMixedIndexMaxSyllables] = {};
    uint8_t syllable_count = 0;
    uint32_t word_offset = 0;
    uint32_t source_entry_index = 0;
    uint32_t source_key_index = 0;
    int32_t frequency = 1;
};

bool SequenceLess(const SequenceRecord& left, const SequenceRecord& right) {
    const size_t n = (std::min)(left.syllable_count, right.syllable_count);
    for (size_t i = 0; i < n; ++i) {
        if (left.syllables[i] != right.syllables[i]) {
            return left.syllables[i] < right.syllables[i];
        }
    }
    if (left.syllable_count != right.syllable_count) {
        return left.syllable_count < right.syllable_count;
    }
    if (left.word_offset != right.word_offset) return left.word_offset < right.word_offset;
    if (left.source_entry_index != right.source_entry_index) {
        return left.source_entry_index < right.source_entry_index;
    }
    if (left.source_key_index != right.source_key_index) {
        return left.source_key_index < right.source_key_index;
    }
    return left.frequency > right.frequency;
}

bool SameSequenceAndWord(const SequenceRecord& left, const SequenceRecord& right) {
    return left.syllable_count == right.syllable_count &&
           left.word_offset == right.word_offset &&
           std::memcmp(left.syllables, right.syllables,
                       static_cast<size_t>(left.syllable_count) * sizeof(uint16_t)) == 0;
}

bool IsValidEntry(const MixedBuildEntry& entry, const DictFileHeader& source) {
    if (entry.syllable_count == 0 ||
        entry.syllable_count > kMixedIndexMaxSyllables) {
        return false;
    }
    for (size_t i = 0; i < entry.syllable_count; ++i) {
        if (entry.syllables[i] >= std::size(pinyin_syllables::kSyllables)) return false;
    }
    if (entry.word_offset >= source.string_pool_size) return false;
    if (entry.source_entry_index >= source.entry_count) return false;
    if (entry.source_key_index >= source.root_base) return false;
    return entry.frequency > 0;
}

bool Fail(std::string* error, const std::string& message) {
    SetMixedError(error, message);
    return false;
}

} // namespace

std::string DeriveMixedIndexPath(const std::string& dictionaryPath) {
    const size_t slash = dictionaryPath.find_last_of("/\\");
    const size_t dot = dictionaryPath.rfind('.');
    std::string base = dictionaryPath;
    if (dot != std::string::npos &&
        (slash == std::string::npos || dot > slash)) {
        base.resize(dot);
    }
    return base + "_mixed.bin";
}

bool BuildMixedIndex(const std::vector<MixedBuildEntry>& entries,
                     const DictFileHeader& sourceDictHeader,
                     uint64_t sourceDictChecksum,
                     std::vector<uint8_t>* output,
                     MixedBuildStats* stats,
                     std::string* error) {
    if (error) error->clear();
    if (!output) return Fail(error, "mixed index output buffer is null");
    output->clear();

    if (sourceDictHeader.magic != DICT_BIN_MAGIC ||
        sourceDictHeader.version != DICT_BIN_VERSION_V3 ||
        sourceDictHeader.total_file_size == 0 ||
        sourceDictHeader.root_base == 0 ||
        sourceDictHeader.entry_count == 0 ||
        sourceDictHeader.string_pool_size == 0) {
        return Fail(error, "source dict header is invalid");
    }
    if (entries.empty()) return Fail(error, "mixed index input is empty");

    const std::string revision = DictionaryRevisionAscii();
    if (revision.empty() || revision.size() >= sizeof(MixedIndexHeader::source_dict_revision)) {
        return Fail(error, "dictionary revision does not fit mixed index header");
    }

    std::vector<SequenceRecord> records;
    records.reserve(entries.size());
    MixedBuildStats localStats;
    localStats.input_entries = entries.size();
    for (const MixedBuildEntry& entry : entries) {
        if (!IsValidEntry(entry, sourceDictHeader)) {
            ++localStats.skipped_invalid_sequence;
            continue;
        }
        SequenceRecord record;
        record.syllable_count = entry.syllable_count;
        for (size_t i = 0; i < entry.syllable_count; ++i) {
            record.syllables[i] = entry.syllables[i];
        }
        record.word_offset = entry.word_offset;
        record.source_entry_index = entry.source_entry_index;
        record.source_key_index = entry.source_key_index;
        record.frequency = entry.frequency;
        records.push_back(record);
    }
    if (records.empty()) return Fail(error, "mixed index has no valid entries");

    std::sort(records.begin(), records.end(), SequenceLess);
    std::vector<SequenceRecord> uniqueRecords;
    uniqueRecords.reserve(records.size());
    for (const SequenceRecord& record : records) {
        if (!uniqueRecords.empty() &&
            SameSequenceAndWord(uniqueRecords.back(), record)) {
            if (record.frequency > uniqueRecords.back().frequency ||
                (record.frequency == uniqueRecords.back().frequency &&
                 (record.source_entry_index < uniqueRecords.back().source_entry_index ||
                  (record.source_entry_index == uniqueRecords.back().source_entry_index &&
                   record.source_key_index < uniqueRecords.back().source_key_index)))) {
                uniqueRecords.back() = record;
            }
            continue;
        }
        uniqueRecords.push_back(record);
    }
    localStats.unique_entries = uniqueRecords.size();
    const uint64_t maxNodes =
        1 + static_cast<uint64_t>(uniqueRecords.size()) * kMixedIndexMaxSyllables;
    if (maxNodes > (std::numeric_limits<uint32_t>::max)()) {
        return Fail(error, "mixed index exceeds 32-bit node limits");
    }

    std::vector<MixedIndexNode> nodes;
    nodes.reserve(uniqueRecords.size() + 1);
    nodes.emplace_back();
    std::vector<RawEdge> rawEdges;
    std::vector<RawTerm> rawTerms;
    rawEdges.reserve(uniqueRecords.size());
    rawTerms.reserve(uniqueRecords.size());
    uint32_t pathNodes[kMixedIndexMaxSyllables + 1] = {};
    uint16_t previous[kMixedIndexMaxSyllables] = {};
    uint8_t previousLength = 0;

    for (const SequenceRecord& record : uniqueRecords) {
        uint8_t common = 0;
        const uint8_t limit = (std::min)(previousLength, record.syllable_count);
        while (common < limit && previous[common] == record.syllables[common]) ++common;

        uint32_t pathSize = static_cast<uint32_t>(common) + 1;
        for (uint8_t i = common; i < record.syllable_count; ++i) {
            if (nodes.size() >= (std::numeric_limits<uint32_t>::max)() ||
                rawEdges.size() >= (std::numeric_limits<uint32_t>::max)()) {
                return Fail(error, "mixed index exceeds 32-bit edge limits");
            }
            const uint32_t child = static_cast<uint32_t>(nodes.size());
            nodes.emplace_back();
            const uint16_t syllable = record.syllables[i];
            rawEdges.push_back({pathNodes[pathSize - 1], child, syllable,
                                static_cast<uint8_t>(pinyin_syllables::kSyllables[syllable][0])});
            pathNodes[pathSize++] = child;
        }
        if (rawTerms.size() >= (std::numeric_limits<uint32_t>::max)()) {
            return Fail(error, "mixed index exceeds 32-bit term limits");
        }
        MixedIndexTerm term;
        term.word_offset = record.word_offset;
        term.source_entry_index = record.source_entry_index;
        term.source_key_index = record.source_key_index;
        term.frequency = record.frequency;
        rawTerms.push_back({pathNodes[pathSize - 1], term});
        for (size_t i = 0; i < record.syllable_count; ++i) previous[i] = record.syllables[i];
        previousLength = record.syllable_count;
    }

    std::sort(rawEdges.begin(), rawEdges.end(), [](const RawEdge& left, const RawEdge& right) {
        if (left.parent != right.parent) return left.parent < right.parent;
        if (left.syllable_id != right.syllable_id) return left.syllable_id < right.syllable_id;
        return left.child < right.child;
    });
    std::vector<MixedIndexEdge> edges;
    edges.reserve(rawEdges.size());
    uint32_t lastParent = (std::numeric_limits<uint32_t>::max)();
    for (const RawEdge& edge : rawEdges) {
        if (edge.child <= edge.parent) {
            return Fail(error, "mixed index edge is not forward");
        }
        if (edge.parent != lastParent) {
            nodes[edge.parent].edge_begin = static_cast<uint32_t>(edges.size());
            lastParent = edge.parent;
        }
        nodes[edge.parent].edge_count++;
        edges.push_back({edge.child, edge.syllable_id, edge.first_char, 0});
    }

    std::sort(rawTerms.begin(), rawTerms.end(), [](const RawTerm& left, const RawTerm& right) {
        if (left.node != right.node) return left.node < right.node;
        if (left.term.frequency != right.term.frequency) {
            return left.term.frequency > right.term.frequency;
        }
        if (left.term.word_offset != right.term.word_offset) {
            return left.term.word_offset < right.term.word_offset;
        }
        if (left.term.source_entry_index != right.term.source_entry_index) {
            return left.term.source_entry_index < right.term.source_entry_index;
        }
        return left.term.source_key_index < right.term.source_key_index;
    });
    std::vector<MixedIndexTerm> terms;
    terms.reserve(rawTerms.size());
    uint32_t lastNode = (std::numeric_limits<uint32_t>::max)();
    for (const RawTerm& rawTerm : rawTerms) {
        if (rawTerm.node != lastNode) {
            nodes[rawTerm.node].term_begin = static_cast<uint32_t>(terms.size());
            lastNode = rawTerm.node;
        }
        nodes[rawTerm.node].term_count++;
        terms.push_back(rawTerm.term);
    }

    for (size_t i = 0; i < nodes.size(); ++i) {
        MixedIndexNode& node = nodes[i];
        for (uint32_t j = 0; j < node.term_count; ++j) {
            node.max_subtree_frequency =
                (std::max)(node.max_subtree_frequency,
                           static_cast<uint32_t>((std::max)(1, terms[node.term_begin + j].frequency)));
        }
    }
    for (size_t i = nodes.size(); i-- > 0;) {
        MixedIndexNode& node = nodes[i];
        for (uint32_t j = 0; j < node.edge_count; ++j) {
            node.max_subtree_frequency =
                (std::max)(node.max_subtree_frequency,
                           nodes[edges[node.edge_begin + j].child].max_subtree_frequency);
        }
    }
    const uint64_t nodeBytes = static_cast<uint64_t>(nodes.size()) * sizeof(MixedIndexNode);
    const uint64_t edgeBytes = static_cast<uint64_t>(edges.size()) * sizeof(MixedIndexEdge);
    const uint64_t termBytes = static_cast<uint64_t>(terms.size()) * sizeof(MixedIndexTerm);
    const uint64_t nodesOffset = sizeof(MixedIndexHeader);
    const uint64_t edgesOffset = nodesOffset + nodeBytes;
    const uint64_t termsOffset = edgesOffset + edgeBytes;
    const uint64_t totalBytes = termsOffset + termBytes;
    if (nodes.size() > (std::numeric_limits<uint32_t>::max)() ||
        edges.size() > (std::numeric_limits<uint32_t>::max)() ||
        terms.size() > (std::numeric_limits<uint32_t>::max)() ||
        nodesOffset > (std::numeric_limits<uint32_t>::max)() ||
        edgesOffset > (std::numeric_limits<uint32_t>::max)() ||
        termsOffset > (std::numeric_limits<uint32_t>::max)() ||
        totalBytes > (std::numeric_limits<uint32_t>::max)()) {
        return Fail(error, "mixed index exceeds 32-bit format limits");
    }

    std::vector<uint8_t> buffer(static_cast<size_t>(totalBytes), 0);
    MixedIndexHeader header;
    header.magic = kMixedIndexMagic;
    header.format_version = kMixedIndexFormatVersion;
    header.header_size = sizeof(MixedIndexHeader);
    header.total_file_size = static_cast<uint32_t>(totalBytes);
    header.source_dict_version = sourceDictHeader.version;
    header.source_dict_entry_count = sourceDictHeader.entry_count;
    header.source_dict_key_count = sourceDictHeader.root_base;
    header.source_dict_string_pool_size = sourceDictHeader.string_pool_size;
    header.syllable_table_version = SyllableTableVersion();
    header.flags = 0;
    header.source_dict_checksum = sourceDictChecksum;
    header.source_dict_header_fingerprint =
        SourceDictHeaderFingerprint(sourceDictHeader, revision);
    header.node_count = static_cast<uint32_t>(nodes.size());
    header.edge_count = static_cast<uint32_t>(edges.size());
    header.term_count = static_cast<uint32_t>(terms.size());
    header.nodes_offset = static_cast<uint32_t>(nodesOffset);
    header.edges_offset = static_cast<uint32_t>(edgesOffset);
    header.terms_offset = static_cast<uint32_t>(termsOffset);
    std::memcpy(header.source_dict_revision, revision.data(), revision.size());

    std::memcpy(buffer.data(), &header, sizeof(header));
    std::memcpy(buffer.data() + nodesOffset, nodes.data(), nodes.size() * sizeof(MixedIndexNode));
    std::memcpy(buffer.data() + edgesOffset, edges.data(), edges.size() * sizeof(MixedIndexEdge));
    std::memcpy(buffer.data() + termsOffset, terms.data(), terms.size() * sizeof(MixedIndexTerm));
    header.file_checksum = ComputeMixedFileChecksum(buffer.data(), buffer.size());
    std::memcpy(buffer.data(), &header, sizeof(header));

    localStats.nodes = nodes.size();
    localStats.edges = edges.size();
    localStats.terms = terms.size();
    localStats.file_bytes = totalBytes;
    output->swap(buffer);
    if (stats) *stats = localStats;
    return true;
}

bool WriteMixedIndexFile(const std::string& outputPath,
                         const void* data,
                         size_t size,
                         std::string* error) {
    if (error) error->clear();
    if (outputPath.empty()) return Fail(error, "mixed index output path is empty");
    if (!data || size < sizeof(MixedIndexHeader) ||
        size > (std::numeric_limits<uint32_t>::max)()) {
        return Fail(error, "mixed index output buffer is invalid");
    }

    std::string tempPath;
    HANDLE file = INVALID_HANDLE_VALUE;
    const std::string baseTemp = outputPath + ".tmp." +
        std::to_string(GetCurrentProcessId()) + "." +
        std::to_string(GetCurrentThreadId()) + "." +
        std::to_string(GetTickCount64());
    for (uint32_t attempt = 0; attempt < 64; ++attempt) {
        const std::string candidate = baseTemp + "." + std::to_string(attempt);
        file = CreateFileA(candidate.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            tempPath = candidate;
            break;
        }
        const DWORD lastError = GetLastError();
        if (lastError != ERROR_FILE_EXISTS && lastError != ERROR_ALREADY_EXISTS &&
            lastError != ERROR_ACCESS_DENIED) {
            return Fail(error, "cannot create temporary mixed index file");
        }
    }
    if (file == INVALID_HANDLE_VALUE) {
        return Fail(error, "cannot allocate a unique temporary mixed index path");
    }

    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    size_t writtenTotal = 0;
    bool writeOk = true;
    while (writtenTotal < size) {
        const DWORD chunk = static_cast<DWORD>((std::min)(
            size - writtenTotal, static_cast<size_t>(1024 * 1024)));
        DWORD written = 0;
        if (!WriteFile(file, bytes + writtenTotal, chunk, &written, nullptr) ||
            written == 0) {
            writeOk = false;
            break;
        }
        writtenTotal += written;
    }
    if (writeOk && !FlushFileBuffers(file)) writeOk = false;
    if (!CloseHandle(file)) writeOk = false;
    if (!writeOk) {
        DeleteFileA(tempPath.c_str());
        return Fail(error, "cannot write temporary mixed index file");
    }
    if (!MoveFileExA(tempPath.c_str(), outputPath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD lastError = GetLastError();
        DeleteFileA(tempPath.c_str());
        return Fail(error, "cannot publish mixed index file (win32=" +
                               std::to_string(lastError) + ")");
    }
    return true;
}

bool BuildAndWriteMixedIndex(const std::vector<MixedBuildEntry>& entries,
                             const DictFileHeader& sourceDictHeader,
                             uint64_t sourceDictChecksum,
                             const std::string& outputPath,
                             MixedBuildStats* stats,
                             std::string* error) {
    std::vector<uint8_t> buffer;
    if (!BuildMixedIndex(entries, sourceDictHeader, sourceDictChecksum,
                         &buffer, stats, error)) {
        return false;
    }
    return WriteMixedIndexFile(outputPath, buffer.data(), buffer.size(), error);
}

} // namespace pinyin_mixed
