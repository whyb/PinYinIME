// service/dict_service.cpp — PinyinIMEDictService.exe
//
// Self-contained background dictionary service. Responsibilities:
//   1. Auto-compile dict.bin from YAML sources on first launch (if missing).
//   2. Memory-map dict.bin using MapViewOfFile.
//   3. Create named shared memory + named events for IPC with DLL clients.
//   4. Run IPC loop: wait on Evt_Query, process query against dict, write results.
//
#include <windows.h>
#include <sddl.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <atomic>
#include <cstdarg>

#include "../shared/unique_handle.h"
#include "../shared/dict_binary.h"
#include "../shared/hot_dict.h"
#include "../shared/ipc_protocol.h"
#include "../shared/ime_ipc.h"
#include "../shared/install_state.h"
#include "pinyin_version.h"
#include "../shared/runtime_paths.h"
#include "../shared/dictionary_build.h"
#include "../shared/double_pinyin.h"

// ── Logging helper ──────────────────────────────────────────────────────
// The service is started hidden by the installer and by Task Scheduler, so
// stderr may not have a valid console. Use the Win32 file API instead of
// freopen(stderr): the latter can fast-fail with 0xC0000409 in that context.
inline void ServiceLog(const char* fmt, ...) {
    char body[8192] = {};
    va_list args;
    va_start(args, fmt);
    vsnprintf_s(body, sizeof(body), _TRUNCATE, fmt, args);
    va_end(args);

    std::string line = "[svc] ";
    line += body;
    if (line.empty() || line.back() != '\n') line += "\n";
    OutputDebugStringA(line.c_str());

    pinyin_paths::EnsurePinyinDataDirectoriesW();
    const std::wstring path = pinyin_paths::JoinPath(
        pinyin_paths::GetPinyinLogsDirectoryW(), L"service.log");
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, line.data(), (DWORD)line.size(), &written, nullptr);
    CloseHandle(file);
}
#define LOG(...) ServiceLog(__VA_ARGS__)

namespace {

bool ReadSmallUtf8File(const std::wstring& path, std::string* text, DWORD* error) {
    if (text) text->clear();
    if (error) *error = ERROR_SUCCESS;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) *error = GetLastError();
        return false;
    }

    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 64 * 1024) {
        const DWORD readError = GetLastError();
        CloseHandle(file);
        if (error) *error = readError == ERROR_SUCCESS ? ERROR_FILE_INVALID : readError;
        return false;
    }

    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    size_t total = 0;
    while (total < bytes.size()) {
        DWORD read = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(
            bytes.size() - total, 64 * 1024));
        if (!ReadFile(file, bytes.data() + total, chunk, &read, nullptr) || read == 0) {
            const DWORD readError = GetLastError();
            CloseHandle(file);
            if (error) *error = readError == ERROR_SUCCESS ? ERROR_READ_FAULT : readError;
            return false;
        }
        total += read;
    }
    CloseHandle(file);

    size_t first = 0;
    while (first < bytes.size() &&
           (bytes[first] == ' ' || bytes[first] == '\t' ||
            bytes[first] == '\r' || bytes[first] == '\n')) {
        ++first;
    }
    size_t last = bytes.size();
    while (last > first &&
           (bytes[last - 1] == ' ' || bytes[last - 1] == '\t' ||
            bytes[last - 1] == '\r' || bytes[last - 1] == '\n')) {
        --last;
    }
    if (text) *text = bytes.substr(first, last - first);
    return true;
}

bool HasPendingRebootInstallState() {
    const std::wstring statePath = install_state::DefaultPath();
    const DWORD attributes = GetFileAttributesW(statePath.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            LOG("WARN: could not inspect install state (err=%lu)", error);
        }
        return false;
    }

    install_state::Record record;
    std::wstring error;
    if (!install_state::Load(&record, statePath, &error)) {
        LOG("WARN: could not load install state: %ls", error.c_str());
        return false;
    }
    return record.state == install_state::State::PendingReboot;
}

bool DictionaryVersionMatchesCurrentBuild() {
    const std::string expected = pinyin_paths::Utf8FromWide(
        PinyinDictionaryVersionStamp(PINYINIME_VERSION));
    std::string stored;
    DWORD error = ERROR_SUCCESS;
    if (!ReadSmallUtf8File(pinyin_paths::GetPinyinDictVersionPathW(), &stored, &error)) {
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            LOG("dict version marker NOT FOUND; rebuild required");
        } else {
            LOG("WARN: could not read dict version marker (err=%lu); rebuild required", error);
        }
        return false;
    }
    if (stored != expected) {
        LOG("dict version marker mismatch: found='%s', expected='%s'; rebuild required",
            stored.c_str(), expected.c_str());
        return false;
    }
    LOG("dict version marker matches %s", expected.c_str());
    return true;
}

bool WriteDictionaryVersionMarker() {
    const std::wstring path = pinyin_paths::GetPinyinDictVersionPathW();
    const std::string value = pinyin_paths::Utf8FromWide(
        PinyinDictionaryVersionStamp(PINYINIME_VERSION));
    const std::wstring temporary = path + L".tmp-" +
        std::to_wstring(GetCurrentProcessId());
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        LOG("WARN: could not create dict version temp file (err=%lu)", GetLastError());
        return false;
    }

    DWORD written = 0;
    BOOL writeOk = WriteFile(file, value.data(), static_cast<DWORD>(value.size()),
                             &written, nullptr);
    DWORD writeError = writeOk && written == value.size() ? ERROR_SUCCESS : GetLastError();
    if (writeOk && written == value.size() && !FlushFileBuffers(file)) {
        writeOk = FALSE;
        writeError = GetLastError();
    }
    CloseHandle(file);
    if (!writeOk || written != value.size()) {
        DeleteFileW(temporary.c_str());
        LOG("WARN: could not write dict version marker (err=%lu)", writeError);
        return false;
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD moveError = GetLastError();
        DeleteFileW(temporary.c_str());
        LOG("WARN: could not publish dict version marker (err=%lu)", moveError);
        return false;
    }
    LOG("OK: dict version marker updated to %s", value.c_str());
    return true;
}

void VerifyPendingInstallAfterServiceReady(bool dictionaryVersionVerified) {
    const std::wstring statePath = install_state::DefaultPath();
    const DWORD attributes = GetFileAttributesW(statePath.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            LOG("WARN: could not inspect install state (err=%lu)", error);
        }
        return;
    }

    install_state::Record record;
    std::wstring error;
    if (!install_state::Load(&record, statePath, &error)) {
        LOG("WARN: could not load install state: %ls", error.c_str());
        return;
    }

    if (record.state == install_state::State::RepairRequired) {
        LOG("WARN: install state requires repair: %s",
            record.detail.empty() ? "(no detail)" : record.detail.c_str());
        return;
    }
    if (record.state != install_state::State::PendingReboot) return;

    if (record.pending_files.empty()) {
        LOG("WARN: PendingReboot install state contains no pending files; leaving state unchanged");
        return;
    }

    if (!dictionaryVersionVerified) {
        LOG("WARN: dictionary version is not verified; leaving PendingReboot state unchanged");
        return;
    }

    if (!install_state::VerifyFiles(record, &error)) {
        LOG("NOTE: pending install files are not verified yet; waiting for reboot: %ls",
            error.c_str());
        return;
    }

    record.state = install_state::State::RebootCompleted;
    record.detail = pinyin_paths::Utf8FromWide(
        L"待替换文件、词库版本与正在运行的服务均已验证");
    if (!install_state::Save(record, statePath, &error)) {
        LOG("WARN: could not record RebootCompleted install state: %ls", error.c_str());
        return;
    }
    if (!install_state::Remove(statePath, &error)) {
        LOG("WARN: post-reboot install verification passed, but state cleanup failed; "
            "RebootCompleted retained: %ls", error.c_str());
        return;
    }

    LOG("OK: post-reboot install verification passed for %zu pending files; "
        "dictionary version verified; RebootCompleted recorded and state cleared",
        record.pending_files.size());
}

struct IpcCreationResult {
    unique_handle   handle;
    IpcNamespace    usedNamespace;
};

IpcCreationResult createEventWithFallback(
    SandboxSecurityAttributes& sd, BOOL manualReset, BOOL initialState,
    const wchar_t* globalName, const wchar_t* fallbackName)
{
    IpcCreationResult result;
    result.handle.reset(CreateEventW(&sd, manualReset, initialState, globalName));
    if (result.handle.valid() && GetLastError() == ERROR_ALREADY_EXISTS) {
        result.usedNamespace = IpcNamespace::Global;
        return result;
    }
    if (result.handle.valid()) {
        result.usedNamespace = IpcNamespace::Global;
        return result;
    }
    DWORD err = GetLastError();
    if (isGlobalNamespaceError(err)) {
        result.handle.reset(CreateEventW(&sd, manualReset, initialState, fallbackName));
        result.usedNamespace = IpcNamespace::Local;
    } else {
        result.handle.reset(CreateEventW(&sd, manualReset, initialState, fallbackName));
        result.usedNamespace = IpcNamespace::Local;
    }
    return result;
}

IpcCreationResult createMappingWithFallback(
    SandboxSecurityAttributes& sd, DWORD flProtect, DWORD maxSize,
    const wchar_t* globalName, const wchar_t* fallbackName)
{
    IpcCreationResult result;
    result.handle.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &sd, flProtect, 0, maxSize, globalName));
    if (result.handle.valid()) { result.usedNamespace = IpcNamespace::Global; return result; }
    DWORD err = GetLastError();
    result.handle.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &sd, flProtect, 0, maxSize, fallbackName));
    result.usedNamespace = IpcNamespace::Local;
    return result;
}

} // anonymous namespace

// ═══════════════════════════════════════════════════════════════════════════
//  Dictionary service class
// ═══════════════════════════════════════════════════════════════════════════

class DictService {
public:
    DictService() = default;
    ~DictService() { shutdown(); }

    bool initialize(const wchar_t* dictBinPath) {
        LOG("=== initialize: dictPath='%ls' ===", dictBinPath);

        if (!loadDictionary(dictBinPath)) {
            LOG("FAIL: loadDictionary");
            return false;
        }
        LOG("OK: Dictionary loaded (%zu states, %zu entries)",
            m_dictReader.stateCount(), m_dictReader.entryCount());
        m_dataDir = dictBinPath;
        const size_t slash = m_dataDir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) m_dataDir.resize(slash + 1);
        else m_dataDir.clear();
        loadOptionalDictionarys();

        // Load hot word cache (e.g. dict_hotwords.bin)
        {
            char hotPath[MAX_PATH];
            WideCharToMultiByte(CP_UTF8, 0, dictBinPath, -1, hotPath, MAX_PATH, nullptr, nullptr);
            char* dot = strrchr(hotPath, '.');
            if (dot) *dot = '\0';
            strcat_s(hotPath, "_hotwords.bin");
            if (m_hotCache.load(hotPath)) {
                LOG("OK: Hot cache loaded (%zu entries)", m_hotCache.count());
            } else {
                LOG("NOTE: Hot cache not found (%s) — partial pinyin still works via dict.bin", hotPath);
            }
        }

        if (!createIpcChannel()) {
            LOG("FAIL: createIpcChannel");
            return false;
        }
        LOG("OK: IPC channel created (namespace=%s)",
            m_ipcNamespace == IpcNamespace::Global ? "Global" : "Local");

        // Step 3: Create the stop event
        {
            SandboxSecurityAttributes sd;
            m_hEvtStop.reset(CreateEventW(&sd, TRUE, FALSE, PinyinIME_SERVICE_STOP_EVENT));
            if (m_hEvtStop.valid()) {
                ResetEvent(m_hEvtStop.get());
                LOG("OK: Stop event created");
            } else {
                LOG("WARN: Could not create stop event (err=%lu)", GetLastError());
            }
        }

        // Step 4: Signal readiness
        {
            SandboxSecurityAttributes sd;
            const wchar_t* readyName = (m_ipcNamespace == IpcNamespace::Global)
                ? L"Global\\PinyinIME_ServiceReady"
                : L"Local\\PinyinIME_ServiceReady";
            m_hServiceReady.reset(CreateEventW(&sd, TRUE, FALSE, readyName));
            if (m_hServiceReady.valid()) {
                SetEvent(m_hServiceReady.get());
                LOG("OK: ServiceReady event signaled (%ls)", readyName);
            } else {
                LOG("WARN: Could not create ServiceReady event (err=%lu)", GetLastError());
            }
        }

        m_running.store(true);
        LOG("=== initialize: SUCCESS ===");
        return true;
    }

    void run() {
        LOG("=== IPC loop starting ===");
        HANDLE waitHandles[2] = { m_hEvtQuery.get(), m_hEvtStop.get() };
        uint64_t queryCount = 0;

        while (m_running.load()) {
            DWORD waitResult = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);

            if (waitResult == WAIT_OBJECT_0) {
                queryCount++;
                processQuery(queryCount);
            } else if (waitResult == WAIT_OBJECT_0 + 1) {
                LOG("Stop event signaled, shutting down (processed %llu queries)", queryCount);
                m_running.store(false);
                break;
            } else {
                LOG("WaitForMultipleObjects failed (err=%lu), exiting", GetLastError());
                break;
            }
        }
        LOG("=== IPC loop ended ===");
    }

    void shutdown() {
        m_running.store(false);
        if (m_hEvtQuery.valid()) SetEvent(m_hEvtQuery.get());
        m_dictView.reset();
        m_dictMapping.reset();
        for (auto& mixedView : m_schemeMixedView) mixedView.reset();
        for (auto& mixedMapping : m_schemeMixedMapping) mixedMapping.reset();
        m_fullMixedView.reset();
        m_fullMixedMapping.reset();
        m_enView.reset();
        m_enMapping.reset();
        m_ipcView.reset();
        m_ipcMapping.reset();
        m_hEvtQuery.reset();
        m_hEvtReply.reset();
        m_hEvtStop.reset();
        m_hIpcMutex.reset();
        m_hServiceReady.reset();
    }

    void signalStop() {
        m_running.store(false);
        if (m_hEvtStop.valid()) SetEvent(m_hEvtStop.get());
    }

    // ── Direct test: query dict.bin without IPC ─────────────────────────
    void testLookup(const std::string& key) {
        LOG("=== TEST: lookup '%s' ===", key.c_str());
        if (!m_dictReader.isReady()) {
            LOG("  dictReader NOT ready");
            return;
        }
        uint32_t count = 0;
        const DictFileEntry* entries = m_dictReader.find(key, count);
        LOG("  exact find: returned %p, count=%u", (void*)entries, count);
        if (entries && count > 0) {
            uint32_t show = count < 5 ? count : 5;
            LOG("  showing first %u entries", show);
            for (uint32_t i = 0; i < show; ++i) {
                LOG("  [%u] word_offset=%u freq=%d", i, entries[i].word_offset, entries[i].frequency);
                const char* w = m_dictReader.getWord(entries[i].word_offset);
                LOG("  [%u] word='%s'", i, w ? w : "(null)");
            }
        }

        LOG("  starting prefix search...");
        std::unordered_map<std::string, int> prefixResults;
        int maxDepth = (key.size() == 1) ? 6 : (key.size() == 2 ? 5 : 0);
        m_dictReader.prefixSearch(key, prefixResults, 3, maxDepth);
        LOG("  prefix search: %zu results (maxDepth=%d)", prefixResults.size(), maxDepth);
    }

private:
    bool loadDictionary(const wchar_t* path) {
        unique_handle hFile(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!hFile.valid()) {
            LOG("  FAIL: Cannot open file (err=%lu)", GetLastError());
            return false;
        }
        LOG("  File opened OK");

        DictFileHeader diskHeader;
        DWORD bytesRead = 0;
        if (!ReadFile(hFile.get(), &diskHeader, sizeof(diskHeader), &bytesRead, nullptr)
            || bytesRead != sizeof(diskHeader)) {
            LOG("  FAIL: Read header (bytes=%lu, err=%lu)", bytesRead, GetLastError());
            return false;
        }
        if (diskHeader.magic != DICT_BIN_MAGIC) {
            LOG("  FAIL: Bad magic 0x%08X (expected 0x%08X)", diskHeader.magic, DICT_BIN_MAGIC);
            return false;
        }
        LOG("  Header OK: v%u, %u states, %u entries, total=%u bytes",
            diskHeader.version, diskHeader.state_count, diskHeader.entry_count, diskHeader.total_file_size);

        unique_handle hMapping(CreateFileMappingW(hFile.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
        if (!hMapping.valid()) {
            LOG("  FAIL: CreateFileMapping (err=%lu)", GetLastError());
            return false;
        }

        void* view = MapViewOfFile(hMapping.get(), FILE_MAP_READ, 0, 0, 0);
        if (!view) {
            LOG("  FAIL: MapViewOfFile (err=%lu)", GetLastError());
            return false;
        }
        LOG("  Mapped at %p", view);

        if (!m_dictReader.attach(view)) {
            UnmapViewOfFile(view);
            LOG("  FAIL: BinaryDictReader::attach");
            return false;
        }
        m_dictView.reset(view);
        m_dictMapping.reset(hMapping.release());
        LOG("  Dict ready: root_base=%u state_count=%zu entry_count=%zu",
            diskHeader.root_base, m_dictReader.stateCount(), m_dictReader.entryCount());
        return true;
    }

    bool createIpcChannel() {
        SandboxSecurityAttributes sd;
        LOG("  SDDL DACL: %s", sd.hasDacl() ? "OK" : "NULL (sandbox may not work)");

        for (int attempt = 0; attempt < 2; ++attempt) {
            IpcNamespace ns = (attempt == 0) ? IpcNamespace::Global : IpcNamespace::Local;
            const wchar_t* evtQueryName = (ns == IpcNamespace::Global) ? PinyinIME_IPC_EVT_QUERY  : PinyinIME_IPC_EVT_QUERY_FALLBACK;
            const wchar_t* evtReplyName = (ns == IpcNamespace::Global) ? PinyinIME_IPC_EVT_REPLY  : PinyinIME_IPC_EVT_REPLY_FALLBACK;
            const wchar_t* mappingName  = (ns == IpcNamespace::Global) ? PinyinIME_IPC_MAPPING    : PinyinIME_IPC_MAPPING_FALLBACK;
            const char* nsName = (ns == IpcNamespace::Global) ? "Global" : "Local";

            LOG("  Attempt %d: %s\\ namespace", attempt + 1, nsName);

            unique_handle hQuery(CreateEventW(&sd, FALSE, FALSE, evtQueryName));
            if (!hQuery.valid()) {
                DWORD err = GetLastError();
                LOG("    EvtQuery FAIL (err=%lu)", err);
                if (attempt == 0 && isGlobalNamespaceError(err)) {
                    LOG("    Global\\ namespace unavailable (missing SeCreateGlobalPrivilege), falling back to Local\\");
                    continue;
                }
                return false;
            }
            LOG("    EvtQuery OK (isNew=%d)", GetLastError() != ERROR_ALREADY_EXISTS);

            unique_handle hReply(CreateEventW(&sd, FALSE, FALSE, evtReplyName));
            if (!hReply.valid()) {
                LOG("    EvtReply FAIL (err=%lu)", GetLastError());
                return false;
            }
            LOG("    EvtReply OK");

            unique_handle hMapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &sd, PAGE_READWRITE, 0, IPC_MAPPING_SIZE, mappingName));
            if (!hMapping.valid()) {
                DWORD err = GetLastError();
                LOG("    Mapping FAIL (err=%lu)", err);
                if (attempt == 0 && isGlobalNamespaceError(err)) continue;
                return false;
            }
            bool isCreator = (GetLastError() != ERROR_ALREADY_EXISTS);
            LOG("    Mapping OK (isCreator=%d)", isCreator);

            void* view = MapViewOfFile(hMapping.get(), FILE_MAP_ALL_ACCESS, 0, 0, 0);
            if (!view) {
                LOG("    MapViewOfFile FAIL (err=%lu)", GetLastError());
                return false;
            }
            LOG("    Mapped IPC at %p", view);

            if (isCreator) memset(view, 0, IPC_MAPPING_SIZE);
            IpcHeader* hdr = ipcHeader(view);
            hdr->query_id = 0;
            hdr->status = IPC_STATUS_IDLE;

            // Create IPC mutex (prevents concurrent multi-DLL query corruption)
            const wchar_t* mutexName = (ns == IpcNamespace::Global)
                ? PinyinIME_IPC_MUTEX : L"Local\\PinyinIME_IpcMutex";
            unique_handle hMutex(CreateMutexW(&sd, FALSE, mutexName));
            LOG("    IpcMutex %s", hMutex.valid() ? "OK" : "FAIL (best-effort)");

            m_ipcView.reset(view);
            m_ipcMapping.reset(hMapping.release());
            m_hEvtQuery.reset(hQuery.release());
            m_hEvtReply.reset(hReply.release());
            m_hIpcMutex.reset(hMutex.release());
            m_ipcNamespace = ns;
            return true;
        }
        return false;
    }

    void processQuery(uint64_t queryId) {
        if (!m_ipcView) return;
        void* base = m_ipcView.get();
        IpcHeader* hdr = ipcHeader(base);

        uint32_t status = InterlockedCompareExchange(
            reinterpret_cast<volatile LONG*>(&hdr->status),
            IPC_STATUS_IDLE, IPC_STATUS_QUERY_PENDING);

        if (status != IPC_STATUS_QUERY_PENDING) {
            LOG("Q#%llu: spurious wakeup (status=%u)", queryId, status);
            return;
        }

        uint32_t inputLen = hdr->input_len;
        if (inputLen == 0 || inputLen > IPC_MAX_INPUT_LEN) {
            hdr->error_code = IPC_ERROR_QUERY_TOO_LONG;
            hdr->status = IPC_STATUS_ERROR;
            hdr->output_count = 0;
            SetEvent(m_hEvtReply.get());
            LOG("Q#%llu: invalid input_len=%u", queryId, inputLen);
            return;
        }

        char* input = ipcInputBuf(base);
        input[IPC_MAX_INPUT_LEN - 1] = '\0';
        std::string query(input, strnlen(input, inputLen));
        std::string rawSchemeKey;
        const bool mixedEnabled = (hdr->reserved[1] & IPC_QUERY_FLAG_MIXED_CN_EN) != 0;
        const uint32_t queryScheme = hdr->reserved[2];
        if (mixedEnabled) {
            const size_t canonicalLen = strnlen(input, inputLen);
            if (canonicalLen + 1 < inputLen) {
                rawSchemeKey.assign(input + canonicalLen + 1,
                                    strnlen(input + canonicalLen + 1,
                                            inputLen - canonicalLen - 1));
            }
        }

        if (!m_dictReader.isReady()) {
            hdr->error_code = IPC_ERROR_DICT_NOT_READY;
            hdr->status = IPC_STATUS_ERROR;
            hdr->output_count = 0;
            SetEvent(m_hEvtReply.get());
            LOG("Q#%llu: dict not ready", queryId);
            return;
        }

        const IpcQueryMode queryMode =
            static_cast<IpcQueryMode>(hdr->reserved[0]);
        std::vector<std::pair<std::string, int>> sorted;

        if (queryMode == IPC_QUERY_MODE_COMPOSE) {
            // Dictionary-driven sentence composition. Hot-cache entries are
            // lookup-only and are intentionally not mixed into this path.
            sorted = m_dictReader.compose(query, IPC_MAX_CANDIDATES);
        } else if (queryMode == IPC_QUERY_MODE_EXACT) {
            // Exact key lookup only. Lattice decoding must not treat prefix
            // completions as words that consume the current syllable span.
            uint32_t exactCount = 0;
            const DictFileEntry* exact = m_dictReader.find(query, exactCount);
            if (exact && exactCount > 0) {
                std::unordered_map<std::string, int> exactMap;
                for (uint32_t i = 0; i < exactCount; ++i) {
                    const char* word = m_dictReader.getWord(exact[i].word_offset);
                    if (!word || word[0] == '\0') continue;
                    auto& frequency = exactMap[std::string(word)];
                    frequency = (std::max)(frequency, exact[i].frequency);
                }
                sorted.assign(exactMap.begin(), exactMap.end());
                std::sort(sorted.begin(), sorted.end(),
                    [](const auto& left, const auto& right) {
                        return left.second > right.second;
                    });
            }
        } else {
            // Combined exact + prefix lookup (shared logic in BinaryDictReader::query)
            std::unordered_map<std::string, int> exactMap;
            uint32_t exactCount = 0;
            const DictFileEntry* exact = m_dictReader.find(query, exactCount);
            if (exact) {
                for (uint32_t i = 0; i < exactCount; ++i) {
                    const char* word = m_dictReader.getWord(exact[i].word_offset);
                    if (!word || !word[0]) continue;
                    auto& frequency = exactMap[word];
                    frequency = (std::max)(frequency, exact[i].frequency);
                }
            }
            std::vector<std::pair<std::string, int>> ordinaryExact(exactMap.begin(), exactMap.end());
            std::stable_sort(ordinaryExact.begin(), ordinaryExact.end(),
                [](const auto& a, const auto& b) { return a.second > b.second; });
            std::unordered_set<std::string> exactWords;
            for (const auto& item : ordinaryExact) exactWords.insert(item.first);
            std::unordered_map<std::string, int> prefixMap;
            m_dictReader.prefixSearch(query, prefixMap, 4, 0);
            std::vector<std::pair<std::string, int>> ordinaryPrefix;
            for (const auto& item : prefixMap) {
                if (!exactWords.count(item.first)) ordinaryPrefix.push_back(item);
            }
            std::stable_sort(ordinaryPrefix.begin(), ordinaryPrefix.end(),
                [](const auto& a, const auto& b) { return a.second > b.second; });

            // Augment with hot cache (fast prefix-matched multi-char words)
            if (m_hotCache.isLoaded()) {
                auto hotResults = m_hotCache.query(query, 32);
                // Merge: add hot words not already in sorted, with frequencies
                // from the hot cache. Hot cache entries are sorted by freq desc.
                std::unordered_set<std::string> seen;
                for (auto& s : ordinaryExact) seen.insert(s.first);
                for (auto& s : ordinaryPrefix) seen.insert(s.first);
                for (auto& h : hotResults) {
                    if (seen.insert(h.first).second) {
                        ordinaryPrefix.push_back(h);
                    }
                }
            }
            if (mixedEnabled) {
                std::unordered_set<std::string> seen;
                for (const auto& item : ordinaryExact) seen.insert(item.first);
                for (const auto& item : ordinaryPrefix) seen.insert(item.first);
                MixedCandidates mixed = collectMixedCandidates(query, rawSchemeKey, queryScheme, seen);
                sorted = std::move(ordinaryExact);
                sorted.insert(sorted.end(), mixed.exact.begin(), mixed.exact.end());
                sorted.insert(sorted.end(), ordinaryPrefix.begin(), ordinaryPrefix.end());
                sorted.insert(sorted.end(), mixed.prefix.begin(), mixed.prefix.end());
            } else {
                sorted = std::move(ordinaryExact);
                sorted.insert(sorted.end(), ordinaryPrefix.begin(), ordinaryPrefix.end());
            }
        }

        if (mixedEnabled && queryMode == IPC_QUERY_MODE_EXACT) {
            std::unordered_set<std::string> seen;
            for (const auto& item : sorted) seen.insert(item.first);
            MixedCandidates mixed = collectMixedCandidates(query, rawSchemeKey, queryScheme, seen);
            sorted.insert(sorted.end(), mixed.exact.begin(), mixed.exact.end());
        }

        // Write to output buffer
        IpcCandidate* candidates = ipcOutputBuf(base);
        char* strArea = ipcStringArea(base);
        uint32_t totalFound = static_cast<uint32_t>(sorted.size());
        uint32_t outCount = (std::min)(totalFound, IPC_MAX_CANDIDATES);
        uint32_t strOffset = 0;
        for (uint32_t i = 0; i < outCount; ++i) {
            const std::string& word = sorted[i].first;
            uint32_t needed = static_cast<uint32_t>(word.size()) + 1;
            if (strOffset + needed > IPC_STRING_AREA_SIZE) { outCount = i; break; }
            memcpy(strArea + strOffset, word.c_str(), needed);
            candidates[i].word_offset = IPC_STRING_AREA_OFFSET + strOffset;
            candidates[i].frequency = sorted[i].second;
            strOffset += needed;
        }

        hdr->output_count = outCount;
        hdr->output_total = totalFound;
        hdr->error_code = IPC_ERROR_NONE;
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status), IPC_STATUS_REPLY_READY);
        SetEvent(m_hEvtReply.get());

        // Log query summary
        if (outCount > 0 || queryId <= 3 || queryId % 100 == 0) {
            LOG("Q#%llu: '%s' mode=%u -> total=%u sent=%u/%u",
                queryId, query.c_str(), static_cast<uint32_t>(queryMode),
                totalFound, outCount, totalFound);
            if (outCount > 0) {
                LOG("  top: '%s' (freq=%d)", sorted[0].first.c_str(), sorted[0].second);
            }
        }
    }

    bool attachDictionary(const std::wstring& path, unique_handle& mapping,
                          scoped_unmap& view, BinaryDictReader& reader,
                          const char* label) {
        unique_handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!file.valid()) return false;
        unique_handle newMapping(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
        if (!newMapping.valid()) return false;
        void* newView = MapViewOfFile(newMapping.get(), FILE_MAP_READ, 0, 0, 0);
        if (!newView) return false;
        if (!reader.attach(newView)) {
            UnmapViewOfFile(newView);
            return false;
        }
        view.reset(newView);
        mapping.reset(newMapping.release());
        LOG("OK: %s loaded (%zu states, %zu entries)", label,
            reader.stateCount(), reader.entryCount());
        return true;
    }

    void loadOptionalDictionarys() {
        if (m_dataDir.empty()) return;
        attachDictionary(pinyin_paths::JoinPath(m_dataDir, L"en_dict.bin"),
                         m_enMapping, m_enView, m_enDict, "en_dict.bin");
        attachDictionary(pinyin_paths::JoinPath(m_dataDir, L"cn_en.bin"),
                         m_fullMixedMapping, m_fullMixedView, m_fullMixedDict, "cn_en.bin");
        const wchar_t* names[kDoublePinyinSchemeCount] = {
            L"cn_en_double_pinyin.bin", L"cn_en_flypy.bin", L"cn_en_mspy.bin",
            L"cn_en_sogou.bin", L"cn_en_abc.bin", L"cn_en_jiajia.bin",
            L"cn_en_ziguang.bin"
        };
        for (size_t i = 0; i < kDoublePinyinSchemeCount; ++i) {
            attachDictionary(pinyin_paths::JoinPath(m_dataDir, names[i]),
                             m_schemeMixedMapping[i], m_schemeMixedView[i],
                             m_schemeMixedDict[i], "double-pinyin mixed");
        }
    }

    struct MixedCandidates {
        std::vector<std::pair<std::string, int>> exact;
        std::vector<std::pair<std::string, int>> prefix;
    };

    MixedCandidates collectMixedCandidates(const std::string& canonical,
                                           const std::string& rawKey,
                                           uint32_t scheme,
                                           const std::unordered_set<std::string>& excluded) {
        MixedCandidates result;
        std::unordered_set<std::string> seen;
        for (const auto& item : excluded) seen.insert(item);

        auto appendExactPrefix = [&](BinaryDictReader& reader, const std::string& key,
                                     int exactTier, bool allowPrefix) {
            if (!reader.isReady() || key.empty()) return;
            uint32_t exactCount = 0;
            const DictFileEntry* exact = reader.find(key, exactCount);
            std::unordered_set<std::string> exactWords;
            if (exact) {
                for (uint32_t i = 0; i < exactCount; ++i) {
                    const char* word = reader.getWord(exact[i].word_offset);
                    if (word && word[0]) exactWords.insert(word);
                }
            }
            auto values = allowPrefix ? reader.queryMixed(key, 8, 24)
                                      : reader.queryExact(key, 8);
            for (const auto& item : values) {
                if (!seen.insert(item.first).second) continue;
                const bool exactMatch = exactWords.count(item.first) != 0;
                int score = exactMatch ? exactTier : 0;
                if (item.second > 0) score += (std::min)(item.second, 1000);
                auto& target = exactMatch ? result.exact : result.prefix;
                target.push_back({item.first, score});
            }
        };

        appendExactPrefix(m_enDict, canonical.empty() ? rawKey : canonical, 100000, false);
        BinaryDictReader* mixedReader = nullptr;
        if (scheme == IPC_SCHEME_FULL_PINYIN) mixedReader = &m_fullMixedDict;
        else if (scheme < kDoublePinyinSchemeCount) mixedReader = &m_schemeMixedDict[scheme];
        if (mixedReader) {
            appendExactPrefix(*mixedReader,
                              scheme == IPC_SCHEME_FULL_PINYIN ? canonical : rawKey,
                              90000, true);
        }
        return result;
    }

    // ── Members ─────────────────────────────────────────────────────────
    unique_handle    m_dictMapping;
    scoped_unmap     m_dictView;
    BinaryDictReader m_dictReader;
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
    HotWordCache     m_hotCache;      // Top-N frequent multi-char words
    unique_handle    m_ipcMapping;
    scoped_unmap     m_ipcView;
    unique_handle    m_hEvtQuery;
    unique_handle    m_hEvtReply;
    unique_handle    m_hEvtStop;
    unique_handle    m_hIpcMutex;     // Cross-process mutex (prevents query corruption)
    unique_handle    m_hServiceReady;
    std::atomic<bool> m_running{false};
    IpcNamespace     m_ipcNamespace = IpcNamespace::Global;
};

// ═══════════════════════════════════════════════════════════════════════════
//  Console control handler
// ═══════════════════════════════════════════════════════════════════════════

static DictService* g_pService = nullptr;

static BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType) {
    if (g_pService) {
        LOG("Shutdown signal received (ctrlType=%lu)", ctrlType);
        g_pService->signalStop();
    }
    return TRUE;
}

// Helper to get file size
static LONGLONG GetFileSizeEx_impl(const wchar_t* path) {
    WIN32_FILE_ATTRIBUTE_DATA attr;
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &attr)) {
        LARGE_INTEGER sz;
        sz.LowPart = attr.nFileSizeLow;
        sz.HighPart = attr.nFileSizeHigh;
        return sz.QuadPart;
    }
    return -1;
}

// ═══════════════════════════════════════════════════════════════════════════
//  wmain — Service entry point
// ═══════════════════════════════════════════════════════════════════════════

int wmain(int argc, wchar_t* argv[])
{
    LOG("========================================");
    LOG("PinyinIMEDictService starting (pid=%lu)", GetCurrentProcessId());
    LOG("========================================");

    // ── Determine paths ─────────────────────────────────────────────────
    // Application binaries and dictionary sources stay under Program Files.
    // All generated/runtime data is machine-wide under ProgramData.
    std::wstring dir = pinyin_paths::ModuleDirectoryW();
    pinyin_paths::EnsurePinyinDataDirectoriesW();
    std::wstring dictPath = pinyin_paths::GetPinyinDictPathW();

    LOG("exe dir: %ls", dir.c_str());
    LOG("dict path: %ls", dictPath.c_str());

    // ── Check command line ──────────────────────────────────────────────
    bool runTest = false;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--dict") == 0 && i + 1 < argc) {
            dictPath = argv[++i];
        } else if (wcscmp(argv[i], L"--test") == 0) {
            runTest = true;
        }
    }

    // ── Auto-compile dict.bin / hotword cache if missing or stale ────────
    std::wstring hotwordsPath = dictPath;
    const size_t dictSlash = hotwordsPath.find_last_of(L"\\/");
    const size_t dictDot = hotwordsPath.rfind(L'.');
    if (dictDot != std::wstring::npos &&
        (dictSlash == std::wstring::npos || dictDot > dictSlash)) {
        hotwordsPath.resize(dictDot);
    }
    hotwordsPath += L"_hotwords.bin";

    const bool dictMissing = GetFileAttributesW(dictPath.c_str()) == INVALID_FILE_ATTRIBUTES;
    const bool hotwordsMissing = GetFileAttributesW(hotwordsPath.c_str()) == INVALID_FILE_ATTRIBUTES;
    const bool versionMatches = DictionaryVersionMatchesCurrentBuild();
    const bool pendingReboot = HasPendingRebootInstallState();
    const wchar_t* optionalNames[] = {
        L"en_dict.bin", L"cn_en.bin", L"cn_en_double_pinyin.bin", L"cn_en_flypy.bin",
        L"cn_en_mspy.bin", L"cn_en_sogou.bin", L"cn_en_abc.bin", L"cn_en_jiajia.bin",
        L"cn_en_ziguang.bin"
    };
    bool optionalMissing = false;
    const std::wstring dataDir = pinyin_paths::GetPinyinDataDirectoryW();
    for (const wchar_t* name : optionalNames) {
        if (GetFileAttributesW(pinyin_paths::JoinPath(dataDir, name).c_str()) == INVALID_FILE_ATTRIBUTES) {
            optionalMissing = true;
            break;
        }
    }
    const bool rebuildRequired = dictMissing || hotwordsMissing || optionalMissing || !versionMatches || pendingReboot;
    bool dictionaryVersionVerified = !rebuildRequired;

    if (pendingReboot) {
        LOG("PendingReboot install state found; forcing dictionary rebuild once");
    }
    if (rebuildRequired) {
        if (dictMissing) {
            LOG("dict.bin NOT FOUND, attempting auto-compile...");
        } else if (hotwordsMissing) {
            LOG("dict_hotwords.bin NOT FOUND, rebuilding dictionary and hotword cache...");
        } else if (optionalMissing) {
            LOG("Optional English/mixed dictionaries missing, rebuilding all dictionaries...");
        } else if (!versionMatches) {
            LOG("Dictionary version marker does not match %ls, rebuilding...", PINYINIME_VERSION);
        }
        std::wstring compilerPath = dir + L"dict_compiler.exe";
        std::wstring cnDictsPath  = dir + L"cn_dicts";

        if (GetFileAttributesW(compilerPath.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(cnDictsPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            std::wstring cmdLine = L"\"" + compilerPath + L"\" \"" + cnDictsPath +
                L"\" \"" + dictPath + L"\" --max-chars " +
                std::to_wstring(kPinyinDictionaryMaxChars) + L" --hotwords " +
                std::to_wstring(kPinyinDictionaryHotwords);
            LOG("Running: %ls", cmdLine.c_str());

            STARTUPINFOW si = {}; si.cb = sizeof(si);
            si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi = {};
            std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
            cmdBuf.push_back(L'\0');

            if (CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr,
                               FALSE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
                CloseHandle(pi.hThread);
                LOG("Waiting for dict_compiler (up to 120s)...");
                const DWORD waitResult = WaitForSingleObject(pi.hProcess, 120000);
                DWORD exitCode = 1;
                if (waitResult == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &exitCode);
                CloseHandle(pi.hProcess);

                const bool dictReady =
                    GetFileAttributesW(dictPath.c_str()) != INVALID_FILE_ATTRIBUTES;
                const bool hotwordsReady =
                    GetFileAttributesW(hotwordsPath.c_str()) != INVALID_FILE_ATTRIBUTES;
                const bool compileSucceeded =
                    waitResult == WAIT_OBJECT_0 && exitCode == 0 && dictReady && hotwordsReady;
                if (compileSucceeded) {
                    LOG("dict.bin compiled successfully");
                    LOG("dict_hotwords.bin compiled successfully");
                    const std::wstring dataDir = pinyin_paths::GetPinyinDataDirectoryW();
                    const std::wstring enDir = dir + L"en_dicts";
                    const std::wstring optionalCommands[] = {
                        L"\"" + compilerPath + L"\" \"" + enDir + L"\" \"" +
                            pinyin_paths::JoinPath(dataDir, L"en_dict.bin") +
                            L"\" --schema en --outdir \"" + dataDir + L"\"",
                        L"\"" + compilerPath + L"\" \"" + enDir + L"\" \"" +
                            pinyin_paths::JoinPath(dataDir, L"cn_en.bin") +
                            L"\" --schema mixed-csv --outdir \"" + dataDir + L"\"",
                        L"\"" + compilerPath + L"\" \"" + enDir + L"\" \"" +
                            pinyin_paths::JoinPath(dataDir, L"cn_en.bin") +
                            L"\" --schema mixed --outdir \"" + dataDir + L"\""
                    };
                    bool optionalCompileSucceeded = true;
                    for (const auto& optionalCommand : optionalCommands) {
                        STARTUPINFOW oi = {}; oi.cb = sizeof(oi);
                        oi.dwFlags = STARTF_USESHOWWINDOW; oi.wShowWindow = SW_HIDE;
                        PROCESS_INFORMATION op = {};
                        std::vector<wchar_t> ob(optionalCommand.begin(), optionalCommand.end());
                        ob.push_back(L'\0');
                        if (CreateProcessW(nullptr, ob.data(), nullptr, nullptr, FALSE,
                                           CREATE_NO_WINDOW, nullptr, dir.c_str(), &oi, &op)) {
                            CloseHandle(op.hThread);
                            const DWORD optionalWait = WaitForSingleObject(op.hProcess, 120000);
                            DWORD optionalExit = 1;
                            if (optionalWait == WAIT_OBJECT_0) GetExitCodeProcess(op.hProcess, &optionalExit);
                            if (optionalWait != WAIT_OBJECT_0 || optionalExit != 0) {
                                optionalCompileSucceeded = false;
                                LOG("Optional dictionary compile failed: %ls", optionalCommand.c_str());
                            }
                            CloseHandle(op.hProcess);
                        } else {
                            optionalCompileSucceeded = false;
                            LOG("Failed to launch optional dictionary compiler (err=%lu)", GetLastError());
                        }
                    }
                    dictionaryVersionVerified = optionalCompileSucceeded && WriteDictionaryVersionMarker();
                    if (!dictionaryVersionVerified) {
                        LOG("WARN: dictionary compile succeeded but version marker write failed; "
                            "pending install state will be retained");
                    }
                } else {
                    dictionaryVersionVerified = false;
                    if (waitResult != WAIT_OBJECT_0) {
                        LOG("dict_compiler did not exit within 120s");
                    } else if (exitCode != 0) {
                        LOG("dict_compiler failed with exit code %lu", exitCode);
                    } else if (!dictReady) {
                        LOG("dict.bin compilation FAILED");
                    } else if (!hotwordsReady) {
                        LOG("WARNING: dict_hotwords.bin was not generated");
                    }
                }
            } else {
                dictionaryVersionVerified = false;
                LOG("FAILED to launch dict_compiler (err=%lu)", GetLastError());
            }
        } else {
            dictionaryVersionVerified = false;
            LOG("dict_compiler.exe or cn_dicts not found — cannot compile");
        }
    } else {
        LOG("dict.bin found, size=%lld bytes",
            (long long)GetFileSizeEx_impl(dictPath.c_str()));
    }

    LOG("dictionary version verified: %s", dictionaryVersionVerified ? "yes" : "no");
    if (pendingReboot && !dictionaryVersionVerified) {
        // Do not expose a freshly-updated runtime group backed by an old or
        // incompatible dictionary. Leave install-state pending for retry/repair.
        LOG("FAIL: pending install requires a verified dictionary; service will not start");
        return 1;
    }
    // ── Single instance check ───────────────────────────────────────────
    unique_handle hSingleInstance(CreateMutexW(nullptr, TRUE, PinyinIME_DICT_SERVICE_MUTEX));
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        DWORD waitResult = WaitForSingleObject(hSingleInstance.get(), 0);
        if (waitResult == WAIT_ABANDONED) {
            LOG("Took over abandoned mutex (previous instance crashed)");
        } else if (waitResult == WAIT_OBJECT_0) {
            LOG("Acquired existing mutex");
        } else {
            LOG("Another instance is already running — exiting");
            return 0;
        }
    }
    if (!hSingleInstance.valid()) {
        LOG("Failed to create single-instance mutex");
        return 0;
    }

    // ── Start service ───────────────────────────────────────────────────
    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
    DictService service;
    g_pService = &service;

    if (!service.initialize(dictPath.c_str())) {
        LOG("=== INITIALIZATION FAILED ===");
        // Do not signal ServiceReady on failure.
        g_pService = nullptr;
        return 1;
    }

    VerifyPendingInstallAfterServiceReady(dictionaryVersionVerified);

    // ── If --test flag: run a few test lookups then exit ────────────────
    if (runTest) {
        LOG("=== RUNNING TEST LOOKUPS ===");
        service.testLookup("n");
        service.testLookup("ni");
        service.testLookup("nihao");
        service.testLookup("zhongguo");
        service.testLookup("beijing");
        service.testLookup("a");
        service.testLookup("sh");
        LOG("=== TEST COMPLETE ===");
        g_pService = nullptr;
        return 0;
    }

    // ── Run the IPC loop ────────────────────────────────────────────────
    LOG("Entering IPC loop (Ctrl+C to stop)...");
    service.run();

    g_pService = nullptr;
    SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
    LOG("=== Stopped ===");
    return 0;
}
