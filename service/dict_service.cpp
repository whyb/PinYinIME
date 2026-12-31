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
#include <mutex>
#include <utility>

#include "../shared/unique_handle.h"
#include "../shared/dict_binary.h"
#include "../shared/hot_dict.h"
#include "../shared/ipc_protocol.h"
#include "../shared/ime_ipc.h"
#include "../shared/install_state.h"
#include "pinyin_version.h"
#include "../shared/runtime_paths.h"
#include "../shared/dictionary_build.h"
#include "../shared/dictionary_manifest.h"
#include "../shared/professional_dictionary_store.h"
#include "../shared/double_pinyin.h"
#include "mixed_service.h"
#include "mixed_ipc.h"
#include "service_startup.h"
#include "service_log.h"

// ── Logging helper ──────────────────────────────────────────────────────
// Query-path logging is asynchronous and bounded. The logger rotates at a
// fixed size and never lets a failed disk prevent the service from answering
// IPC requests. Normal successful query summaries are sampled unless the
// diagnostic switch is enabled.
static std::atomic<bool> g_verboseQueryLogging{false};

inline bool ServiceLogVerboseQueries() {
    return g_verboseQueryLogging.load();
}

inline void ServiceLogSetVerboseQueries(bool enabled) {
    g_verboseQueryLogging.store(enabled);
}

inline pinyin_service::ServiceLogger& ServiceLogInstance() {
    static pinyin_service::ServiceLogger logger;
    static std::once_flag initOnce;
    std::call_once(initOnce, [&] {
        const std::wstring path = pinyin_paths::JoinPath(
            pinyin_paths::GetPinyinLogsDirectoryW(), L"service.log");
        (void)logger.Initialize(path);
    });
    return logger;
}

inline void ServiceLogShutdown() {
    try {
        ServiceLogInstance().Shutdown();
    } catch (...) {
    }
}

static bool IsCriticalServiceLog(const char* body) {
    if (!body) return false;
    return std::strncmp(body, "FAIL:", 5) == 0 ||
           std::strncmp(body, "FATAL:", 6) == 0;
}

static void ServiceLogV(bool forceCritical, const char* fmt, va_list args) {
    char body[4096] = {};
    vsnprintf_s(body, sizeof(body), _TRUNCATE, fmt, args);
    const bool critical = forceCritical || IsCriticalServiceLog(body);
    std::string line = "[svc] ";
    line += body;
    if (line.empty() || line.back() != '\n') line += "\n";
    OutputDebugStringA(line.c_str());
    try {
        ServiceLogInstance().Enqueue(std::move(line), critical);
    } catch (...) {
        // Logging must never affect dictionary queries.
    }
}

inline void ServiceLog(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ServiceLogV(false, fmt, args);
    va_end(args);
}

inline void ServiceLogCritical(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ServiceLogV(true, fmt, args);
    va_end(args);
}

#define LOG(...) ServiceLog(__VA_ARGS__)
#define LOG_CRITICAL(...) ServiceLogCritical(__VA_ARGS__)

namespace {

void SortPrefixCompletions(std::vector<std::pair<std::string, int>>& results) {
    std::sort(results.begin(), results.end(), DictPrefixCompletionLess);
}

bool RunDictionaryCompilerCommand(const std::wstring& commandLine,
                                  const std::wstring& workingDir,
                                  DWORD timeoutMs,
                                  const char* label) {
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> buffer(commandLine.begin(), commandLine.end());
    buffer.push_back(L'\0');
    if (!CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, workingDir.c_str(), &si, &pi)) {
        LOG("FAIL: cannot launch dictionary compiler (%s, err=%lu)",
            label, GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    const DWORD wait = WaitForSingleObject(pi.hProcess, timeoutMs);
    DWORD exitCode = 1;
    if (wait == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    } else if (wait == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 124);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    CloseHandle(pi.hProcess);
    if (wait != WAIT_OBJECT_0) {
        LOG("FAIL: dictionary compiler timeout (%s)", label);
        return false;
    }
    if (exitCode != 0) {
        LOG("FAIL: dictionary compiler exit=%lu (%s)", exitCode, label);
        return false;
    }
    return true;
}

bool RunPostRebootRegistration(const std::wstring& installDir) {
#ifdef PINYINIME_SERVICE_TESTING
    (void)installDir;
    LOG("TEST: skipping post-reboot registration");
    return true;
#else
    const std::wstring normalizedDir =
        pinyin_paths::TrimTrailingDirectorySeparators(installDir);
    const std::wstring maintenance =
        pinyin_paths::JoinPath(normalizedDir, L"PinyinIME.exe");
    if (GetFileAttributesW(maintenance.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LOG_CRITICAL("FAIL: post-reboot maintenance executable missing: %ls",
                     maintenance.c_str());
        return false;
    }
    const std::wstring commandLine =
        pinyin_paths::QuoteCommandLineArgument(maintenance) +
        L" --maintenance-register-files-machine --install-dir " +
        pinyin_paths::QuoteCommandLineArgument(normalizedDir);
    LOG("Running post-reboot maintenance registration: %ls",
        commandLine.c_str());
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> buffer(commandLine.begin(), commandLine.end());
    buffer.push_back(L'\0');
    if (!CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, normalizedDir.c_str(), &si,
                        &pi)) {
        LOG_CRITICAL("FAIL: cannot launch post-reboot maintenance registration (err=%lu)",
                     GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    const DWORD wait = WaitForSingleObject(pi.hProcess, 60000);
    DWORD exitCode = 1;
    if (wait == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    } else if (wait == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 124);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    CloseHandle(pi.hProcess);
    if (wait != WAIT_OBJECT_0) {
        LOG_CRITICAL("FAIL: post-reboot maintenance registration timeout");
        return false;
    }
    if (exitCode != 0) {
        LOG_CRITICAL("FAIL: post-reboot maintenance registration exit=%lu",
                     exitCode);
        return false;
    }
    LOG("OK: post-reboot COM/TSF/IMM32 registration refreshed");
    return true;
#endif
}
bool CompileAndPublishDictionaries(const std::wstring& installDir,
                                   std::wstring* error) {
    const std::wstring compiler = pinyin_paths::JoinPath(installDir, L"dict_compiler.exe");
    const std::wstring cnDicts = pinyin_paths::JoinPath(installDir, L"cn_dicts");
    const std::wstring enDicts = pinyin_paths::JoinPath(installDir, L"en_dicts");
    const std::wstring professionalDicts =
        pinyin_paths::JoinPath(installDir, L"professional_dicts");
    if (GetFileAttributesW(compiler.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(cnDicts.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(enDicts.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(professionalDicts.c_str()) == INVALID_FILE_ATTRIBUTES) {
        pinyin_dict::SetError(error, L"dict_compiler.exe、cn_dicts、en_dicts 或 professional_dicts 缺失");
        return false;
    }

    const std::wstring dataDir = pinyin_paths::GetPinyinDictDirectoryW();
    const std::wstring staging = pinyin_paths::JoinPath(
        pinyin_paths::GetPinyinCacheDirectoryW(),
        L"dict-build-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetTickCount64()));
    pinyin_dict::CleanupDictionaryStaging(staging);
    if (!pinyin_paths::EnsureDirectoryW(staging)) {
        pinyin_dict::SetError(error, L"无法创建词库临时目录");
        return false;
    }

    auto fail = [&](const std::wstring& message) {
        pinyin_dict::CleanupDictionaryStaging(staging);
        pinyin_dict::SetError(error, message);
        LOG("FAIL: %ls", message.c_str());
        return false;
    };

    const auto quote = [](const std::wstring& value) {
        return pinyin_paths::QuoteCommandLineArgument(value);
    };
    const std::wstring stagedDict = pinyin_paths::JoinPath(staging, L"dict.bin");
    const std::wstring mainCommand = quote(compiler) + L" " + quote(cnDicts) +
        L" " + quote(stagedDict) + L" --max-chars " +
        std::to_wstring(kPinyinDictionaryMaxChars) + L" --hotwords " +
        std::to_wstring(kPinyinDictionaryHotwords);
    LOG("Running: %ls", mainCommand.c_str());
    if (!RunDictionaryCompilerCommand(mainCommand, installDir, 10 * 60 * 1000, "cn")) {
        return fail(L"主词典编译失败");
    }

    const wchar_t* schemas[] = {L"en", L"mixed-csv", L"mixed"};
    for (size_t i = 0; i < 3; ++i) {
        const std::wstring outputPath = pinyin_paths::JoinPath(
            staging, i == 0 ? L"en_dict.bin" : L"cn_en.bin");
        const std::wstring command = quote(compiler) + L" " + quote(enDicts) +
            L" " + quote(outputPath) + L" --schema " + schemas[i] +
            L" --outdir " + quote(staging);
        LOG("Running optional dictionary compiler: %ls", command.c_str());
        if (!RunDictionaryCompilerCommand(command, installDir, 10 * 60 * 1000, "optional")) {
            return fail(L"可选词典编译失败");
        }
    }

    const std::wstring stagedProfessional = pinyin_paths::JoinPath(
        staging, L"professional");
    if (!pinyin_paths::EnsureDirectoryW(stagedProfessional)) {
        return fail(L"无法创建专业词库临时目录");
    }
    const std::wstring professionalCommand = quote(compiler) + L" " +
        quote(professionalDicts) + L" " + quote(stagedProfessional) +
        L" --schema professional";
    LOG("Running professional dictionary compiler: %ls", professionalCommand.c_str());
    if (!RunDictionaryCompilerCommand(professionalCommand, installDir,
                                      10 * 60 * 1000, "professional")) {
        return fail(L"专业词库编译失败");
    }

    const std::wstring stamp = PinyinDictionaryVersionStamp(PINYINIME_VERSION);
    std::wstring publishError;
    if (!pinyin_dict::PublishDictionaryStaging(staging, dataDir, stamp, &publishError)) {
        return fail(L"词库发布失败: " + publishError);
    }
    pinyin_dict::CleanupDictionaryStaging(staging);
    LOG("OK: dictionary set published with manifest");
    return true;
}

bool FinalizeInstallStateBeforePublish(bool dictionaryVersionVerified,
                                       bool customDict,
                                       const std::wstring& installDir) {
    const std::wstring statePath = install_state::DefaultPath();
    const pinyin_service::InstallStateDecision decision =
        pinyin_service::EvaluateInstallState(statePath);
    if (!pinyin_service::ShouldStartService(decision)) {
        LOG_CRITICAL("FAIL: post-init install state %ls: %ls",
            pinyin_service::InstallStateDispositionName(decision.disposition),
            decision.detail.c_str());
        return false;
    }
    if (!pinyin_service::ShouldFinalizePendingReboot(decision)) return true;
    if (customDict) {
        LOG("NOTE: custom dictionary startup leaves PendingReboot state unchanged");
        return true;
    }
    if (!dictionaryVersionVerified) {
        LOG_CRITICAL("FAIL: dictionary version is not verified; cannot finalize PendingReboot");
        return false;
    }

    install_state::Record record;
    std::wstring error;
    if (!install_state::Load(&record, statePath, &error)) {
        LOG("WARN: could not reload install state before publish: %ls", error.c_str());
        return false;
    }
    if (record.state == install_state::State::RepairRequired) {
        LOG_CRITICAL("FAIL: install state changed to RepairRequired during startup");
        return false;
    }
    if (record.state != install_state::State::PendingReboot) {
        return true;
    }
    if (!install_state::VerifyFiles(record, &error)) {
        LOG_CRITICAL("FAIL: pending install files no longer verify: %ls",
                     error.c_str());
        return false;
    }
    const bool registrationOk = RunPostRebootRegistration(installDir);
    if (!registrationOk) {
        // The staged upgrade did not unregister the working input method.
        // Never let a secondary machine-registration refresh block the
        // dictionary service and leave the user with no usable IME.
        LOG("WARN: post-reboot registration refresh failed; "
            "verified files and dictionary will still start the service");
    }

    record.state = install_state::State::RebootCompleted;
    record.detail = pinyin_paths::Utf8FromWide(
        registrationOk
            ? L"待替换文件、词库版本与服务发布前校验均已通过"
            : L"待替换文件、词库版本已通过；启动后注册刷新有警告");
    if (!install_state::Save(record, statePath, &error)) {
        LOG("WARN: could not record RebootCompleted install state: %ls", error.c_str());
        return true;
    }
    if (!install_state::Remove(statePath, &error)) {
        LOG("WARN: post-reboot install verification passed, but state cleanup failed; "
            "RebootCompleted retained: %ls", error.c_str());
        return true;
    }
    LOG("OK: post-reboot install verification passed for %zu pending files; "
        "dictionary version verified; RebootCompleted recorded and state cleared",
        record.pending_files.size());
    return true;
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

#ifdef PINYINIME_SERVICE_TESTING
struct ServiceTestOptions {
    std::wstring ipc_tag;
    bool skip_pending_rebuild = false;
    bool fail_prepare = false;
    bool mutate_state_after_prepare = false;
    bool fail_ipc_channel = false;
    bool fail_stop_event = false;
    bool fail_ready_event = false;
    bool invalidate_stop_before_run = false;
};

bool IsValidTestIpcTag(const std::wstring& tag) {
    if (tag.size() < 5 || tag.size() > 64 || tag.rfind(L"T14_", 0) != 0) {
        return false;
    }
    for (wchar_t ch : tag) {
        const bool ok = (ch >= L'a' && ch <= L'z') ||
                        (ch >= L'A' && ch <= L'Z') ||
                        (ch >= L'0' && ch <= L'9') || ch == L'_';
        if (!ok) return false;
    }
    return true;
}
#endif

class DictService {
public:
    DictService() = default;
    ~DictService() { shutdown(); }

    bool prepare(const wchar_t* dictBinPath, bool allowMixedIndex) {
        LOG("=== prepare: dictPath='%ls' ===", dictBinPath);
        if (!dictBinPath) return false;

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
        m_dictFingerprint = pinyin_mixed::Fnv1a64(
            m_dictView.get(), static_cast<size_t>(m_dictFileSize));
        {
            const std::wstring mixedPath = pinyin_mixed::DeriveMixedSidecarPath(
                std::wstring(dictBinPath));
            std::string mixedError;
            if (!allowMixedIndex) {
                m_mixed.reset();
                LOG("Mixed index disabled: manifest validation did not authorize mode 3; "
                    "legacy-only mode");
            } else if (m_mixed.initialize(mixedPath, m_dictView.get(), m_dictFileSize,
                                          m_dictReader, &mixedError)) {
                if (m_mixed.generationFingerprint() != m_dictFingerprint) {
                    LOG("WARN: mixed index fingerprint mismatch; disabling mixed queries");
                    m_mixed.reset();
                } else {
                    LOG("OK: Mixed index loaded (%u nodes, %u terms, version=%u)",
                        m_mixed.reader().header().node_count,
                        m_mixed.reader().header().term_count,
                        m_mixed.indexVersion());
                }
            } else {
                LOG("WARN: mixed index unavailable (%s); legacy-only mode",
                    mixedError.c_str());
            }
        }
        loadOptionalDictionarys();

        // Load the hot word cache before publishing IPC so a bad dictionary set
        // is rejected without exposing a Ready channel.
        {
            std::wstring hotPath = dictBinPath;
            const size_t slash = hotPath.find_last_of(L"\\/");
            const size_t dot = hotPath.rfind(L'.');
            if (dot != std::wstring::npos &&
                (slash == std::wstring::npos || dot > slash)) {
                hotPath.resize(dot);
            }
            hotPath += L"_hotwords.bin";
            std::string bytes;
            DWORD readError = ERROR_SUCCESS;
            if (pinyin_dict::ReadSmallFile(hotPath, &bytes, &readError, 64 * 1024 * 1024) &&
                m_hotCache.loadBytes(bytes.data(), bytes.size())) {
                LOG("OK: Hot cache loaded (%zu entries)", m_hotCache.count());
            } else {
                LOG("WARN: hotword cache invalid or missing (err=%lu): %ls",
                    readError, hotPath.c_str());
                return false;
            }
        }
#ifdef PINYINIME_SERVICE_TESTING
        if (m_testOptions.fail_prepare) {
            LOG_CRITICAL("TEST: forced prepare failure after dictionary load");
            return false;
        }
#endif
        LOG("=== prepare: SUCCESS ===");
        return true;
    }

    bool publish() {
        LOG("=== publish ===");
        if (!createIpcChannel()) {
            LOG_CRITICAL("FAIL: createIpcChannel");
            shutdown();
            return false;
        }
        LOG("OK: IPC channel created (namespace=%s)",
            m_ipcNamespace == IpcNamespace::Global ? "Global" : "Local");

        {
            SandboxSecurityAttributes sd;
            const std::wstring stopName = IpcObjectName(L"EvtStop", m_ipcNamespace);
            bool forceFailure = false;
#ifdef PINYINIME_SERVICE_TESTING
            forceFailure = m_testOptions.fail_stop_event;
#endif
            if (!forceFailure) {
                m_hEvtStop.reset(CreateEventW(&sd, TRUE, FALSE, stopName.c_str()));
            }
            if (!m_hEvtStop.valid()) {
                const DWORD error = GetLastError();
                LOG_CRITICAL("FAIL: Could not create stop event (%ls, err=%lu)",
                             stopName.c_str(), error);
                shutdown();
                return false;
            }
            ResetEvent(m_hEvtStop.get());
            LOG("OK: Stop event created (%ls)", stopName.c_str());
        }

        {
            SandboxSecurityAttributes sd;
            const std::wstring readyName = IpcObjectName(L"ServiceReady", m_ipcNamespace);
            bool forceFailure = false;
#ifdef PINYINIME_SERVICE_TESTING
            forceFailure = m_testOptions.fail_ready_event;
#endif
            if (!forceFailure) {
                m_hServiceReady.reset(CreateEventW(&sd, TRUE, FALSE, readyName.c_str()));
            }
            if (!m_hServiceReady.valid()) {
                const DWORD error = GetLastError();
                LOG_CRITICAL("FAIL: Could not create ServiceReady event (%ls, err=%lu)",
                             readyName.c_str(), error);
                shutdown();
                return false;
            }
            if (!SetEvent(m_hServiceReady.get())) {
                const DWORD error = GetLastError();
                LOG_CRITICAL("FAIL: Could not signal ServiceReady (%ls, err=%lu)",
                             readyName.c_str(), error);
                shutdown();
                return false;
            }
            LOG("OK: ServiceReady event signaled (%ls)", readyName.c_str());
        }

        m_running.store(true);
        LOG("=== publish: SUCCESS ===");
        return true;
    }

    bool run() {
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
                LOG("=== IPC loop ended ===");
                return true;
            } else {
                const DWORD error = GetLastError();
                LOG_CRITICAL("FAIL: WaitForMultipleObjects failed (err=%lu)", error);
                m_running.store(false);
                return false;
            }
        }
        LOG("=== IPC loop ended ===");
        return true;
    }

#ifdef PINYINIME_SERVICE_TESTING
    void setTestOptionsForTest(const ServiceTestOptions& options) {
        m_testOptions = options;
    }
    void invalidateStopEventForTest() { m_hEvtStop.reset(); }
#endif

    void shutdown() {
        m_running.store(false);
        if (m_hEvtQuery.valid()) SetEvent(m_hEvtQuery.get());
        m_mixed.reset();
        m_professionalDictionaries.reset();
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
        if (m_hServiceReady.valid()) ResetEvent(m_hServiceReady.get());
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
    std::wstring IpcObjectName(const wchar_t* leaf, IpcNamespace ns) const {
#ifdef PINYINIME_SERVICE_TESTING
        if (!m_testOptions.ipc_tag.empty()) {
            std::wstring name = (ns == IpcNamespace::Global)
                ? L"Global\\PinyinIME_" : L"Local\\PinyinIME_";
            name += m_testOptions.ipc_tag;
            name += L"_";
            name += leaf;
            return name;
        }
#endif
        const std::wstring key(leaf);
        if (ns == IpcNamespace::Global) {
            if (key == L"IpcChannel") return PinyinIME_IPC_MAPPING;
            if (key == L"EvtQuery") return PinyinIME_IPC_EVT_QUERY;
            if (key == L"EvtReply") return PinyinIME_IPC_EVT_REPLY;
            if (key == L"IpcMutex") return PinyinIME_IPC_MUTEX;
            if (key == L"EvtStop") return PinyinIME_SERVICE_STOP_EVENT;
            if (key == L"ServiceReady") return PinyinIME_SERVICE_READY_EVENT;
        } else {
            if (key == L"IpcChannel") return PinyinIME_IPC_MAPPING_FALLBACK;
            if (key == L"EvtQuery") return PinyinIME_IPC_EVT_QUERY_FALLBACK;
            if (key == L"EvtReply") return PinyinIME_IPC_EVT_REPLY_FALLBACK;
            if (key == L"IpcMutex") return PinyinIME_IPC_MUTEX_FALLBACK;
            if (key == L"EvtStop") return PinyinIME_SERVICE_STOP_EVENT_FALLBACK;
            if (key == L"ServiceReady") return PinyinIME_SERVICE_READY_EVENT_FALLBACK;
        }
        return key;
    }

    bool loadDictionary(const wchar_t* path) {
        unique_handle hFile(CreateFileW(path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!hFile.valid()) {
            LOG("  FAIL: Cannot open file (err=%lu)", GetLastError());
            return false;
        }
        LARGE_INTEGER fileSize = {};
        if (!GetFileSizeEx(hFile.get(), &fileSize) ||
            fileSize.QuadPart < static_cast<LONGLONG>(sizeof(DictFileHeader))) {
            LOG("  FAIL: Cannot query dict.bin size (err=%lu)", GetLastError());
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
        if (static_cast<uint64_t>(diskHeader.total_file_size) !=
            static_cast<uint64_t>(fileSize.QuadPart)) {
            LOG("  FAIL: dict.bin size mismatch (header=%u file=%lld)",
                diskHeader.total_file_size, fileSize.QuadPart);
            return false;
        }
        m_dictFileSize = static_cast<uint64_t>(fileSize.QuadPart);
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
        LOG("  SDDL DACL+label: %s", sd.hasDacl() ? "OK" : "NULL (sandbox may not work)");

        for (int attempt = 0; attempt < 2; ++attempt) {
            IpcNamespace ns = (attempt == 0) ? IpcNamespace::Global : IpcNamespace::Local;
            const std::wstring evtQueryName = IpcObjectName(L"EvtQuery", ns);
            const std::wstring evtReplyName = IpcObjectName(L"EvtReply", ns);
            const std::wstring mappingName = IpcObjectName(L"IpcChannel", ns);
            const char* nsName = (ns == IpcNamespace::Global) ? "Global" : "Local";

            LOG("  Attempt %d: %s\\ namespace", attempt + 1, nsName);

            unique_handle hQuery(CreateEventW(&sd, FALSE, FALSE, evtQueryName.c_str()));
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

            unique_handle hReply(CreateEventW(&sd, FALSE, FALSE, evtReplyName.c_str()));
            if (!hReply.valid()) {
                LOG("    EvtReply FAIL (err=%lu)", GetLastError());
                return false;
            }
            LOG("    EvtReply OK");
#ifdef PINYINIME_SERVICE_TESTING
            if (m_testOptions.fail_ipc_channel) {
                LOG_CRITICAL("TEST: forced IPC channel failure after event creation");
                return false;
            }
#endif

            unique_handle hMapping(CreateFileMappingW(
                INVALID_HANDLE_VALUE, &sd, PAGE_READWRITE, 0, IPC_MAPPING_SIZE,
                mappingName.c_str()));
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

            const std::wstring mutexName = IpcObjectName(L"IpcMutex", ns);
            unique_handle hMutex(CreateMutexW(&sd, FALSE, mutexName.c_str()));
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
            IPC_STATUS_PROCESSING, IPC_STATUS_QUERY_PENDING);

        if (status != IPC_STATUS_QUERY_PENDING) {
            LOG("Q#%llu: spurious wakeup (status=%u)", queryId, status);
            return;
        }
        const uint32_t requestId = hdr->query_id;
        auto publishResponse = [&](LONG terminalStatus) -> bool {
            if (hdr->query_id != requestId) {
                InterlockedCompareExchange(
                    reinterpret_cast<volatile LONG*>(&hdr->status),
                    IPC_STATUS_IDLE, IPC_STATUS_PROCESSING);
                LOG_CRITICAL("Q#%llu: discarded stale response (request=%u current=%u)",
                    queryId, requestId, hdr->query_id);
                return false;
            }
            const LONG previous = InterlockedCompareExchange(
                reinterpret_cast<volatile LONG*>(&hdr->status),
                terminalStatus, IPC_STATUS_PROCESSING);
            if (previous != IPC_STATUS_PROCESSING) {
                LOG_CRITICAL("Q#%llu: channel changed before publish (status=%u)",
                    queryId, previous);
                return false;
            }
            SetEvent(m_hEvtReply.get());
            return true;
        };

        if (hdr->reserved[3] != IPC_PROTOCOL_ABI_VERSION) {
            LOG_CRITICAL("Q#%llu: protocol ABI mismatch (got=%u expected=%u)",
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
            LOG_CRITICAL("Q#%llu: unsupported query mode=%u", queryId, rawMode);
            return;
        }
        if (rawMode == static_cast<uint32_t>(IPC_QUERY_MODE_MIXED)) {
            pinyin_mixed::MixedIpcOutcome outcome;
            pinyin_mixed::ProcessMixedIpcQuery(base, hdr, m_mixed, m_dictFingerprint,
                                               nullptr, &outcome);
            hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
            hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
            publishResponse(static_cast<LONG>(outcome.transportStatus));
            const bool notable =
                outcome.errorCode != IPC_ERROR_NONE ||
                (outcome.mixedStatus !=
                     static_cast<uint32_t>(MixedSearchStatus::Complete) &&
                 outcome.mixedStatus !=
                     static_cast<uint32_t>(MixedSearchStatus::Partial) &&
                 outcome.mixedStatus !=
                     static_cast<uint32_t>(MixedSearchStatus::Deferred));
            if (pinyin_service::ShouldEmitQueryLog(
                    queryId, notable, ServiceLogVerboseQueries())) {
                LOG("Q#%llu: mode=3 status=%u error=%u sent=%u/%u elapsed_us=%u states=%u",
                    queryId, outcome.mixedStatus, outcome.errorCode,
                    outcome.resultCount, outcome.outputTotal,
                    outcome.searchElapsedUs, outcome.statesExpanded);
            }
            return;
        }

        uint32_t inputLen = hdr->input_len;
        if (inputLen == 0 || inputLen > IPC_MAX_INPUT_LEN) {
            hdr->error_code = IPC_ERROR_QUERY_TOO_LONG;
            hdr->output_count = 0;
            hdr->output_total = 0;
            hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
            hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
            publishResponse(IPC_STATUS_ERROR);
            LOG_CRITICAL("Q#%llu: invalid input_len=%u", queryId, inputLen);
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
            hdr->output_count = 0;
            hdr->output_total = 0;
            hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
            hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
            publishResponse(IPC_STATUS_ERROR);
            LOG_CRITICAL("Q#%llu: dict not ready", queryId);
            return;
        }

        const IpcQueryMode queryMode = static_cast<IpcQueryMode>(rawMode);
        std::vector<std::pair<std::string, int>> sorted;

        if (queryMode == IPC_QUERY_MODE_COMPOSE) {
            // Dictionary-driven sentence composition. Hot-cache entries are
            // lookup-only and are intentionally not mixed into this path.
            sorted = m_dictReader.compose(query, IPC_MAX_CANDIDATES);
        } else if (queryMode == IPC_QUERY_MODE_EXACT) {
            // Exact key lookup only. Lattice decoding must not treat prefix
            // completions as words that consume the current syllable span.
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
            sorted.assign(exactMap.begin(), exactMap.end());
            std::sort(sorted.begin(), sorted.end(),
                [](const auto& left, const auto& right) {
                    if (left.second != right.second) {
                        return left.second > right.second;
                    }
                    return left.first < right.first;
                });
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
            std::sort(ordinaryExact.begin(), ordinaryExact.end(),
                [](const auto& a, const auto& b) {
                    if (a.second != b.second) return a.second > b.second;
                    return a.first < b.first;
                });
            std::unordered_set<std::string> exactWords;
            for (const auto& item : ordinaryExact) exactWords.insert(item.first);

            // Prefix queries for single letters such as "z" can match tens of
            // thousands of keys. Materializing and sorting the entire match set
            // used to exceed the 50 ms IPC deadline, leaving the caller with no
            // candidates. Keep only enough top-ranked prefix entries to fill
            // the reply after exact-match filtering and hot-cache merging.
            const std::size_t kReplyCandidateLimit =
                static_cast<std::size_t>(IPC_MAX_CANDIDATES);
            const std::size_t prefixPoolLimit =
                kReplyCandidateLimit + exactWords.size();
            std::vector<std::pair<std::string, int>> ordinaryPrefix =
                m_dictReader.queryPrefixTopK(query, 4, 0, prefixPoolLimit);
            if (!exactWords.empty()) {
                ordinaryPrefix.erase(
                    std::remove_if(ordinaryPrefix.begin(), ordinaryPrefix.end(),
                        [&](const auto& item) {
                            return exactWords.count(item.first) != 0;
                        }),
                    ordinaryPrefix.end());
            }
            if (ordinaryPrefix.size() > kReplyCandidateLimit) {
                ordinaryPrefix.resize(kReplyCandidateLimit);
            }

            // Augment with hot cache (fast prefix-matched multi-char words)
            if (m_hotCache.isLoaded()) {
                auto hotResults = m_hotCache.query(query, 32);
                // Merge: add hot words not already in sorted, with frequencies
                // from the hot cache. Hot cache entries are sorted by freq desc.
                std::unordered_set<std::string> seen;
                for (const auto& s : ordinaryExact) seen.insert(s.first);
                for (const auto& s : ordinaryPrefix) seen.insert(s.first);
                bool addedHot = false;
                for (auto& h : hotResults) {
                    if (seen.insert(h.first).second) {
                        ordinaryPrefix.push_back(std::move(h));
                        addedHot = true;
                    }
                }
                if (addedHot) {
                    SortPrefixCompletions(ordinaryPrefix);
                    if (ordinaryPrefix.size() > kReplyCandidateLimit) {
                        ordinaryPrefix.resize(kReplyCandidateLimit);
                    }
                }
            }

            if (professionalDictionaryMask != 0) {
                auto professional = m_professionalDictionaries.queryLookup(
                    query, professionalDictionaryMask, 16, kReplyCandidateLimit);
                if (!professional.exact.empty()) {
                    for (const auto& item : professional.exact) {
                        int& frequency = exactMap[item.first];
                        frequency = (std::max)(frequency, item.second);
                    }
                    ordinaryExact.assign(exactMap.begin(), exactMap.end());
                    std::sort(ordinaryExact.begin(), ordinaryExact.end(),
                        [](const auto& a, const auto& b) {
                            if (a.second != b.second) return a.second > b.second;
                            return a.first < b.first;
                        });
                    exactWords.clear();
                    for (const auto& item : ordinaryExact) exactWords.insert(item.first);
                    ordinaryPrefix.erase(
                        std::remove_if(ordinaryPrefix.begin(), ordinaryPrefix.end(),
                            [&](const auto& item) {
                                return exactWords.count(item.first) != 0;
                            }),
                        ordinaryPrefix.end());
                }
                if (!professional.prefix.empty()) {
                    std::unordered_set<std::string> seen;
                    for (const auto& item : ordinaryExact) seen.insert(item.first);
                    for (const auto& item : ordinaryPrefix) seen.insert(item.first);
                    bool addedProfessional = false;
                    for (const auto& item : professional.prefix) {
                        if (seen.insert(item.first).second) {
                            ordinaryPrefix.push_back(item);
                            addedProfessional = true;
                        }
                    }
                    if (addedProfessional) {
                        SortPrefixCompletions(ordinaryPrefix);
                        if (ordinaryPrefix.size() > kReplyCandidateLimit) {
                            ordinaryPrefix.resize(kReplyCandidateLimit);
                        }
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
        hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
        hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
        pinyin_mixed::FillIpcReplyCapability(
            hdr, m_mixed.isAvailable(), m_dictFingerprint, m_mixed.indexVersion());
        publishResponse(IPC_STATUS_REPLY_READY);

        // Log query summary only when sampled or explicitly enabled.
        if (pinyin_service::ShouldEmitQueryLog(
                queryId, false, ServiceLogVerboseQueries())) {
            LOG("Q#%llu: '%s' mode=%u -> total=%u sent=%u/%u",
                queryId, query.c_str(), static_cast<uint32_t>(queryMode),
                totalFound, outCount, totalFound);
            if (outCount > 0 && (ServiceLogVerboseQueries() || queryId <= 3)) {
                LOG("  top: '%s' (freq=%d)", sorted[0].first.c_str(), sorted[0].second);
            }
        }
    }

    bool attachDictionary(const std::wstring& path, unique_handle& mapping,
                          scoped_unmap& view, BinaryDictReader& reader,
                          const char* label) {
        unique_handle file(CreateFileW(path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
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
        const std::size_t professionalLoaded =
            m_professionalDictionaries.loadDirectory(m_dataDir);
        LOG("Professional dictionaries loaded: %zu/%zu", professionalLoaded,
            kProfessionalDictionaryCount);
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
#ifdef PINYINIME_SERVICE_TESTING
    ServiceTestOptions m_testOptions;
#endif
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

// ═══════════════════════════════════════════════════════════════════════════
//  wmain — Service entry point
// ═══════════════════════════════════════════════════════════════════════════

int wmain(int argc, wchar_t* argv[])
{
    LOG("========================================");
    LOG("PinyinIMEDictService starting (pid=%lu)", GetCurrentProcessId());
    LOG("========================================");
    struct ServiceLogShutdownGuard {
        ~ServiceLogShutdownGuard() { ServiceLogShutdown(); }
    } serviceLogShutdownGuard;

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
#ifdef PINYINIME_SERVICE_TESTING
    ServiceTestOptions testOptions;
#endif
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--dict") == 0 && i + 1 < argc) {
            dictPath = argv[++i];
        } else if (wcscmp(argv[i], L"--test") == 0) {
            runTest = true;
        } else if (wcscmp(argv[i], L"--verbose-query-log") == 0) {
            ServiceLogSetVerboseQueries(true);
        }
#ifdef PINYINIME_SERVICE_TESTING
        else if (wcscmp(argv[i], L"--test-ipc-tag") == 0 && i + 1 < argc) {
            testOptions.ipc_tag = argv[++i];
        } else if (wcscmp(argv[i], L"--test-skip-pending-rebuild") == 0) {
            testOptions.skip_pending_rebuild = true;
        } else if (wcscmp(argv[i], L"--test-fail-prepare") == 0) {
            testOptions.fail_prepare = true;
        } else if (wcscmp(argv[i], L"--test-mutate-state-after-prepare") == 0) {
            testOptions.mutate_state_after_prepare = true;
        } else if (wcscmp(argv[i], L"--test-fail-ipc-channel") == 0) {
            testOptions.fail_ipc_channel = true;
        } else if (wcscmp(argv[i], L"--test-fail-stop-event") == 0) {
            testOptions.fail_stop_event = true;
        } else if (wcscmp(argv[i], L"--test-fail-ready-event") == 0) {
            testOptions.fail_ready_event = true;
        } else if (wcscmp(argv[i], L"--test-invalidate-stop-before-run") == 0) {
            testOptions.invalidate_stop_before_run = true;
        }
#endif
    }
#ifdef PINYINIME_SERVICE_TESTING
    if (!IsValidTestIpcTag(testOptions.ipc_tag)) {
        LOG_CRITICAL("FAIL: test service requires --test-ipc-tag T14_<safe-id>");
        return 2;
    }
#endif

    // ── Single-instance check MUST happen before any dictionary work ────
    // Otherwise a second instance can race the active service while both try
    // to rebuild or replace the same dictionary files.
#ifdef PINYINIME_SERVICE_TESTING
    const std::wstring serviceMutexName =
        L"Local\\PinyinIME_" + testOptions.ipc_tag + L"_DictService_SingleInstance";
#else
    const std::wstring serviceMutexName = PinyinIME_DICT_SERVICE_MUTEX;
#endif
    unique_handle hSingleInstance(CreateMutexW(nullptr, TRUE, serviceMutexName.c_str()));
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

    // ── Installation state gates all core loading ────────────────────────
    const pinyin_service::InstallStateDecision installDecision =
        pinyin_service::EvaluateInstallState(install_state::DefaultPath());
    if (!pinyin_service::ShouldStartService(installDecision)) {
        LOG_CRITICAL("FAIL: Service startup blocked by install state %ls: %ls",
            pinyin_service::InstallStateDispositionName(installDecision.disposition),
            installDecision.detail.c_str());
        return 1;
    }
    const bool pendingReboot =
        pinyin_service::ShouldFinalizePendingReboot(installDecision);
    if (pendingReboot) {
        LOG("PendingReboot core files are in place; dictionary verification/rebuild required");
    }

    // ── Verify or rebuild dictionary set ────────────────────────────────
    const std::wstring dataDir = pinyin_paths::GetPinyinDictDirectoryW();
    const std::wstring defaultDictPath = pinyin_paths::GetPinyinDictPathW();
    const bool customDict =
        _wcsicmp(dictPath.c_str(), defaultDictPath.c_str()) != 0;
    const std::wstring expectedStamp =
        PinyinDictionaryVersionStamp(PINYINIME_VERSION);

    pinyin_service::DictionaryStartupPlan plan =
        pinyin_service::PlanDictionaryStartup(
            dataDir, expectedStamp, customDict, dictPath);
    bool dictionaryVersionVerified = customDict || plan.legacyReady;
    if (!customDict && !plan.legacyReady) {
        LOG_CRITICAL("dictionary set invalid: %ls", plan.detail.c_str());
    } else if (!customDict) {
        LOG("dictionary generation '%ls' and core manifest match %ls",
            plan.generation.c_str(),
            pinyin_paths::Utf8FromWide(expectedStamp).c_str());
        if (!plan.mixedIndexAllowed) {
            LOG("WARN: %ls", plan.detail.c_str());
        }
    }

    bool dictionaryRebuildRequired = !customDict &&
        (pendingReboot || !dictionaryVersionVerified);
#ifdef PINYINIME_SERVICE_TESTING
    if (testOptions.skip_pending_rebuild && pendingReboot &&
        dictionaryVersionVerified) {
        // Test-only: the fixture manifest was already verified; avoid a full
        // dict_compiler rebuild while still exercising pre-publish finalization.
        dictionaryRebuildRequired = false;
        LOG("TEST: skipping PendingReboot dictionary rebuild for already verified manifest");
    }
#endif
    if (dictionaryRebuildRequired) {
        LOG("Dictionary rebuild required (%s): %ls",
            pendingReboot ? "PendingReboot" : "invalid dictionary set",
            plan.detail.c_str());

        HANDLE compileMutex = nullptr;
        std::wstring mutexError;
        if (!pinyin_dict::AcquireDictionaryCompileMutex(&compileMutex, 10 * 60 * 1000,
                                                         &mutexError)) {
            LOG_CRITICAL("FAIL: cannot acquire dictionary compile mutex: %ls",
                         mutexError.c_str());
            return 1;
        }

        plan = pinyin_service::DictionaryStartupPlan{};
        plan = pinyin_service::PlanDictionaryStartup(
            dataDir, expectedStamp, false, L"");
        const bool validNow = plan.legacyReady;
        if (pendingReboot || !validNow) {
            DeleteFileW(pinyin_paths::JoinPath(dataDir, L"dict.bin.lock").c_str());
            std::wstring compileError;
            if (!CompileAndPublishDictionaries(dir, &compileError)) {
                pinyin_dict::ReleaseDictionaryCompileMutex(&compileMutex);
                LOG_CRITICAL("FAIL: dictionary rebuild failed: %ls", compileError.c_str());
                return 1;
            }
            plan = pinyin_service::DictionaryStartupPlan{};
            plan = pinyin_service::PlanDictionaryStartup(
                dataDir, expectedStamp, false, L"");
        }
        dictionaryVersionVerified = plan.legacyReady;
        pinyin_dict::ReleaseDictionaryCompileMutex(&compileMutex);
    }

    if (!customDict && !dictionaryVersionVerified) {
        LOG_CRITICAL("FAIL: no verified dictionary set is available; service will not start");
        return 1;
    }
    if (!customDict && plan.generation.empty()) {
        LOG_CRITICAL("FAIL: no active dictionary generation is available");
        return 1;
    }

    const bool mixedIndexManifestOk =
        !customDict && plan.mixedIndexAllowed;
    if (!customDict) {
        dictPath = plan.dictPath;
        LOG("active dict path: %ls", dictPath.c_str());
        if (!mixedIndexManifestOk) {
            LOG("WARN: %ls", plan.detail.empty()
                ? L"mixed index unavailable; legacy-only mode"
                : plan.detail.c_str());
        }
    } else {
        dictPath = plan.dictPath;
        LOG("custom dict path: %ls; mixed mode disabled (no manifest authority)",
            dictPath.c_str());
    }

    // Re-check installation state after a potentially long dictionary
    // verification/rebuild so a repair-required state cannot be raced.
    const pinyin_service::InstallStateDecision preStartDecision =
        pinyin_service::EvaluateInstallState(install_state::DefaultPath());
    if (!pinyin_service::ShouldStartService(preStartDecision)) {
        LOG_CRITICAL("FAIL: install state changed during dictionary startup (%ls): %ls",
            pinyin_service::InstallStateDispositionName(preStartDecision.disposition),
            preStartDecision.detail.c_str());
        return 1;
    }

    // ── Prepare dictionary resources before exposing any IPC object ─────
    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
    DictService service;
#ifdef PINYINIME_SERVICE_TESTING
    service.setTestOptionsForTest(testOptions);
#endif
    g_pService = &service;

    if (!service.prepare(dictPath.c_str(), mixedIndexManifestOk)) {
        LOG_CRITICAL("=== PREPARE FAILED ===");
        // No IPC channel or Ready event has been created yet.
        service.shutdown();
        g_pService = nullptr;
        SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
        return 1;
    }

#ifdef PINYINIME_SERVICE_TESTING
    if (testOptions.mutate_state_after_prepare) {
        install_state::Record forced;
        forced.state = install_state::State::RepairRequired;
        forced.version = "T14-test";
        forced.install_dir = "C:\\";
        forced.detail = "forced final install-state check failure";
        std::wstring saveError;
        if (!install_state::Save(forced, install_state::DefaultPath(), &saveError)) {
            LOG_CRITICAL("TEST: failed to inject final-state failure: %ls",
                         saveError.c_str());
            service.shutdown();
            g_pService = nullptr;
            SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
            return 1;
        }
    }
#endif

    if (!FinalizeInstallStateBeforePublish(dictionaryVersionVerified, customDict, dir)) {
        LOG_CRITICAL("FAIL: install-state finalization failed; stopping service before publish");
        service.shutdown();
        g_pService = nullptr;
        SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
        return 1;
    }

    if (!customDict) {
        // The current generation is verified. Older generations can now be
        // removed best-effort before any client can observe ServiceReady.
        pinyin_dict::CleanupOtherDictionaryGenerations(dataDir, plan.generation);
    }

    if (!service.publish()) {
        LOG_CRITICAL("=== PUBLISH FAILED ===");
        service.shutdown();
        g_pService = nullptr;
        SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
        return 1;
    }

#ifdef PINYINIME_SERVICE_TESTING
    if (testOptions.invalidate_stop_before_run) {
        LOG_CRITICAL("TEST: invalidating stop event before run()");
        service.invalidateStopEventForTest();
    }
#endif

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
        service.shutdown();
        g_pService = nullptr;
        SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
        return 0;
    }

    // ── Run the IPC loop ────────────────────────────────────────────────
    LOG("Entering IPC loop (Ctrl+C to stop)...");
    const bool runOk = service.run();
    service.shutdown();
    g_pService = nullptr;
    SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
    if (!runOk) {
        LOG_CRITICAL("FAIL: IPC loop terminated with an error");
        return 1;
    }
    LOG("=== Stopped ===");
    return 0;
}
