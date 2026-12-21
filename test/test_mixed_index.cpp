// test/test_mixed_index.cpp — T1 dict_mixed.bin format, builder and reader regression.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../shared/dictionary_manifest.h"
#include "../shared/mixed_index.h"

namespace {

bool Fail(const char* message) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    return false;
}

std::wstring ExecutableDirectory() {
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring result(path, length);
    const size_t slash = result.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    result.resize(slash + 1);
    return result;
}

bool EnsureDirectory(const std::wstring& path) {
    return CreateDirectoryW(path.c_str(), nullptr) ||
           GetLastError() == ERROR_ALREADY_EXISTS;
}

bool WriteUtf8(const std::wstring& path, const std::string& text) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()),
                              &written, nullptr);
    CloseHandle(file);
    return ok && written == text.size();
}

void DeleteDirectoryFiles(const std::wstring& directory) {
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(
        pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = pinyin_paths::JoinPath(directory, data.cFileName);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteDirectoryFiles(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(directory.c_str());
}

DWORD RunCompilerProcess(const std::wstring& compiler,
                         const std::wstring& inputDir,
                         const std::wstring& outputFile) {
    const std::wstring command = L"\"" + compiler + L"\" \"" + inputDir +
        L"\" \"" + outputFile + L"\"";
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');
    if (!CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return 1;
    }
    CloseHandle(pi.hThread);
    const DWORD wait = WaitForSingleObject(pi.hProcess, 60000);
    DWORD exitCode = 1;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    return wait == WAIT_OBJECT_0 ? exitCode : 124;
}

double NowMilliseconds() {
    LARGE_INTEGER counter = {};
    LARGE_INTEGER frequency = {};
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(counter.QuadPart) * 1000.0 /
           static_cast<double>(frequency.QuadPart);
}

struct MappedFile {
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
    const void* view = nullptr;
    uint64_t size = 0;

    MappedFile() = default;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    ~MappedFile() { Reset(); }

    void Reset() {
        if (view) UnmapViewOfFile(view);
        if (mapping) CloseHandle(mapping);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        mapping = nullptr;
        view = nullptr;
        size = 0;
    }

    bool Open(const std::wstring& path) {
        Reset();
        file = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER fileSize = {};
        if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart <= 0 ||
            static_cast<uint64_t>(fileSize.QuadPart) >
                (std::numeric_limits<size_t>::max)()) {
            Reset();
            return false;
        }
        size = static_cast<uint64_t>(fileSize.QuadPart);
        mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping) {
            Reset();
            return false;
        }
        view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        if (!view) {
            Reset();
            return false;
        }
        return true;
    }
};

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>* bytes) {
    if (!bytes) return false;
    MappedFile mapped;
    if (!mapped.Open(path)) return false;
    bytes->assign(static_cast<const uint8_t*>(mapped.view),
                  static_cast<const uint8_t*>(mapped.view) +
                      static_cast<size_t>(mapped.size));
    return true;
}

bool WriteFixture(const std::wstring& inputDir) {
    const std::string header =
        "---\nname: test\nversion: test\nsort: by_weight\n...\n";
    const std::string charMain = header + "\u5148\txian\t1000\n";
    const std::string charExtra = header + "\u5b89\tan\t1000\n";
    const std::string base = header +
        "\u65b9\u6848\tfang an\t1000\n"
        "\u53cd\u611f\tfan gan\t900\n"
        "\u897f\u5b89\txi an\t800\n"
        "\u73b0\u5728\txian zai\t700\n"
        "\u660e\u5929\tming tian\t600\n"
        "\u6ca1\u6709\tmei you\t500\n";
    const std::string ext = header + "\u989d\u5916\te wai\t1000\n";
    const std::string others = header + "\u5176\u4ed6\tqi ta\t1000\n";
    const std::string tencent = header + "\u5929\u5b89\u95e8\ttian an men\t1000\n";
    return WriteUtf8(inputDir + L"\\8105.dict.yaml", charMain) &&
           WriteUtf8(inputDir + L"\\41448.dict.yaml", charExtra) &&
           WriteUtf8(inputDir + L"\\base.dict.yaml", base) &&
           WriteUtf8(inputDir + L"\\ext.dict.yaml", ext) &&
           WriteUtf8(inputDir + L"\\others.dict.yaml", others) &&
           WriteUtf8(inputDir + L"\\tencent.dict.yaml", tencent);
}

template <typename T>
T ReadPacked(const std::vector<uint8_t>& bytes, size_t offset) {
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

template <typename T>
void WritePacked(std::vector<uint8_t>& bytes, size_t offset, const T& value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

pinyin_mixed::MixedIndexHeader LoadHeader(const std::vector<uint8_t>& bytes) {
    return ReadPacked<pinyin_mixed::MixedIndexHeader>(bytes, 0);
}

void StoreHeader(std::vector<uint8_t>& bytes,
                 const pinyin_mixed::MixedIndexHeader& header) {
    WritePacked(bytes, 0, header);
}

void RehashMixed(std::vector<uint8_t>& bytes) {
    auto header = LoadHeader(bytes);
    header.file_checksum = 0;
    StoreHeader(bytes, header);
    header.file_checksum =
        pinyin_mixed::ComputeMixedFileChecksum(bytes.data(), bytes.size());
    StoreHeader(bytes, header);
}

bool SyllableId(const char* name, uint16_t* id) {
    const std::string_view target(name);
    const auto begin = std::begin(pinyin_syllables::kSyllables);
    const auto end = std::end(pinyin_syllables::kSyllables);
    const auto it = std::lower_bound(begin, end, target,
        [](std::string_view left, std::string_view right) { return left < right; });
    if (it == end || *it != target) return false;
    *id = static_cast<uint16_t>(std::distance(begin, it));
    return true;
}

bool FindTrieNode(const pinyin_mixed::MixedIndexReader& reader,
                  const char* const* syllables,
                  size_t count,
                  uint32_t* nodeOut) {
    if (!nodeOut || count == 0 || count > pinyin_mixed::kMixedIndexMaxSyllables) {
        return false;
    }
    uint32_t node = 0;
    for (size_t i = 0; i < count; ++i) {
        uint16_t syllableId = 0;
        uint32_t child = 0;
        if (!SyllableId(syllables[i], &syllableId) ||
            !reader.find_child(node, syllableId, &child)) {
            return false;
        }
        node = child;
    }
    *nodeOut = node;
    return true;
}

bool NodeHasWord(const pinyin_mixed::MixedIndexReader& reader,
                 const std::vector<uint8_t>& dictBytes,
                 uint32_t nodeIndex,
                 const char* expectedWord) {
    const auto header = ReadPacked<DictFileHeader>(dictBytes, 0);
    const auto& node = reader.nodes()[nodeIndex];
    const char* pool = reinterpret_cast<const char*>(
        dictBytes.data() + header.string_pool_offset);
    for (uint32_t i = 0; i < node.term_count; ++i) {
        const auto& term = reader.terms()[node.term_begin + i];
        if (std::strcmp(pool + term.word_offset, expectedWord) == 0) return true;
    }
    return false;
}

bool SingleTermKey(const pinyin_mixed::MixedIndexReader& reader,
                   uint32_t nodeIndex,
                   uint32_t* keyIndex) {
    const auto& node = reader.nodes()[nodeIndex];
    if (node.term_count != 1) return false;
    *keyIndex = reader.terms()[node.term_begin].source_key_index;
    return true;
}
bool ValidateLoadedFixture(const std::vector<uint8_t>& dictBytes,
                           const std::vector<uint8_t>& mixedBytes,
                           const char* label) {
    const char fnvProbe = 'a';
    if (pinyin_mixed::Fnv1a64(&fnvProbe, 1) != 0xaf63dc4c8601ec8cull) {
        return Fail("FNV-1a 64 offset basis is not the standard value");
    }
    const auto mixedHeader = LoadHeader(mixedBytes);
    const auto dictHeader = ReadPacked<DictFileHeader>(dictBytes, 0);
    const std::string revision = pinyin_mixed::DictionaryRevisionAscii();
    if (mixedHeader.magic != pinyin_mixed::kMixedIndexMagic ||
        mixedHeader.format_version != pinyin_mixed::kMixedIndexFormatVersion ||
        mixedHeader.header_size != sizeof(pinyin_mixed::MixedIndexHeader) ||
        mixedHeader.total_file_size != mixedBytes.size()) {
        return Fail((std::string(label) + ": sidecar header identity mismatch").c_str());
    }
    if (mixedHeader.source_dict_version != DICT_BIN_VERSION_V3 ||
        mixedHeader.source_dict_entry_count != dictHeader.entry_count ||
        mixedHeader.source_dict_key_count != dictHeader.root_base ||
        mixedHeader.source_dict_string_pool_size != dictHeader.string_pool_size ||
        mixedHeader.syllable_table_version != pinyin_mixed::SyllableTableVersion()) {
        return Fail((std::string(label) + ": sidecar source metadata mismatch").c_str());
    }
    if (mixedHeader.source_dict_checksum !=
            pinyin_mixed::Fnv1a64(dictBytes.data(), dictBytes.size()) ||
        mixedHeader.source_dict_header_fingerprint !=
            pinyin_mixed::SourceDictHeaderFingerprint(dictHeader, revision) ||
        mixedHeader.file_checksum !=
            pinyin_mixed::ComputeMixedFileChecksum(mixedBytes.data(), mixedBytes.size())) {
        return Fail((std::string(label) + ": sidecar checksum mismatch").c_str());
    }
    const size_t revisionLength = strnlen(mixedHeader.source_dict_revision,
                                          sizeof(mixedHeader.source_dict_revision));
    if (std::string_view(mixedHeader.source_dict_revision, revisionLength) != revision) {
        return Fail((std::string(label) + ": sidecar revision mismatch").c_str());
    }
    if (mixedHeader.term_count != 11 ||
        mixedHeader.edge_count == 0 ||
        mixedHeader.node_count != mixedHeader.edge_count + 1) {
        return Fail((std::string(label) + ": fixture trie counts mismatch").c_str());
    }

    pinyin_mixed::MixedIndexReader reader;
    std::string error;
    if (!reader.attach(mixedBytes.data(), mixedBytes.size(),
                       dictBytes.data(), dictBytes.size(), &error)) {
        return Fail((std::string(label) + ": attach failed: " + error).c_str());
    }

    struct ExpectedWord {
        const char* const* syllables;
        size_t syllableCount;
        const char* word;
    };
    const char* fangAn[] = {"fang", "an"};
    const char* fanGan[] = {"fan", "gan"};
    const char* xiAn[] = {"xi", "an"};
    const char* xian[] = {"xian"};
    const char* xianZai[] = {"xian", "zai"};
    const char* mingTian[] = {"ming", "tian"};
    const char* meiYou[] = {"mei", "you"};
    const char* eWai[] = {"e", "wai"};
    const char* qiTa[] = {"qi", "ta"};
    const char* tianAnMen[] = {"tian", "an", "men"};
    const char* an[] = {"an"};
    const ExpectedWord expected[] = {
        {fangAn, 2, "\u65b9\u6848"},
        {fanGan, 2, "\u53cd\u611f"},
        {xiAn, 2, "\u897f\u5b89"},
        {xian, 1, "\u5148"},
        {xianZai, 2, "\u73b0\u5728"},
        {mingTian, 2, "\u660e\u5929"},
        {meiYou, 2, "\u6ca1\u6709"},
        {eWai, 2, "\u989d\u5916"},
        {qiTa, 2, "\u5176\u4ed6"},
        {tianAnMen, 3, "\u5929\u5b89\u95e8"},
        {an, 1, "\u5b89"}
    };
    uint32_t fangAnNode = 0;
    uint32_t fanGanNode = 0;
    uint32_t xiAnNode = 0;
    uint32_t xianNode = 0;
    for (const ExpectedWord& item : expected) {
        uint32_t node = 0;
        if (!FindTrieNode(reader, item.syllables, item.syllableCount, &node) ||
            !NodeHasWord(reader, dictBytes, node, item.word)) {
            return Fail((std::string(label) + ": missing expected trie term " +
                         item.word).c_str());
        }
        if (item.syllables == fangAn) fangAnNode = node;
        if (item.syllables == fanGan) fanGanNode = node;
        if (item.syllables == xiAn) xiAnNode = node;
        if (item.syllables == xian) xianNode = node;
    }
    if (NodeHasWord(reader, dictBytes, fangAnNode, "\u53cd\u611f") ||
        NodeHasWord(reader, dictBytes, fanGanNode, "\u65b9\u6848")) {
        return Fail((std::string(label) + ": fang+an/fan+gan boundaries leaked").c_str());
    }
    if (NodeHasWord(reader, dictBytes, xiAnNode, "\u5148") ||
        NodeHasWord(reader, dictBytes, xianNode, "\u897f\u5b89")) {
        return Fail((std::string(label) + ": xi+an/xian boundaries leaked").c_str());
    }
    uint32_t fangAnKey = 0;
    uint32_t fanGanKey = 0;
    uint32_t xiAnKey = 0;
    uint32_t xianKey = 0;
    if (!SingleTermKey(reader, fangAnNode, &fangAnKey) ||
        !SingleTermKey(reader, fanGanNode, &fanGanKey) ||
        !SingleTermKey(reader, xiAnNode, &xiAnKey) ||
        !SingleTermKey(reader, xianNode, &xianKey) ||
        fangAnKey != fanGanKey || xiAnKey != xianKey) {
        return Fail((std::string(label) + ": true boundaries did not share the expected source keys").c_str());
    }

    const char* pool = reinterpret_cast<const char*>(
        dictBytes.data() + dictHeader.string_pool_offset);
    for (uint32_t i = 0; i < mixedHeader.term_count; ++i) {
        const auto& term = reader.terms()[i];
        if (term.source_entry_index >= dictHeader.entry_count ||
            term.word_offset >= dictHeader.string_pool_size) {
            return Fail((std::string(label) + ": term reference is out of bounds").c_str());
        }
        const auto sourceEntry = ReadPacked<DictFileEntry>(
            dictBytes, dictHeader.entry_index_offset +
                        static_cast<size_t>(term.source_entry_index) * sizeof(DictFileEntry));
        if (sourceEntry.word_offset != term.word_offset ||
            sourceEntry.frequency != term.frequency ||
            std::strcmp(pool + term.word_offset, "") == 0) {
            return Fail((std::string(label) + ": term does not map to source entry").c_str());
        }
    }
    return true;
}

bool ExpectReject(const std::vector<uint8_t>& mixedBytes,
                  const std::vector<uint8_t>& dictBytes,
                  const char* expectedSubstring,
                  const char* label) {
    pinyin_mixed::MixedIndexReader reader;
    std::string error;
    if (reader.attach(mixedBytes.data(), mixedBytes.size(),
                      dictBytes.data(), dictBytes.size(), &error)) {
        std::fprintf(stderr, "FAIL: corrupted sidecar accepted: %s\n", label);
        return false;
    }
    if (expectedSubstring &&
        error.find(expectedSubstring) == std::string::npos) {
        std::fprintf(stderr, "FAIL: %s rejection reason mismatch: %s\n",
                     label, error.c_str());
        return false;
    }
    std::printf("  reject %-26s -> %s\n", label, error.c_str());
    return true;
}

bool RunCorruptionTests(const std::vector<uint8_t>& mixed,
                        const std::vector<uint8_t>& dict) {
    const auto header = LoadHeader(mixed);
    const auto dictHeader = ReadPacked<DictFileHeader>(dict, 0);
    auto expect_reject = [&](std::vector<uint8_t> mutated,
                             const char* expected,
                             const char* label) -> bool {
        RehashMixed(mutated);
        return ExpectReject(mutated, dict, expected, label);
    };

    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        h.magic = 0;
        StoreHeader(bad, h);
        if (!expect_reject(bad, "magic mismatch", "wrong magic")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        h.format_version = 999;
        StoreHeader(bad, h);
        if (!expect_reject(bad, "format version", "wrong format version")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        h.header_size = sizeof(pinyin_mixed::MixedIndexHeader) - 1;
        StoreHeader(bad, h);
        if (!expect_reject(bad, "header size", "wrong header size")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        h.reserved[0] = 1;
        StoreHeader(bad, h);
        if (!expect_reject(bad, "reserved", "nonzero reserved field")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        h.source_dict_revision[0] = 'X';
        StoreHeader(bad, h);
        if (!expect_reject(bad, "revision mismatch", "wrong dictionary revision")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        h.syllable_table_version ^= 1u;
        StoreHeader(bad, h);
        if (!expect_reject(bad, "syllable table", "wrong syllable table version")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        h.source_dict_header_fingerprint ^= 1ull;
        StoreHeader(bad, h);
        if (!expect_reject(bad, "header fingerprint", "wrong source header fingerprint")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        h.source_dict_checksum ^= 1ull;
        StoreHeader(bad, h);
        if (!expect_reject(bad, "source dictionary checksum", "wrong source dictionary checksum")) return false;
    }
    {
        auto bad = mixed;
        bad.back() ^= 0x5A;
        if (!ExpectReject(bad, dict, "file checksum", "corrupt file checksum")) return false;
    }
    {
        auto bad = mixed;
        bad.pop_back();
        if (!ExpectReject(bad, dict, "file size", "truncated sidecar")) return false;
    }
    {
        auto bad = dict;
        const auto h = ReadPacked<DictFileHeader>(bad, 0);
        bad[h.string_pool_offset + h.string_pool_size - 1] ^= 0x01;
        if (!ExpectReject(mixed, bad, "source dictionary checksum", "corrupt source dict")) return false;
    }
    {
        auto bad = dict;
        auto h = ReadPacked<DictFileHeader>(bad, 0);
        h.version = DICT_BIN_VERSION_V2;
        WritePacked(bad, 0, h);
        if (!ExpectReject(mixed, bad, "not v3", "wrong source dict version")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        h.node_count = (std::numeric_limits<uint32_t>::max)();
        StoreHeader(bad, h);
        if (!expect_reject(bad, "section layout", "overflowing node count")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        auto node = ReadPacked<pinyin_mixed::MixedIndexNode>(bad, h.nodes_offset);
        node.edge_begin = 1;
        WritePacked(bad, h.nodes_offset, node);
        if (!expect_reject(bad, "CSR", "non-contiguous node edges")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        auto node = ReadPacked<pinyin_mixed::MixedIndexNode>(bad, h.nodes_offset);
        node.edge_count = (std::numeric_limits<uint32_t>::max)();
        WritePacked(bad, h.nodes_offset, node);
        if (!expect_reject(bad, "out of bounds", "node range overflow")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        auto edge = ReadPacked<pinyin_mixed::MixedIndexEdge>(bad, h.edges_offset);
        edge.child = h.node_count;
        WritePacked(bad, h.edges_offset, edge);
        if (!expect_reject(bad, "edge is invalid", "edge child out of bounds")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        auto edge = ReadPacked<pinyin_mixed::MixedIndexEdge>(bad, h.edges_offset);
        edge.syllable_id = (std::numeric_limits<uint16_t>::max)();
        WritePacked(bad, h.edges_offset, edge);
        if (!expect_reject(bad, "edge is invalid", "edge syllable out of bounds")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        auto edge = ReadPacked<pinyin_mixed::MixedIndexEdge>(bad, h.edges_offset);
        edge.child = 0;
        WritePacked(bad, h.edges_offset, edge);
        if (!expect_reject(bad, "point forward", "edge cycle")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        uint32_t parent = h.node_count;
        pinyin_mixed::MixedIndexNode node;
        for (uint32_t i = 0; i < h.node_count; ++i) {
            node = ReadPacked<pinyin_mixed::MixedIndexNode>(
                bad, h.nodes_offset + static_cast<size_t>(i) * sizeof(pinyin_mixed::MixedIndexNode));
            if (node.edge_count >= 2) {
                parent = i;
                break;
            }
        }
        if (parent == h.node_count) return Fail("fixture has no branching node");
        const size_t firstOffset = h.edges_offset +
            static_cast<size_t>(node.edge_begin) * sizeof(pinyin_mixed::MixedIndexEdge);
        auto first = ReadPacked<pinyin_mixed::MixedIndexEdge>(bad, firstOffset);
        auto second = ReadPacked<pinyin_mixed::MixedIndexEdge>(
            bad, firstOffset + sizeof(pinyin_mixed::MixedIndexEdge));
        std::swap(first.syllable_id, second.syllable_id);
        std::swap(first.first_char, second.first_char);
        WritePacked(bad, firstOffset, first);
        WritePacked(bad, firstOffset + sizeof(pinyin_mixed::MixedIndexEdge), second);
        if (!expect_reject(bad, "not strictly sorted", "unsorted node edges")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        auto node = ReadPacked<pinyin_mixed::MixedIndexNode>(bad, h.nodes_offset);
        node.max_subtree_frequency = 0;
        WritePacked(bad, h.nodes_offset, node);
        if (!expect_reject(bad, "subtree frequency", "wrong subtree frequency")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        struct SingleTerm {
            uint32_t nodeIndex = 0;
            uint32_t termIndex = 0;
        } single;
        bool found = false;
        for (uint32_t i = 0; i < h.node_count; ++i) {
            const auto node = ReadPacked<pinyin_mixed::MixedIndexNode>(
                bad, h.nodes_offset + static_cast<size_t>(i) * sizeof(pinyin_mixed::MixedIndexNode));
            if (node.term_count == 1) {
                single.nodeIndex = i;
                single.termIndex = node.term_begin;
                found = true;
                break;
            }
        }
        if (!found) return Fail("fixture has no single-term node");
        const size_t offset = h.terms_offset +
            static_cast<size_t>(single.termIndex) * sizeof(pinyin_mixed::MixedIndexTerm);
        auto term = ReadPacked<pinyin_mixed::MixedIndexTerm>(bad, offset);
        term.word_offset = dictHeader.string_pool_size;
        WritePacked(bad, offset, term);
        if (!expect_reject(bad, "out of bounds", "term word offset out of bounds")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        for (uint32_t i = 0; i < h.node_count; ++i) {
            const auto node = ReadPacked<pinyin_mixed::MixedIndexNode>(
                bad, h.nodes_offset + static_cast<size_t>(i) * sizeof(pinyin_mixed::MixedIndexNode));
            if (node.term_count != 1) continue;
            const size_t offset = h.terms_offset +
                static_cast<size_t>(node.term_begin) * sizeof(pinyin_mixed::MixedIndexTerm);
            auto term = ReadPacked<pinyin_mixed::MixedIndexTerm>(bad, offset);
            term.source_entry_index = dictHeader.entry_count;
            WritePacked(bad, offset, term);
            break;
        }
        if (!expect_reject(bad, "out of bounds", "term entry index out of bounds")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        for (uint32_t i = 0; i < h.node_count; ++i) {
            const auto node = ReadPacked<pinyin_mixed::MixedIndexNode>(
                bad, h.nodes_offset + static_cast<size_t>(i) * sizeof(pinyin_mixed::MixedIndexNode));
            if (node.term_count != 1) continue;
            const size_t offset = h.terms_offset +
                static_cast<size_t>(node.term_begin) * sizeof(pinyin_mixed::MixedIndexTerm);
            auto term = ReadPacked<pinyin_mixed::MixedIndexTerm>(bad, offset);
            term.source_key_index = dictHeader.root_base;
            WritePacked(bad, offset, term);
            break;
        }
        if (!expect_reject(bad, "out of bounds", "term source key index out of bounds")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        uint32_t termIndex = 0;
        for (uint32_t i = 0; i < h.node_count; ++i) {
            const auto node = ReadPacked<pinyin_mixed::MixedIndexNode>(
                bad, h.nodes_offset + static_cast<size_t>(i) * sizeof(pinyin_mixed::MixedIndexNode));
            if (node.term_count == 1) {
                termIndex = node.term_begin;
                break;
            }
        }
        const size_t offset = h.terms_offset +
            static_cast<size_t>(termIndex) * sizeof(pinyin_mixed::MixedIndexTerm);
        auto term = ReadPacked<pinyin_mixed::MixedIndexTerm>(bad, offset);
        term.frequency += 1;
        WritePacked(bad, offset, term);
        if (!expect_reject(bad, "does not match source dict entry", "term frequency mismatch")) return false;
    }
    {
        auto bad = mixed;
        auto h = LoadHeader(bad);
        uint32_t termIndex = 0;
        for (uint32_t i = 0; i < h.node_count; ++i) {
            const auto node = ReadPacked<pinyin_mixed::MixedIndexNode>(
                bad, h.nodes_offset + static_cast<size_t>(i) * sizeof(pinyin_mixed::MixedIndexNode));
            if (node.term_count == 1) {
                termIndex = node.term_begin;
                break;
            }
        }
        const size_t offset = h.terms_offset +
            static_cast<size_t>(termIndex) * sizeof(pinyin_mixed::MixedIndexTerm);
        auto term = ReadPacked<pinyin_mixed::MixedIndexTerm>(bad, offset);
        term.source_key_index = (term.source_key_index + 1) % dictHeader.root_base;
        WritePacked(bad, offset, term);
        if (!expect_reject(bad, nullptr, "term source key mismatch")) return false;
    }
    return true;
}
bool RunFixtureTest() {
    wchar_t tempRoot[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tempRoot) == 0) return Fail("GetTempPathW failed");
    const std::wstring root = std::wstring(tempRoot) +
        L"pinyinime_mixed_index_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
        std::to_wstring(GetTickCount64());
    const std::wstring inputDir = root + L"\\cn_dicts";
    const std::wstring run1 = root + L"\\run1";
    const std::wstring run2 = root + L"\\run2";
    bool ok = EnsureDirectory(root) && EnsureDirectory(inputDir) &&
              EnsureDirectory(run1) && EnsureDirectory(run2);
    if (!ok) {
        Fail("cannot create fixture directories");
        DeleteDirectoryFiles(root);
        return false;
    }
    if (!WriteFixture(inputDir)) {
        Fail("cannot write fixture dictionaries");
        DeleteDirectoryFiles(root);
        return false;
    }

    const std::wstring compiler = ExecutableDirectory() + L"dict_compiler.exe";
    const std::wstring dict1Path = run1 + L"\\dict.bin";
    const std::wstring dict2Path = run2 + L"\\dict.bin";
    const std::wstring mixed1Path = run1 + L"\\dict_mixed.bin";
    const std::wstring mixed2Path = run2 + L"\\dict_mixed.bin";

    const double compileStart = NowMilliseconds();
    const DWORD run1Code = RunCompilerProcess(compiler, inputDir, dict1Path);
    const double compile1Ms = NowMilliseconds() - compileStart;
    const double compile2Start = NowMilliseconds();
    const DWORD run2Code = RunCompilerProcess(compiler, inputDir, dict2Path);
    const double compile2Ms = NowMilliseconds() - compile2Start;
    if (run1Code != 0 || run2Code != 0) {
        Fail("dict_compiler failed on fixture");
        DeleteDirectoryFiles(root);
        return false;
    }
    std::printf("Fixture compile: run1=%.2f ms run2=%.2f ms\n", compile1Ms, compile2Ms);

    std::vector<uint8_t> dict1;
    std::vector<uint8_t> dict2;
    std::vector<uint8_t> mixed1;
    std::vector<uint8_t> mixed2;
    if (!ReadFileBytes(dict1Path, &dict1) ||
        !ReadFileBytes(dict2Path, &dict2) ||
        !ReadFileBytes(mixed1Path, &mixed1) ||
        !ReadFileBytes(mixed2Path, &mixed2)) {
        Fail("cannot read fixture outputs");
        DeleteDirectoryFiles(root);
        return false;
    }
    if (dict1 != dict2 || mixed1 != mixed2) {
        Fail("repeated builds are not byte-identical");
        ok = false;
    } else {
        std::printf("Deterministic rebuild: PASS (dict.bin=%zu bytes, dict_mixed.bin=%zu bytes)\n",
                    dict1.size(), mixed1.size());
    }
    if (ok && !ValidateLoadedFixture(dict1, mixed1, "fixture")) ok = false;

    std::wstring manifestError;
    if (ok && !pinyin_dict::ValidateMixedIndexFile(mixed1Path, dict1Path, &manifestError)) {
        std::string narrowError;
        for (wchar_t ch : manifestError) {
            narrowError.push_back(ch >= 0x20 && ch <= 0x7E ? static_cast<char>(ch) : '?');
        }
        Fail(("ValidateMixedIndexFile rejected valid fixture: " + narrowError).c_str());
        ok = false;
    }

    if (ok && !RunCorruptionTests(mixed1, dict1)) ok = false;

    if (ok) {
        const std::wstring lockedBase = root + L"\\locked_mixed_case.bin";
        const std::wstring lockedMixed = root + L"\\locked_mixed_case_mixed.bin";
        HANDLE lock = CreateFileW(lockedMixed.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                                  nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (lock == INVALID_HANDLE_VALUE) {
            Fail("cannot create sidecar lock fixture");
            ok = false;
        } else {
            const DWORD code = RunCompilerProcess(compiler, inputDir, lockedBase);
            const bool failedCleanly = code != 0 &&
                GetFileAttributesW(lockedBase.c_str()) == INVALID_FILE_ATTRIBUTES;
            CloseHandle(lock);
            if (!failedCleanly) {
                Fail("compiler did not fail cleanly when mixed sidecar could not be published");
                ok = false;
            } else {
                std::printf("Sidecar publish failure: PASS (exit=%lu, dict.bin removed)\n",
                            static_cast<unsigned long>(code));
            }
        }
        DeleteFileW(lockedBase.c_str());
        DeleteFileW(lockedMixed.c_str());
    }

    DeleteDirectoryFiles(root);
    return ok;
}

bool MeasureRealFiles(const std::wstring& dictPath, const std::wstring& mixedPath) {
    PROCESS_MEMORY_COUNTERS_EX before = {};
    before.cb = sizeof(before);
    if (!GetProcessMemoryInfo(GetCurrentProcess(),
                              reinterpret_cast<PPROCESS_MEMORY_COUNTERS>(&before),
                              sizeof(before))) {
        return Fail("cannot read baseline process memory");
    }

    MappedFile dictMap;
    MappedFile mixedMap;
    if (!dictMap.Open(dictPath) || !mixedMap.Open(mixedPath)) {
        return Fail("cannot map real dict.bin/dict_mixed.bin");
    }

    pinyin_mixed::MixedIndexReader reader;
    std::string error;
    const double firstStart = NowMilliseconds();
    if (!reader.attach(mixedMap.view, static_cast<size_t>(mixedMap.size),
                       dictMap.view, static_cast<size_t>(dictMap.size), &error)) {
        return Fail(("real sidecar attach failed: " + error).c_str());
    }
    const double firstAttachMs = NowMilliseconds() - firstStart;

    PROCESS_MEMORY_COUNTERS_EX after = {};
    after.cb = sizeof(after);
    if (!GetProcessMemoryInfo(GetCurrentProcess(),
                              reinterpret_cast<PPROCESS_MEMORY_COUNTERS>(&after),
                              sizeof(after))) {
        return Fail("cannot read post-load process memory");
    }

    double warmMin = (std::numeric_limits<double>::max)();
    double warmTotal = 0.0;
    constexpr int kWarmRuns = 8;
    for (int i = 0; i < kWarmRuns; ++i) {
        pinyin_mixed::MixedIndexReader warm;
        std::string warmError;
        const double start = NowMilliseconds();
        if (!warm.attach(mixedMap.view, static_cast<size_t>(mixedMap.size),
                         dictMap.view, static_cast<size_t>(dictMap.size), &warmError)) {
            return Fail(("warm attach failed: " + warmError).c_str());
        }
        const double elapsed = NowMilliseconds() - start;
        warmMin = (std::min)(warmMin, elapsed);
        warmTotal += elapsed;
    }

    const char* fangAn[] = {"fang", "an"};
    const char* fanGan[] = {"fan", "gan"};
    const char* xiAn[] = {"xi", "an"};
    const char* xian[] = {"xian"};
    const char* xianZai[] = {"xian", "zai"};
    const char* mingTian[] = {"ming", "tian"};
    const char* meiYou[] = {"mei", "you"};
    struct Path { const char* const* syllables; size_t count; };
    const Path paths[] = {
        {fangAn, 2}, {fanGan, 2}, {xiAn, 2}, {xian, 1},
        {xianZai, 2}, {mingTian, 2}, {meiYou, 2}
    };
    uint32_t found = 0;
    for (const Path& path : paths) {
        uint32_t node = 0;
        if (FindTrieNode(reader, path.syllables, path.count, &node)) ++found;
    }
    constexpr int kLookupRuns = 20000;
    uint64_t hitSink = 0;
    const double lookupStart = NowMilliseconds();
    for (int i = 0; i < kLookupRuns; ++i) {
        for (const Path& path : paths) {
            uint32_t node = 0;
            if (FindTrieNode(reader, path.syllables, path.count, &node)) hitSink += node;
        }
    }
    const double lookupMs = NowMilliseconds() - lookupStart;
    if (hitSink == 0) return Fail("lookup benchmark produced no hits");

    const auto& header = reader.header();
    const double lookupAverageUs =
        lookupMs * 1000.0 / (static_cast<double>(kLookupRuns) * (sizeof(paths) / sizeof(paths[0])));
    const uint64_t workingSetDelta =
        after.WorkingSetSize >= before.WorkingSetSize
            ? static_cast<uint64_t>(after.WorkingSetSize - before.WorkingSetSize)
            : 0;
    const size_t auxiliaryStackBytes =
        sizeof(uint16_t) * pinyin_mixed::kMixedIndexMaxSyllables +
        sizeof(uint32_t) * 2;

    std::printf("MEASURE dict_bytes=%llu sidecar_bytes=%llu nodes=%u edges=%u terms=%u\n",
                static_cast<unsigned long long>(dictMap.size),
                static_cast<unsigned long long>(mixedMap.size),
                header.node_count, header.edge_count, header.term_count);
    std::printf("MEASURE load first_attach_ms=%.3f warm_min_ms=%.3f warm_avg_ms=%.3f\n",
                firstAttachMs, warmMin, warmTotal / kWarmRuns);
    std::printf("MEASURE memory baseline_ws=%llu after_ws=%llu delta_ws=%llu peak_ws=%llu private_bytes=%llu validation_temp_bytes=%u\n",
                static_cast<unsigned long long>(before.WorkingSetSize),
                static_cast<unsigned long long>(after.WorkingSetSize),
                static_cast<unsigned long long>(workingSetDelta),
                static_cast<unsigned long long>(after.PeakWorkingSetSize),
                static_cast<unsigned long long>(after.PrivateUsage),
                header.node_count);
    std::printf("MEASURE query paths_found=%u/%zu avg_us=%.4f aux_heap_bytes=0 aux_stack_bytes=%zu\n",
                found, sizeof(paths) / sizeof(paths[0]),
                lookupAverageUs, auxiliaryStackBytes);
    return true;
}

std::wstring WidenAscii(const char* text) {
    if (!text) return {};
    return std::wstring(text, text + std::strlen(text));
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "--measure") {
        return MeasureRealFiles(WidenAscii(argv[2]), WidenAscii(argv[3])) ? 0 : 1;
    }
    if (argc != 1) {
        std::fprintf(stderr, "Usage: test_mixed_index [--measure <dict.bin> <dict_mixed.bin>]\n");
        return 1;
    }
    if (!RunFixtureTest()) return 1;
    std::printf("Mixed index test passed\n");
    return 0;
}
