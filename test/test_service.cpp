// test/test_service.cpp — Standalone test dict service
//
// Starts a lightweight dictionary service with TEST IPC names (isolated
// from the production PinyinIME service). Loads dict.bin and serves
// queries via the same IPC protocol as the production service.
//
// Usage: test_service.exe [path\to\dict.bin] [mixed-delay-ms] [corrupt-mixed]
//   If no path given, looks for dict.bin next to the executable.
//   The optional delay/corrupt flags are test-only fault injection for mode-3 IPC.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <cstdint>
#include <cstdarg>
#include <cstdlib>
#include <unordered_map>

#include "../shared/dict_binary.h"
#include "../service/mixed_service.h"
#include "../service/mixed_ipc.h"
#include "../shared/hot_dict.h"
#include <unordered_set>
#include "../shared/ipc_protocol.h"
#include "../shared/unique_handle.h"
#include "test_common.h"
#include "../shared/double_pinyin.h"
#include "../shared/professional_dictionary_store.h"

// ═══════════════════════════════════════════════════════════════════════════

static void LOG(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    fflush(stdout);
}

// ═══════════════════════════════════════════════════════════════════════════

class TestDictService {
public:
    bool initialize(const wchar_t* dictPath) {
        LOG("[TestService] Loading dict.bin: %ls\n", dictPath);

        // Open dict.bin
        HANDLE hFile = CreateFileW(dictPath, GENERIC_READ, FILE_SHARE_READ,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile == INVALID_HANDLE_VALUE) {
            LOG("[TestService] FAIL: Cannot open dict.bin (err=%lu)\n", GetLastError());
            return false;
        }

        // Read header
        DictFileHeader diskHeader;
        DWORD bytesRead = 0;
        if (!ReadFile(hFile, &diskHeader, sizeof(diskHeader), &bytesRead, nullptr) ||
            bytesRead != sizeof(diskHeader)) {
            LOG("[TestService] FAIL: Cannot read header\n");
            CloseHandle(hFile);
            return false;
        }
        LOG("[TestService] Header: magic=0x%08X ver=%u size=%u entries=%u\n",
            diskHeader.magic, diskHeader.version, diskHeader.total_file_size, diskHeader.entry_count);
        LARGE_INTEGER fileSize = {};
        if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0 ||
            static_cast<uint64_t>(diskHeader.total_file_size) !=
                static_cast<uint64_t>(fileSize.QuadPart)) {
            LOG("[TestService] FAIL: dict.bin size mismatch\n");
            CloseHandle(hFile);
            return false;
        }
        m_dictFileSize = static_cast<uint64_t>(fileSize.QuadPart);

        if (diskHeader.magic != DICT_BIN_MAGIC) {
            LOG("[TestService] FAIL: Bad magic\n");
            CloseHandle(hFile);
            return false;
        }

        // Memory-map dict.bin
        HANDLE hMapping = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
        CloseHandle(hFile);
        if (!hMapping) {
            LOG("[TestService] FAIL: CreateFileMapping (err=%lu)\n", GetLastError());
            return false;
        }

        void* view = MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, 0);
        if (!view) {
            LOG("[TestService] FAIL: MapViewOfFile (err=%lu)\n", GetLastError());
            CloseHandle(hMapping);
            return false;
        }

        if (!m_dictReader.attach(view)) {
            LOG("[TestService] FAIL: BinaryDictReader::attach() failed\n");
            UnmapViewOfFile(view);
            CloseHandle(hMapping);
            return false;
        }

        m_dictView.reset(view);
        m_dictMapping.reset(hMapping);
        // Quick smoke test: verify dict lookups work
        uint32_t tc = 0;
        m_dictReader.find("ni", tc);
        if (tc == 0) {
            LOG("[TestService] FAIL: dict lookup broken (find('ni') returned 0)\n");
            return false;
        }
        LOG("[TestService] Dict loaded OK: %zu keys, %zu entries (find('ni')=%u)\n",
            m_dictReader.stateCount(), m_dictReader.entryCount(), tc);

        const std::wstring path(dictPath);
        const size_t slashPos = path.find_last_of(L"\\/");
        m_dataDir = slashPos == std::wstring::npos ? std::wstring() : path.substr(0, slashPos + 1);
        m_dictFingerprint = pinyin_mixed::Fnv1a64(
            m_dictView.get(), static_cast<size_t>(m_dictFileSize));
        {
            const std::wstring mixedPath = pinyin_mixed::DeriveMixedSidecarPath(path);
            std::string mixedError;
            if (m_mixed.initialize(mixedPath, m_dictView.get(), m_dictFileSize,
                                   m_dictReader, &mixedError) &&
                m_mixed.generationFingerprint() == m_dictFingerprint) {
                LOG("[TestService] Mixed index loaded: nodes=%u terms=%u version=%u\n",
                    m_mixed.reader().header().node_count,
                    m_mixed.reader().header().term_count,
                    m_mixed.indexVersion());
            } else {
                m_mixed.reset();
                LOG("[TestService] WARN: mixed index unavailable (%s); legacy-only\n",
                    mixedError.c_str());
            }
        }
        auto attach = [&](BinaryDictReader& reader, unique_handle& mapping,
                          scoped_unmap& view, const wchar_t* name) {
            const std::wstring filePath = m_dataDir + name;
            HANDLE file = CreateFileW(filePath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return false;
            HANDLE map = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
            CloseHandle(file);
            if (!map) return false;
            void* mapped = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
            if (!mapped || !reader.attach(mapped)) {
                if (mapped) UnmapViewOfFile(mapped);
                CloseHandle(map);
                return false;
            }
            view.reset(mapped);
            mapping.reset(map);
            return true;
        };
        attach(m_enDict, m_enMapping, m_enView, L"en_dict.bin");
        attach(m_fullMixedDict, m_fullMixedMapping, m_fullMixedView, L"cn_en.bin");
        const wchar_t* mixedNames[] = {
            L"cn_en_double_pinyin.bin", L"cn_en_flypy.bin", L"cn_en_mspy.bin",
            L"cn_en_sogou.bin", L"cn_en_abc.bin", L"cn_en_jiajia.bin",
            L"cn_en_ziguang.bin"
        };
        for (size_t i = 0; i < kDoublePinyinSchemeCount; ++i) {
            attach(m_schemeMixedDict[i], m_schemeMixedMapping[i],
                   m_schemeMixedView[i], mixedNames[i]);
        }

        m_professionalDictionaries.loadDirectory(m_dataDir);

        // Load hot word cache
        {
            char hotPath[MAX_PATH];
            WideCharToMultiByte(CP_UTF8, 0, dictPath, -1, hotPath, MAX_PATH, nullptr, nullptr);
            char* d = strrchr(hotPath, '.');
            if (d) *d = '\0';
            strcat_s(hotPath, "_hotwords.bin");
            if (m_hotCache.load(hotPath)) {
                LOG("[TestService] Hot cache: %zu entries\n", m_hotCache.count());
            }
        }
        return true;
    }

    bool createIpcChannel() {
        SandboxSecurityAttributes sd;
        LOG("[TestService] Creating IPC objects... (DACL: %s)\n",
            sd.hasDacl() ? "OK" : "NULL");

        // Query/stop use manual-reset; reply matches production auto-reset semantics.
        m_hEvtQuery.reset(CreateEventW(&sd, TRUE, FALSE, TEST_IPC_EVT_QUERY));
        if (!m_hEvtQuery.valid()) {
            LOG("[TestService] FAIL: EvtQuery (err=%lu)\n", GetLastError());
            return false;
        }

        m_hEvtReply.reset(CreateEventW(&sd, FALSE, FALSE, TEST_IPC_EVT_REPLY));
        if (!m_hEvtReply.valid()) {
            LOG("[TestService] FAIL: EvtReply (err=%lu)\n", GetLastError());
            return false;
        }

        m_hEvtStop.reset(CreateEventW(&sd, TRUE, FALSE, TEST_IPC_EVT_STOP));
        if (!m_hEvtStop.valid()) {
            LOG("[TestService] FAIL: EvtStop (err=%lu)\n", GetLastError());
            return false;
        }

        // Reset events that may be in signaled state from a previous crashed run
        ResetEvent(m_hEvtQuery.get());
        ResetEvent(m_hEvtReply.get());
        ResetEvent(m_hEvtStop.get());

        // Create shared memory
        m_hIpcMapping.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &sd,
            PAGE_READWRITE, 0, IPC_MAPPING_SIZE, TEST_IPC_MAPPING));
        if (!m_hIpcMapping.valid()) {
            LOG("[TestService] FAIL: Mapping (err=%lu)\n", GetLastError());
            return false;
        }
        bool isCreator = (GetLastError() != ERROR_ALREADY_EXISTS);

        void* view = MapViewOfFile(m_hIpcMapping.get(), FILE_MAP_ALL_ACCESS, 0, 0, 0);
        if (!view) {
            LOG("[TestService] FAIL: MapViewOfFile (err=%lu)\n", GetLastError());
            return false;
        }

        if (isCreator) memset(view, 0, IPC_MAPPING_SIZE);
        IpcHeader* hdr = ipcHeader(view);
        hdr->query_id = 0;
        hdr->status = IPC_STATUS_IDLE;

        m_ipcView.reset(view);

        // Create mutex
        m_hIpcMutex.reset(CreateMutexW(&sd, FALSE, TEST_IPC_MUTEX));
        LOG("[TestService] IPC mutex: %s\n", m_hIpcMutex.valid() ? "OK" : "FAIL");

        // Signal ready
        m_hServiceReady.reset(CreateEventW(&sd, TRUE, FALSE, TEST_SERVICE_READY));
        if (m_hServiceReady.valid()) SetEvent(m_hServiceReady.get());

        LOG("[TestService] IPC channel ready (isCreator=%d)\n", isCreator);
        return true;
    }

    void run() {
        LOG("[TestService] IPC loop starting...\n");
        HANDLE waitHandles[2] = { m_hEvtQuery.get(), m_hEvtStop.get() };
        uint64_t queryCount = 0;

        while (true) {
            DWORD waitResult = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);

            if (waitResult == WAIT_OBJECT_0) {
                // Query event
                ResetEvent(m_hEvtQuery.get());  // Manual-reset: consume
                queryCount++;
                processQuery(queryCount);
            } else if (waitResult == WAIT_OBJECT_0 + 1) {
                // Stop event
                LOG("[TestService] Stop signaled (processed %llu queries)\n", queryCount);
                break;
            } else {
                LOG("[TestService] Wait error (err=%lu)\n", GetLastError());
                break;
            }
        }
    }

    void setMixedDelayMs(uint32_t delayMs) { m_mixedDelayMs = delayMs; }
    void setCorruptMixedReply(bool corrupt) { m_corruptMixedReply = corrupt; }

    void shutdown() {
        if (m_hEvtQuery.valid()) SetEvent(m_hEvtQuery.get());  // Wake loop
        m_mixed.reset();
        m_dictView.reset();
        m_dictMapping.reset();
        m_ipcView.reset();
        m_hIpcMapping.reset();
        m_hEvtQuery.reset();
        m_hEvtReply.reset();
        m_hEvtStop.reset();
        m_hIpcMutex.reset();
        m_hServiceReady.reset();
    }

private:
    void processQuery(uint64_t queryId) {
        void* base = m_ipcView.get();
        if (!base) return;

        IpcHeader* hdr = ipcHeader(base);

        // Check status — must be QUERY_PENDING. Once claimed, mark PROCESSING
        // so no new client can overwrite a slow search while it is running.
        uint32_t status = InterlockedCompareExchange(
            reinterpret_cast<volatile LONG*>(&hdr->status),
            IPC_STATUS_PROCESSING, IPC_STATUS_QUERY_PENDING);
        if (status != IPC_STATUS_QUERY_PENDING) {
            LOG("  [%llu] Spurious wakeup (status=%u)\n", queryId, status);
            return;
        }
        const uint32_t requestId = hdr->query_id;
        auto publishResponse = [&](LONG terminalStatus) -> bool {
            if (hdr->query_id != requestId) {
                InterlockedCompareExchange(
                    reinterpret_cast<volatile LONG*>(&hdr->status),
                    IPC_STATUS_IDLE, IPC_STATUS_PROCESSING);
                LOG("  [%llu] Discarded stale response (request=%u current=%u)\n",
                    queryId, requestId, hdr->query_id);
                return false;
            }
            const LONG previous = InterlockedCompareExchange(
                reinterpret_cast<volatile LONG*>(&hdr->status),
                terminalStatus, IPC_STATUS_PROCESSING);
            if (previous != IPC_STATUS_PROCESSING) {
                LOG("  [%llu] Channel changed before publish (status=%u)\n",
                    queryId, previous);
                return false;
            }
            SetEvent(m_hEvtReply.get());
            return true;
        };

        if (hdr->reserved[3] != IPC_PROTOCOL_ABI_VERSION) {
            LOG("  [%llu] Protocol ABI mismatch (got=%u expected=%u)\n",
                queryId, hdr->reserved[3], IPC_PROTOCOL_ABI_VERSION);
            hdr->error_code = IPC_ERROR_PROTOCOL_MISMATCH;
            hdr->output_count = 0;
            hdr->output_total = 0;
            hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
            hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
            publishResponse(IPC_STATUS_ERROR);
            return;
        }

        const uint64_t professionalDictionaryMask =
            ipcRequestProfessionalMask(*hdr);
        const uint32_t rawMode = hdr->reserved[0];
        if (rawMode > static_cast<uint32_t>(IPC_QUERY_MODE_MIXED)) {
            pinyin_mixed::FillIpcReplyCapability(
                hdr, m_mixed.isAvailable(), m_dictFingerprint, m_mixed.indexVersion());
            hdr->error_code = IPC_ERROR_UNSUPPORTED_MODE;
            hdr->output_count = 0;
            hdr->output_total = 0;
            hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
            hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
            publishResponse(IPC_STATUS_ERROR);
            return;
        }
        if (rawMode == static_cast<uint32_t>(IPC_QUERY_MODE_MIXED)) {
            if (m_mixedDelayMs > 0) {
                Sleep(m_mixedDelayMs);
                if (hdr->query_id != requestId) {
                    InterlockedCompareExchange(
                        reinterpret_cast<volatile LONG*>(&hdr->status),
                        IPC_STATUS_IDLE, IPC_STATUS_PROCESSING);
                    LOG("  [%llu] Stale delayed mixed request dropped\n", queryId);
                    return;
                }
            }
            pinyin_mixed::MixedIpcOutcome outcome;
            pinyin_mixed::ProcessMixedIpcQuery(base, hdr, m_mixed, m_dictFingerprint,
                                               nullptr, &outcome);
            if (m_corruptMixedReply &&
                outcome.transportStatus == IPC_STATUS_REPLY_READY) {
                ipcMixedReplyHeader(base)->version = IPC_MIXED_REPLY_VERSION + 1;
            }
            hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
            hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
            publishResponse(static_cast<LONG>(outcome.transportStatus));
            LOG("  [%llu] mode=3 status=%u error=%u sent=%u/%u elapsed_us=%u\n",
                queryId, outcome.mixedStatus, outcome.errorCode,
                outcome.resultCount, outcome.outputTotal, outcome.searchElapsedUs);
            return;
        }

        // Read input
        uint32_t inputLen = hdr->input_len;
        if (inputLen == 0 || inputLen > IPC_MAX_INPUT_LEN) {
            hdr->error_code = IPC_ERROR_QUERY_TOO_LONG;
            hdr->output_count = 0;
            hdr->output_total = 0;
            hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
            hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
            publishResponse(IPC_STATUS_ERROR);
            return;
        }

        char* input = ipcInputBuf(base);
        input[IPC_MAX_INPUT_LEN - 1] = '\0';
        std::string query(input, strnlen(input, inputLen));
        std::string rawSchemeKey;
        const bool mixedEnabled = (hdr->reserved[1] & IPC_QUERY_FLAG_MIXED_CN_EN) != 0;
        const uint32_t mixedScheme = hdr->reserved[2];
        if (mixedEnabled) {
            const size_t canonicalLen = strnlen(input, inputLen);
            if (canonicalLen + 1 < inputLen) {
                rawSchemeKey.assign(input + canonicalLen + 1,
                                    strnlen(input + canonicalLen + 1,
                                            inputLen - canonicalLen - 1));
            }
        }

        const IpcQueryMode queryMode = static_cast<IpcQueryMode>(rawMode);
        LOG("  [%llu] Query (mode=%u): \"%s\"", queryId,
            static_cast<uint32_t>(queryMode), query.c_str());

        std::vector<std::pair<std::string, int>> results;
        if (queryMode == IPC_QUERY_MODE_COMPOSE) {
            results = m_dictReader.compose(query, IPC_MAX_CANDIDATES);
        } else if (queryMode == IPC_QUERY_MODE_EXACT) {
            std::unordered_map<std::string, int> exactMap;
            uint32_t exactCount = 0;
            const DictFileEntry* exact = m_dictReader.find(query, exactCount);
            if (exact) {
                for (uint32_t i = 0; i < exactCount; ++i) {
                    const char* word = m_dictReader.getWord(exact[i].word_offset);
                    if (!word || word[0] == '\0') continue;
                    auto& frequency = exactMap[std::string(word)];
                    frequency = (std::max)(frequency, exact[i].frequency);
                }
            }
            for (const auto& item : m_professionalDictionaries.queryExact(
                     query, professionalDictionaryMask, IPC_MAX_CANDIDATES)) {
                int& frequency = exactMap[item.first];
                frequency = (std::max)(frequency, item.second);
            }
            results.assign(exactMap.begin(), exactMap.end());
            std::sort(results.begin(), results.end(),
                [](const auto& left, const auto& right) {
                    if (left.second != right.second) return left.second > right.second;
                    return left.first < right.first;
                });
        } else {
            results = m_dictReader.query(query, IPC_MAX_CANDIDATES);

            // Augment with hot cache
            if (m_hotCache.isLoaded()) {
                auto hotResults = m_hotCache.query(query, 32);
                std::unordered_set<std::string> seen;
                for (auto& r : results) seen.insert(r.first);
                for (auto& h : hotResults) {
                    if (seen.insert(h.first).second) results.push_back(h);
                }
            }
            if (professionalDictionaryMask != 0) {
                auto professional = m_professionalDictionaries.queryLookup(
                    query, professionalDictionaryMask, 16, IPC_MAX_CANDIDATES);
                std::unordered_set<std::string> seen;
                for (const auto& r : results) seen.insert(r.first);
                for (const auto& item : professional.exact) {
                    if (seen.insert(item.first).second) {
                        results.insert(results.begin(), item);
                    }
                }
                for (const auto& item : professional.prefix) {
                    if (seen.insert(item.first).second) results.push_back(item);
                }
                if (results.size() > IPC_MAX_CANDIDATES) {
                    results.resize(IPC_MAX_CANDIDATES);
                }
            }
            if (mixedEnabled) {
                std::unordered_set<std::string> seen;
                for (const auto& r : results) seen.insert(r.first);
                auto append = [&](BinaryDictReader& reader, const std::string& key) {
                    if (!reader.isReady() || key.empty()) return;
                    for (const auto& item : reader.queryMixed(key, 8, 24)) {
                        if (seen.insert(item.first).second) results.push_back(item);
                    }
                };
                append(m_enDict, query);
                if (mixedScheme == IPC_SCHEME_FULL_PINYIN) {
                    append(m_fullMixedDict, query);
                } else if (mixedScheme < kDoublePinyinSchemeCount) {
                    append(m_schemeMixedDict[mixedScheme], rawSchemeKey);
                }
            }
        }

        LOG(" -> %zu candidates\n", results.size());

        // Write output
        IpcCandidate* output = ipcOutputBuf(base);
        char* strArea = ipcStringArea(base);
        uint32_t strOff = 0;
        uint32_t count = 0;

        for (auto& r : results) {
            if (count >= IPC_MAX_CANDIDATES) break;
            size_t len = r.first.size() + 1;
            if (strOff + len > IPC_STRING_AREA_SIZE) break;
            memcpy(strArea + strOff, r.first.c_str(), len);
            output[count].word_offset = IPC_STRING_AREA_OFFSET + strOff;
            output[count].frequency = r.second;
            strOff += (uint32_t)len;
            count++;
        }

        hdr->output_count = count;
        hdr->output_total = (uint32_t)results.size();
        hdr->error_code = IPC_ERROR_NONE;
        hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
        hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
        pinyin_mixed::FillIpcReplyCapability(
            hdr, m_mixed.isAvailable(), m_dictFingerprint, m_mixed.indexVersion());

        // Signal reply
        publishResponse(IPC_STATUS_REPLY_READY);
    }

    // ── Members ──────────────────────────────────────────────────────────
    unique_handle    m_dictMapping;
    scoped_unmap     m_dictView;
    BinaryDictReader m_dictReader;
    ProfessionalDictionarySet m_professionalDictionaries;
    BinaryDictReader m_enDict;
    BinaryDictReader m_fullMixedDict;
    BinaryDictReader m_schemeMixedDict[kDoublePinyinSchemeCount];
    unique_handle m_enMapping;
    unique_handle m_fullMixedMapping;
    unique_handle m_schemeMixedMapping[kDoublePinyinSchemeCount];
    scoped_unmap m_enView;
    scoped_unmap m_fullMixedView;
    scoped_unmap m_schemeMixedView[kDoublePinyinSchemeCount];
    std::wstring m_dataDir;
    pinyin_mixed::MixedServiceIndex m_mixed;
    uint64_t m_dictFileSize = 0;
    uint64_t m_dictFingerprint = 0;
    HotWordCache     m_hotCache;
    unique_handle    m_hIpcMapping;
    scoped_unmap     m_ipcView;
    unique_handle    m_hEvtQuery;
    unique_handle    m_hEvtReply;
    unique_handle    m_hEvtStop;
    unique_handle    m_hIpcMutex;
    unique_handle    m_hServiceReady;
    uint32_t         m_mixedDelayMs = 0;
    bool             m_corruptMixedReply = false;
};

// ═══════════════════════════════════════════════════════════════════════════

int main(int argc, char* argv[]) {
    LOG("=== Test PinyinIME Dict Service ===\n");

    std::wstring dictPathStr;
    uint32_t mixedDelayMs = 0;
    bool corruptMixedReply = false;
    if (argc >= 3) {
        mixedDelayMs = static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 10));
    }
    if (argc >= 4) {
        corruptMixedReply = std::atoi(argv[3]) != 0;
    }

    if (argc >= 2) {
        // User-provided path: convert from UTF-8
        int wlen = MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, nullptr, 0);
        wchar_t* buf = new wchar_t[wlen];
        MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, buf, wlen);
        dictPathStr = buf;
        delete[] buf;
    } else {
        dictPathStr = defaultDictPath();
    }
    const wchar_t* dictPath = dictPathStr.c_str();

    LOG("[TestService] dict.bin path: %ls\n", dictPath);

    TestDictService service;
    service.setMixedDelayMs(mixedDelayMs);
    service.setCorruptMixedReply(corruptMixedReply);
    if (!service.initialize(dictPath)) {
        LOG("[TestService] FAIL: Initialization failed\n");
        return 1;
    }

    if (!service.createIpcChannel()) {
        LOG("[TestService] FAIL: IPC channel creation failed\n");
        return 1;
    }

    LOG("[TestService] Service is ready. Press Ctrl+C or send stop signal to exit.\n");
    LOG("[TestService] ========================================\n");

    service.run();
    service.shutdown();

    LOG("[TestService] Shutdown complete.\n");
    return 0;
}
