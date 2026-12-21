// test/test_mixed_ipc.cpp — T2 mixed matcher and mode-3 IPC integration tests.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "../dll/ipc_client.h"
#include "../shared/dict_binary.h"
#include "../shared/ipc_protocol.h"
#include "../shared/mixed_index.h"
#include "../shared/mixed_input.h"
#include "../shared/unique_handle.h"
#include "../service/mixed_matcher.h"
#include "../service/mixed_service.h"
#include "../service/mixed_ipc.h"
#include "test_common.h"

namespace {

void LOG(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vprintf(format, args);
    va_end(args);
    std::fflush(stdout);
}

bool Fail(const char* message) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    return false;
}

int64_t NowMicroseconds() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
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

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>* bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0) {
        CloseHandle(file);
        return false;
    }
    bytes->resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL ok = ReadFile(file, bytes->data(), static_cast<DWORD>(bytes->size()),
                             &read, nullptr);
    CloseHandle(file);
    return ok && read == bytes->size();
}

void DeleteDirectoryFiles(const std::wstring& directory) {
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(
        (directory + L"\\*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = directory + L"\\" + data.cFileName;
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

bool WriteFixture(const std::wstring& inputDir) {
    const std::string header =
        "---\nname: test\nversion: test\nsort: by_weight\n...\n";
    const std::string charMain = header +
        "先\txian\t1000\n你\tni\t1000\n我\two\t1000\n不\tbu\t1000\n知\tzhi\t1000\n"
        "道\tdao\t1000\n想\txiang\t1000\n吃\tchi\t1000\n面\tmian\t1000\n"
        "天\ttian\t1000\n下\txia\t1000\n雨\tyu\t1000\n老\tlao\t1000\n"
        "王\twang\t1000\n为\twei\t1000\n什\tshen\t1000\n么\tme\t1000\n"
        "喜\txi\t1000\n欢\thuan\t1000\n来\tlai\t1000\n昨\tzuo\t1000\n";
    const std::string charExtra = header + "安\tan\t1000\n";
    const std::string base = header +
        "方案\tfang an\t1000\n"
        "反感\tfan gan\t900\n"
        "西安\txi an\t800\n"
        "现在\txian zai\t700\n"
        "明天\tming tian\t600\n"
        "没有\tmei you\t500\n"
        "你好\tni hao\t1000\n"
        "知道\tzhi dao\t900\n"
        "昨天\tzuo tian\t800\n"
        "下雨\txia yu\t800\n"
        "老王\tlao wang\t800\n"
        "为什么\twei shen me\t800\n"
        "喜欢\txi huan\t800\n";
    const std::string ext = header + "额外\te wai\t1000\n";
    const std::string others = header + "其他\tqi ta\t1000\n";
    const std::string tencent = header + "天安门\ttian an men\t1000\n";
    return WriteUtf8(inputDir + L"\\8105.dict.yaml", charMain) &&
           WriteUtf8(inputDir + L"\\41448.dict.yaml", charExtra) &&
           WriteUtf8(inputDir + L"\\base.dict.yaml", base) &&
           WriteUtf8(inputDir + L"\\ext.dict.yaml", ext) &&
           WriteUtf8(inputDir + L"\\others.dict.yaml", others) &&
           WriteUtf8(inputDir + L"\\tencent.dict.yaml", tencent);
}

struct MappedFile {
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
    const void* view = nullptr;
    uint64_t size = 0;

    MappedFile() = default;
    ~MappedFile() { Reset(); }
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    bool Open(const std::wstring& path) {
        Reset();
        file = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER fileSize = {};
        if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart <= 0) {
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

    void Reset() {
        if (view) UnmapViewOfFile(view);
        if (mapping) CloseHandle(mapping);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        mapping = nullptr;
        view = nullptr;
        size = 0;
    }
};
struct ServiceProcess {
    PROCESS_INFORMATION info = {};
    bool running = false;
    ~ServiceProcess() { Stop(); }

    bool Start(const std::wstring& dictPath, uint32_t mixedDelayMs = 0) {
        HANDLE stale = OpenEventW(EVENT_MODIFY_STATE, FALSE, TEST_SERVICE_READY);
        if (stale) {
            ResetEvent(stale);
            CloseHandle(stale);
        }
        const std::wstring service = ExecutableDirectory() + L"test_service.exe";
        const std::wstring command = L"\"" + service + L"\" \"" + dictPath +
            L"\" " + std::to_wstring(mixedDelayMs);
        std::vector<wchar_t> buffer(command.begin(), command.end());
        buffer.push_back(L'\0');
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
        si.wShowWindow = SW_HIDE;
        SECURITY_ATTRIBUTES sa = {};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        si.hStdInput = nul;
        si.hStdOutput = nul;
        si.hStdError = nul;
        const BOOL created = CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, TRUE,
                                            CREATE_NO_WINDOW, nullptr, nullptr, &si, &info);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        if (!created) return false;
        running = true;
        CloseHandle(info.hThread);
        info.hThread = nullptr;
        for (int i = 0; i < 100; ++i) {
            if (WaitForSingleObject(info.hProcess, 0) == WAIT_OBJECT_0) {
                running = false;
                return false;
            }
            HANDLE ready = OpenEventW(SYNCHRONIZE, FALSE, TEST_SERVICE_READY);
            if (ready) {
                const DWORD wait = WaitForSingleObject(ready, 0);
                CloseHandle(ready);
                if (wait == WAIT_OBJECT_0) return true;
            }
            Sleep(50);
        }
        Stop();
        return false;
    }

    void Stop() {
        if (info.hProcess) {
            HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, TEST_IPC_EVT_STOP);
            if (stop) {
                SetEvent(stop);
                CloseHandle(stop);
            }
            if (WaitForSingleObject(info.hProcess, 3000) != WAIT_OBJECT_0) {
                TerminateProcess(info.hProcess, 124);
                WaitForSingleObject(info.hProcess, 1000);
            }
            CloseHandle(info.hProcess);
            info.hProcess = nullptr;
            running = false;
            Sleep(50);
        }
    }

    // Simulates an abrupt Service crash while a request is in flight.
    void KillNow() {
        if (!info.hProcess) return;
        TerminateProcess(info.hProcess, 137);
        WaitForSingleObject(info.hProcess, 1000);
        CloseHandle(info.hProcess);
        info.hProcess = nullptr;
        running = false;
        Sleep(50);
    }
};

IpcEndpoint TestEndpoint() {
    IpcEndpoint endpoint;
    endpoint.mapping = TEST_IPC_MAPPING;
    endpoint.query_event = TEST_IPC_EVT_QUERY;
    endpoint.reply_event = TEST_IPC_EVT_REPLY;
    endpoint.mutex = TEST_IPC_MUTEX;
    endpoint.fallback_mapping = TEST_IPC_MAPPING;
    endpoint.fallback_query_event = TEST_IPC_EVT_QUERY;
    endpoint.fallback_reply_event = TEST_IPC_EVT_REPLY;
    endpoint.fallback_mutex = TEST_IPC_MUTEX;
    endpoint.ready_event = TEST_SERVICE_READY;
    endpoint.fallback_ready_event = TEST_SERVICE_READY;
    return endpoint;
}

struct LegacyReply {
    IpcStatus status = IPC_STATUS_ERROR;
    uint32_t errorCode = IPC_ERROR_INTERNAL;
    uint32_t capability = 0;
    uint64_t fingerprint = 0;
    uint32_t indexVersion = 0;
    std::vector<std::pair<std::string, int>> results;
    bool timedOut = false;
};

struct MixedReply {
    IpcStatus status = IPC_STATUS_ERROR;
    uint32_t errorCode = IPC_ERROR_INTERNAL;
    uint32_t capability = 0;
    uint64_t fingerprint = 0;
    uint32_t indexVersion = 0;
    MixedSearchStatus mixedStatus = MixedSearchStatus::Error;
    uint32_t flags = 0;
    uint32_t resultCount = 0;
    uint32_t outputTotal = 0;
    uint32_t bestRawEnd = 0;
    uint32_t statesExpanded = 0;
    uint32_t beamPruned = 0;
    uint32_t rawMatches = 0;
    uint32_t searchElapsedUs = 0;
    uint32_t responseBytes = 0;
    struct Candidate {
        std::string word;
        std::string canonical;
        std::string syllables;
        int32_t frequency = 0;
        uint16_t rawBegin = 0;
        uint16_t rawEnd = 0;
        uint16_t syllableCount = 0;
        uint8_t tokenCount = 0;
        uint8_t initialCount = 0;
        uint8_t kind = 0;
        uint8_t flags = 0;
    };
    std::vector<Candidate> candidates;
    bool timedOut = false;
    bool protocolError = false;
    int64_t ipcElapsedUs = 0;
};

class TestIpcClient {
public:
    bool Connect() {
        unique_handle mapping(OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, TEST_IPC_MAPPING));
        if (!mapping.valid()) return false;
        void* view = MapViewOfFile(mapping.get(), FILE_MAP_ALL_ACCESS, 0, 0, 0);
        if (!view) return false;
        unique_handle query(OpenEventW(EVENT_MODIFY_STATE, FALSE, TEST_IPC_EVT_QUERY));
        unique_handle reply(OpenEventW(SYNCHRONIZE, FALSE, TEST_IPC_EVT_REPLY));
        unique_handle mutex(OpenMutexW(SYNCHRONIZE, FALSE, TEST_IPC_MUTEX));
        if (!query.valid() || !reply.valid()) {
            UnmapViewOfFile(view);
            return false;
        }
        m_mapping = std::move(mapping);
        m_view.reset(view);
        m_hEvtQuery = std::move(query);
        m_hEvtReply = std::move(reply);
        m_hMutex = std::move(mutex);
        return true;
    }

    void Disconnect() {
        if (m_view) {
            IpcHeader* hdr = ipcHeader(m_view.get());
            hdr->status = IPC_STATUS_IDLE;
        }
        m_hMutex.reset();
        m_hEvtQuery.reset();
        m_hEvtReply.reset();
        m_view.reset();
        m_mapping.reset();
    }

    bool Lock() {
        if (!m_hMutex.valid()) return true;
        const DWORD wait = WaitForSingleObject(m_hMutex.get(), IPC_QUERY_TIMEOUT_MS);
        return wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
    }

    void Unlock() {
        if (m_hMutex.valid()) ReleaseMutex(m_hMutex.get());
    }
    LegacyReply QueryLegacy(const std::string& pinyin,
                            IpcQueryMode mode = IPC_QUERY_MODE_LOOKUP,
                            bool mixed = false,
                            uint32_t scheme = IPC_SCHEME_FULL_PINYIN,
                            const std::string& rawKey = {},
                            uint32_t abi = IPC_PROTOCOL_ABI_VERSION) {
        LegacyReply out;
        if (!m_view || pinyin.empty()) return out;
        std::string payload = pinyin;
        if (mixed) {
            payload.push_back('\0');
            payload += rawKey;
        }
        if (payload.size() >= IPC_MAX_INPUT_LEN) return out;
        if (!Lock()) {
            out.timedOut = true;
            return out;
        }
        void* base = m_view.get();
        IpcHeader* hdr = ipcHeader(base);
        if (hdr->status != IPC_STATUS_IDLE && hdr->status != IPC_STATUS_REPLY_READY) {
            Unlock();
            return out;
        }
        char* input = ipcInputBuf(base);
        std::memcpy(input, payload.data(), payload.size());
        input[payload.size()] = '\0';
        hdr->input_len = static_cast<uint32_t>(payload.size() + 1);
        hdr->output_count = 0;
        hdr->output_total = 0;
        hdr->error_code = IPC_ERROR_NONE;
        for (uint32_t& value : hdr->reserved) value = 0;
        hdr->reserved[0] = static_cast<uint32_t>(mode);
        hdr->reserved[1] = mixed ? IPC_QUERY_FLAG_MIXED_CN_EN : 0;
        hdr->reserved[2] = scheme;
        hdr->reserved[3] = abi;
        MemoryBarrier();
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status),
                            IPC_STATUS_QUERY_PENDING);
        SetEvent(m_hEvtQuery.get());
        const DWORD wait = WaitForSingleObject(m_hEvtReply.get(), IPC_QUERY_TIMEOUT_MS);
        if (wait != WAIT_OBJECT_0) {
            out.timedOut = wait == WAIT_TIMEOUT;
            InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status), IPC_STATUS_IDLE);
            Unlock();
            return out;
        }
        out.status = static_cast<IpcStatus>(hdr->status);
        out.errorCode = hdr->error_code;
        out.capability = hdr->reserved[5];
        out.fingerprint = static_cast<uint64_t>(hdr->reserved[6]) |
            (static_cast<uint64_t>(hdr->reserved[7]) << 32);
        out.indexVersion = hdr->reserved[8];
        if (out.status == IPC_STATUS_REPLY_READY) {
            uint32_t count = hdr->output_count;
            if (count > IPC_MAX_CANDIDATES) count = IPC_MAX_CANDIDATES;
            IpcCandidate* candidates = ipcOutputBuf(base);
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t offset = candidates[i].word_offset;
                if (offset < IPC_STRING_AREA_OFFSET || offset >= IPC_MAPPING_SIZE) continue;
                const char* text = static_cast<const char*>(base) + offset;
                const size_t available = IPC_MAPPING_SIZE - offset;
                if (strnlen(text, available) >= available) continue;
                out.results.emplace_back(text, candidates[i].frequency);
            }
        }
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status), IPC_STATUS_IDLE);
        Unlock();
        return out;
    }

    MixedReply QueryMixed(const std::string& encoded,
                          uint32_t abi = IPC_PROTOCOL_ABI_VERSION) {
        MixedReply out;
        if (!m_view) return out;
        MixedInput parsed;
        if (!ParseMixedInput(encoded, &parsed)) return out;
        IpcMixedRequest request = {};
        request.magic = IPC_MIXED_REQUEST_MAGIC;
        request.version = IPC_MIXED_REQUEST_VERSION;
        request.header_size = sizeof(request);
        request.encoded_len = static_cast<uint32_t>(encoded.size());
        request.raw_len = static_cast<uint32_t>(parsed.raw.size());
        request.boundary_count = static_cast<uint32_t>(parsed.boundaries.size());
        if (encoded.size() + 1 > IPC_MIXED_REQUEST_DATA_SIZE) {
            out.protocolError = true;
            return out;
        }
        if (!Lock()) {
            out.timedOut = true;
            return out;
        }
        void* base = m_view.get();
        IpcHeader* hdr = ipcHeader(base);
        if (hdr->status != IPC_STATUS_IDLE && hdr->status != IPC_STATUS_REPLY_READY) {
            Unlock();
            return out;
        }
        std::memcpy(ipcMixedRequest(base), &request, sizeof(request));
        char* payload = ipcMixedRequestData(base);
        std::memcpy(payload, encoded.data(), encoded.size());
        payload[encoded.size()] = '\0';
        const uint32_t inputLen = static_cast<uint32_t>(sizeof(request) + encoded.size() + 1);
        hdr->input_len = inputLen;
        hdr->output_count = 0;
        hdr->output_total = 0;
        hdr->error_code = IPC_ERROR_NONE;
        for (uint32_t& value : hdr->reserved) value = 0;
        hdr->reserved[0] = IPC_QUERY_MODE_MIXED;
        hdr->reserved[1] = 0;
        hdr->reserved[2] = IPC_SCHEME_FULL_PINYIN;
        hdr->reserved[3] = abi;
        MemoryBarrier();
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status),
                            IPC_STATUS_QUERY_PENDING);
        SetEvent(m_hEvtQuery.get());
        const int64_t startUs = NowMicroseconds();
        const DWORD wait = WaitForSingleObject(m_hEvtReply.get(), IPC_QUERY_TIMEOUT_MS);
        out.ipcElapsedUs = NowMicroseconds() - startUs;
        if (wait != WAIT_OBJECT_0) {
            out.timedOut = wait == WAIT_TIMEOUT;
            InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status), IPC_STATUS_IDLE);
            Unlock();
            return out;
        }
        out.status = static_cast<IpcStatus>(hdr->status);
        out.errorCode = hdr->error_code;
        out.capability = hdr->reserved[5];
        out.fingerprint = static_cast<uint64_t>(hdr->reserved[6]) |
            (static_cast<uint64_t>(hdr->reserved[7]) << 32);
        out.indexVersion = hdr->reserved[8];
        IpcMixedReplyHeader header = {};
        std::memcpy(&header, ipcMixedReplyHeader(base), sizeof(header));
        out.mixedStatus = static_cast<MixedSearchStatus>(header.status);
        out.flags = header.flags;
        out.resultCount = header.result_count;
        out.outputTotal = header.output_total;
        out.bestRawEnd = header.best_raw_end;
        out.statesExpanded = header.states_expanded;
        out.beamPruned = header.beam_pruned;
        out.rawMatches = header.raw_matches;
        out.searchElapsedUs = header.search_elapsed_us;
        out.responseBytes = header.reserved[0];
        if (header.version != IPC_MIXED_REPLY_VERSION ||
            header.result_count != hdr->output_count ||
            header.output_total != hdr->output_total ||
            header.result_count > IPC_MAX_CANDIDATES) {
            out.protocolError = true;
        }
        const IpcMixedCandidate* candidates = ipcMixedOutputBuf(base);
        for (uint32_t i = 0; i < header.result_count && i < IPC_MAX_CANDIDATES; ++i) {
            const IpcMixedCandidate& source = candidates[i];
            auto readString = [&](uint32_t offset, std::string* text) -> bool {
                if (offset < IPC_MIXED_STRING_AREA_OFFSET || offset >= IPC_MAPPING_SIZE) {
                    return false;
                }
                const char* pointer = static_cast<const char*>(base) + offset;
                const size_t available = IPC_MAPPING_SIZE - offset;
                if (strnlen(pointer, available) >= available) return false;
                *text = pointer;
                return !text->empty();
            };
            MixedReply::Candidate candidate;
            if (!readString(source.word_offset, &candidate.word) ||
                !readString(source.canonical_offset, &candidate.canonical) ||
                !readString(source.canonical_syllables_offset, &candidate.syllables) ||
                source.raw_begin > source.raw_end ||
                source.raw_end > parsed.raw.size() ||
                (source.flags & IPC_MIXED_CANDIDATE_VALID) == 0) {
                out.protocolError = true;
                continue;
            }
            candidate.frequency = source.frequency;
            candidate.rawBegin = source.raw_begin;
            candidate.rawEnd = source.raw_end;
            candidate.syllableCount = source.syllable_count;
            candidate.tokenCount = source.token_count;
            candidate.initialCount = source.initial_count;
            candidate.kind = source.kind;
            candidate.flags = source.flags;
            out.candidates.push_back(std::move(candidate));
        }
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status), IPC_STATUS_IDLE);
        Unlock();
        return out;
    }
    struct RawTransportReply {
        IpcStatus status = IPC_STATUS_ERROR;
        uint32_t errorCode = IPC_ERROR_INTERNAL;
        uint32_t capability = 0;
        uint32_t mixedStatus = 0;
        uint32_t indexVersion = 0;
        uint64_t fingerprint = 0;
        bool timedOut = false;
        bool replyMagicOk = false;
        bool abiReplyOk = false;
    };

    RawTransportReply SendRaw(uint32_t mode, uint32_t abi,
                              const void* data, size_t length) {
        RawTransportReply out;
        if (!m_view || !data || length > IPC_MAX_INPUT_LEN) return out;
        if (!Lock()) {
            out.timedOut = true;
            return out;
        }
        void* base = m_view.get();
        IpcHeader* hdr = ipcHeader(base);
        if (hdr->status != IPC_STATUS_IDLE && hdr->status != IPC_STATUS_REPLY_READY) {
            Unlock();
            return out;
        }
        std::memcpy(ipcInputBuf(base), data, length);
        hdr->input_len = static_cast<uint32_t>(length);
        hdr->output_count = 0;
        hdr->output_total = 0;
        hdr->error_code = IPC_ERROR_NONE;
        for (uint32_t& value : hdr->reserved) value = 0;
        hdr->reserved[0] = mode;
        hdr->reserved[3] = abi;
        MemoryBarrier();
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status),
                            IPC_STATUS_QUERY_PENDING);
        SetEvent(m_hEvtQuery.get());
        const DWORD wait = WaitForSingleObject(m_hEvtReply.get(), IPC_QUERY_TIMEOUT_MS);
        if (wait != WAIT_OBJECT_0) {
            out.timedOut = wait == WAIT_TIMEOUT;
            InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status), IPC_STATUS_IDLE);
            Unlock();
            return out;
        }
        out.status = static_cast<IpcStatus>(hdr->status);
        out.errorCode = hdr->error_code;
        out.capability = hdr->reserved[5];
        out.fingerprint = static_cast<uint64_t>(hdr->reserved[6]) |
            (static_cast<uint64_t>(hdr->reserved[7]) << 32);
        out.indexVersion = hdr->reserved[8];
        out.mixedStatus = hdr->reserved[9];
        out.replyMagicOk = hdr->reserved[4] == IPC_PROTOCOL_ABI_REPLY_MAGIC;
        out.abiReplyOk = hdr->reserved[3] == IPC_PROTOCOL_ABI_VERSION;
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status), IPC_STATUS_IDLE);
        Unlock();
        return out;
    }

private:
    unique_handle m_mapping;
    scoped_unmap m_view;
    unique_handle m_hEvtQuery;
    unique_handle m_hEvtReply;
    unique_handle m_hMutex;
};
bool HasMixedCandidate(const pinyin_mixed::MixedSearchReply& reply,
                       const char* word,
                       const char* syllables,
                       uint16_t rawEnd) {
    auto matches = [&](const pinyin_mixed::MixedCandidateData& candidate) {
        return candidate.text == word &&
               candidate.canonical_syllables == syllables &&
               candidate.raw_end == rawEnd &&
               candidate.raw_begin == 0;
    };
    for (const auto& candidate : reply.full_candidates) if (matches(candidate)) return true;
    for (const auto& candidate : reply.prefix_candidates) if (matches(candidate)) return true;
    return false;
}

bool HasIpcCandidate(const MixedReply& reply,
                     const char* word,
                     const char* syllables,
                     uint16_t rawEnd) {
    for (const auto& candidate : reply.candidates) {
        if (candidate.word == word && candidate.syllables == syllables &&
            candidate.rawEnd == rawEnd && candidate.rawBegin == 0) {
            return true;
        }
    }
    return false;
}

bool RunDirectMatcherTests(const std::wstring& validDir) {
    MappedFile dictMap;
    if (!dictMap.Open(validDir + L"\\dict.bin")) {
        return Fail("cannot map fixture dict.bin");
    }
    BinaryDictReader dictReader;
    if (!dictReader.attach(const_cast<void*>(dictMap.view))) {
        return Fail("cannot attach fixture dict.bin");
    }
    pinyin_mixed::MixedServiceIndex index;
    std::string error;
    if (!index.initialize(validDir + L"\\dict_mixed.bin", dictMap.view,
                          dictMap.size, dictReader, &error)) {
        return Fail(("mixed service index attach failed: " + error).c_str());
    }
    if (!index.isAvailable() || index.indexVersion() != 1 ||
        index.generationFingerprint() !=
            pinyin_mixed::Fnv1a64(dictMap.view, static_cast<size_t>(dictMap.size))) {
        return Fail("mixed service index metadata mismatch");
    }
    {
        pinyin_mixed::MixedServiceIndex gated;
        std::string gatedError;
        const bool gatedLoaded = gated.initialize(
            validDir + L"\\dict_mixed.bin", dictMap.view, dictMap.size,
            dictReader, &gatedError, false);
        MixedInput gatedInput;
        const bool parsed = ParseMixedInput("xzai", &gatedInput);
        const pinyin_mixed::MixedSearchReply gatedReply =
            parsed ? gated.search(gatedInput, pinyin_mixed::MixedSearchOptions{})
                   : pinyin_mixed::MixedSearchReply{};
        if (gatedLoaded || gated.isAvailable() || gatedError.empty() ||
            gatedReply.status != MixedSearchStatus::Unsupported) {
            return Fail("MixedServiceIndex ignored manifest gating=false");
        }
    }
    {
        const std::wstring badVersionPath =
            validDir + L"\\dict_mixed_bad_version_test.bin";
        DeleteFileW(badVersionPath.c_str());
        bool wroteBadVersion = CopyFileW(
            (validDir + L"\\dict_mixed.bin").c_str(),
            badVersionPath.c_str(), FALSE) != FALSE;
        HANDLE file = wroteBadVersion
            ? CreateFileW(badVersionPath.c_str(), GENERIC_READ | GENERIC_WRITE,
                          0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)
            : INVALID_HANDLE_VALUE;
        if (file != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER position = {};
            position.QuadPart = offsetof(pinyin_mixed::MixedIndexHeader, format_version);
            const uint32_t unsupportedVersion =
                pinyin_mixed::kMixedIndexFormatVersion + 1u;
            DWORD written = 0;
            wroteBadVersion =
                SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != FALSE &&
                WriteFile(file, &unsupportedVersion, sizeof(unsupportedVersion),
                          &written, nullptr) != FALSE &&
                written == sizeof(unsupportedVersion);
            CloseHandle(file);
        } else {
            wroteBadVersion = false;
        }
        MappedFile badMap;
        pinyin_mixed::MixedServiceIndex badVersionIndex;
        std::string badVersionError;
        const bool loaded = wroteBadVersion &&
            badMap.Open(badVersionPath) &&
            badVersionIndex.initialize(
                badVersionPath, badMap.view, badMap.size, dictReader,
                &badVersionError, true);
        DeleteFileW(badVersionPath.c_str());
        if (!wroteBadVersion || loaded || badVersionIndex.isAvailable() ||
            badVersionError.empty()) {
            return Fail("incompatible mixed sidecar version was not rejected");
        }
    }

    auto search = [&](const std::string& encoded,
                      const pinyin_mixed::MixedSearchOptions& options =
                          pinyin_mixed::MixedSearchOptions{}) {
        MixedInput input;
        if (!ParseMixedInput(encoded, &input)) return pinyin_mixed::MixedSearchReply{};
        return index.search(input, options);
    };

    {
        const auto reply = search("xzai");
        if (!HasMixedCandidate(reply, "\u73b0\u5728", "xian+zai", 4)) {
            return Fail("direct mixed search missed xzai -> 现在");
        }
    }
    {
        const auto reply = search("xianzai");
        if (!HasMixedCandidate(reply, "现在", "xian+zai", 7)) {
            return Fail("direct mixed search missed xianzai -> 现在");
        }
        if (reply.status != MixedSearchStatus::Complete) {
            return Fail("full-pinyin xianzai did not complete within bounds");
        }
    }
    {
        const auto reply = search("xianz");
        if (!HasMixedCandidate(reply, "\u73b0\u5728", "xian+zai", 5)) {
            return Fail("direct mixed search missed xianz -> 现在");
        }
    }
    {
        const auto reply = search("fgan");
        if (!HasMixedCandidate(reply, "\u53cd\u611f", "fan+gan", 4)) {
            return Fail("direct mixed search missed fgan -> 反感");
        }
        for (const auto& candidate : reply.full_candidates) {
            if (candidate.text == "\u65b9\u6848" && candidate.raw_end == 4) {
                return Fail("fgan incorrectly matched 方案(fang+an)");
            }
        }
    }
    {
        const auto reply = search("xian");
        if (!HasMixedCandidate(reply, "\u5148", "xian", 4) ||
            !HasMixedCandidate(reply, "\u897f\u5b89", "xi+an", 4)) {
            return Fail("xian did not preserve both xian and xi+an readings");
        }
    }
    {
        const auto reply = search("xi'an");
        if (!HasMixedCandidate(reply, "\u897f\u5b89", "xi+an", 4)) {
            return Fail("explicit xi'an boundary did not match 西安");
        }
        if (HasMixedCandidate(reply, "\u5148", "xian", 4)) {
            return Fail("explicit xi'an boundary allowed xian reading");
        }
    }
    {
        const auto reply = search("mingt");
        if (!HasMixedCandidate(reply, "\u660e\u5929", "ming+tian", 5)) {
            return Fail("direct mixed search missed mingt -> 明天");
        }
    }
    {
        const auto reply = search("meiy");
        if (!HasMixedCandidate(reply, "\u6ca1\u6709", "mei+you", 4)) {
            return Fail("direct mixed search missed meiy -> 没有");
        }
    }
    {
        const auto reply = search("xianzwobzd");
        if (!HasMixedCandidate(reply, "\u73b0\u5728\u6211\u4e0d\u77e5\u9053",
                               "xian+zai+wo+bu+zhi+dao", 10)) {
            return Fail("direct mixed search missed xianzwobzd sentence");
        }
    }
    {
        const auto reply = search("mingtwoxiangchimian");
        if (!HasMixedCandidate(reply, "\u660e\u5929\u6211\u60f3\u5403\u9762",
                               "ming+tian+wo+xiang+chi+mian", 19)) {
            return Fail("direct mixed search missed mingtwoxiangchimian sentence");
        }
    }
    {
        const auto reply = search("zuotianmeiyxiayu");
        if (!HasMixedCandidate(reply, "\u6628\u5929\u6ca1\u6709\u4e0b\u96e8",
                               "zuo+tian+mei+you+xia+yu", 16)) {
            return Fail("direct mixed search missed zuotianmeiyxiayu sentence");
        }
    }
    {
        const auto reply = search("laowangwsmxihuanlai");
        if (!HasMixedCandidate(reply, "\u8001\u738b\u4e3a\u4ec0\u4e48\u559c\u6b22\u6765",
                               "lao+wang+wei+shen+me+xi+huan+lai", 19)) {
            return Fail("direct mixed search missed laowangwsmxihuanlai sentence");
        }
    }

    {
        std::string longInput;
        while (longInput.size() < 100) longInput += "xianz";
        longInput.resize(100);
        const auto reply = search(longInput);
        if ((reply.status != MixedSearchStatus::Partial &&
             reply.status != MixedSearchStatus::Complete) ||
            (reply.flags & IPC_MIXED_REPLY_DEFERRED) != 0 ||
            reply.output_total == 0 ||
            reply.full_candidates.size() > 48 ||
            reply.prefix_candidates.size() > 48) {
            return Fail("100-character input was not searched within the 128-byte limit");
        }
        const std::string oversized(129, 'x');
        const auto deferred = search(oversized);
        if (deferred.status != MixedSearchStatus::Deferred ||
            (deferred.flags & IPC_MIXED_REPLY_DEFERRED) == 0) {
            return Fail("129-character input was not explicitly Deferred");
        }
    }
    {
        pinyin_mixed::MixedSearchOptions options;
        options.max_total_states = 1;
        options.enable_refinement = false;
        const auto reply = search("xianzai", options);
        if (reply.status != MixedSearchStatus::Partial ||
            (reply.flags & IPC_MIXED_REPLY_STATE_BUDGET_HIT) == 0) {
            return Fail("state budget exhaustion was not reported as Partial");
        }
    }
    {
        pinyin_mixed::MixedSearchOptions options;
        options.deadline_us = 0;
        options.hard_deadline_us = 0;
        options.enable_refinement = false;
        const auto reply = search("xianzai", options);
        if (reply.status != MixedSearchStatus::Partial ||
            (reply.flags & IPC_MIXED_REPLY_DEADLINE_HIT) == 0) {
            return Fail("deadline exhaustion was not reported as Partial");
        }
    }
    {
        MixedInput invalid;
        invalid.raw = "xian";
        invalid.boundaries = {0};
        const auto reply = index.search(invalid, pinyin_mixed::MixedSearchOptions{});
        if (reply.status != MixedSearchStatus::InvalidInput) {
            return Fail("invalid mixed input was not rejected");
        }
    }
    LOG("Direct matcher tests passed\n");
    return true;
}
struct LegacyBaseline {
    std::vector<std::pair<std::string, int>> lookup;
    std::vector<std::pair<std::string, int>> exact;
    std::vector<std::pair<std::string, int>> compose;
};

bool RunValidIpcTests(const std::wstring& validDir,
                      LegacyBaseline* baseline,
                      uint64_t dictFingerprint) {
    ServiceProcess service;
    if (!service.Start(validDir + L"\\dict.bin")) {
        return Fail("valid sidecar test service did not start");
    }
    TestIpcClient client;
    if (!client.Connect()) {
        return Fail("cannot connect to valid sidecar test service");
    }

    const auto lookup = client.QueryLegacy("nihao", IPC_QUERY_MODE_LOOKUP);
    const auto exact = client.QueryLegacy("xian", IPC_QUERY_MODE_EXACT);
    const auto compose = client.QueryLegacy("xianzai", IPC_QUERY_MODE_COMPOSE);
    if (lookup.status != IPC_STATUS_REPLY_READY || lookup.results.empty() ||
        exact.status != IPC_STATUS_REPLY_READY || exact.results.empty() ||
        compose.status != IPC_STATUS_REPLY_READY || compose.results.empty()) {
        client.Disconnect();
        return Fail("legacy mode 0/1/2 failed on valid service");
    }
    if ((lookup.capability & IPC_REPLY_CAP_MIXED_QUERY) == 0 ||
        lookup.fingerprint != dictFingerprint || lookup.indexVersion != 1) {
        client.Disconnect();
        return Fail("mode-3 capability/fingerprint not visible in legacy reply");
    }

    auto validMixed = [&](const char* encoded) {
        MixedReply reply = client.QueryMixed(encoded);
        if (reply.timedOut || reply.protocolError ||
            reply.status != IPC_STATUS_REPLY_READY || reply.errorCode != IPC_ERROR_NONE ||
            (reply.capability & IPC_REPLY_CAP_MIXED_QUERY) == 0 ||
            reply.fingerprint != dictFingerprint || reply.indexVersion != 1) {
            return MixedReply{};
        }
        return reply;
    };

    {
        const auto reply = validMixed("xzai");
        if (!HasIpcCandidate(reply, "\u73b0\u5728", "xian+zai", 4)) {
            client.Disconnect();
            return Fail("IPC xzai did not return 现在");
        }
    }
    {
        const auto reply = validMixed("xianzai");
        if (!HasIpcCandidate(reply, "\u73b0\u5728", "xian+zai", 7)) {
            client.Disconnect();
            return Fail("IPC xianzai did not return 现在");
        }
        if (reply.mixedStatus != MixedSearchStatus::Complete) {
            client.Disconnect();
            return Fail("IPC full-pinyin xianzai was not Complete");
        }
    }
    {
        const auto reply = validMixed("xianz");
        if (!HasIpcCandidate(reply, "\u73b0\u5728", "xian+zai", 5)) {
            client.Disconnect();
            return Fail("IPC xianz did not return 现在 with raw_end=5");
        }
    }
    {
        const auto reply = validMixed("fgan");
        if (!HasIpcCandidate(reply, "\u53cd\u611f", "fan+gan", 4)) {
            client.Disconnect();
            return Fail("IPC fgan did not return 反感");
        }
        for (const auto& candidate : reply.candidates) {
            if (candidate.word == "\u65b9\u6848" && candidate.rawEnd == 4) {
                client.Disconnect();
                return Fail("IPC fgan incorrectly returned 方案");
            }
        }
    }
    {
        const auto reply = validMixed("xi'an");
        if (!HasIpcCandidate(reply, "\u897f\u5b89", "xi+an", 4) ||
            HasIpcCandidate(reply, "\u5148", "xian", 4)) {
            client.Disconnect();
            return Fail("IPC explicit xi'an boundary leaked xian reading");
        }
    }
    {
        const auto reply = validMixed("xian");
        if (!HasIpcCandidate(reply, "\u5148", "xian", 4) ||
            !HasIpcCandidate(reply, "\u897f\u5b89", "xi+an", 4)) {
            client.Disconnect();
            return Fail("IPC xian lost one of xian/xi+an readings");
        }
    }
    {
        const auto reply = validMixed("mingt");
        if (!HasIpcCandidate(reply, "\u660e\u5929", "ming+tian", 5)) {
            client.Disconnect();
            return Fail("IPC mingt did not return 明天");
        }
    }
    {
        const auto reply = validMixed("meiy");
        if (!HasIpcCandidate(reply, "\u6ca1\u6709", "mei+you", 4)) {
            client.Disconnect();
            return Fail("IPC meiy did not return 没有");
        }
    }
    {
        const auto reply = validMixed("xianzwobzd");
        if (!HasIpcCandidate(reply, "\u73b0\u5728\u6211\u4e0d\u77e5\u9053",
                             "xian+zai+wo+bu+zhi+dao", 10)) {
            client.Disconnect();
            return Fail("IPC sentence xianzwobzd was not returned");
        }
    }
    {
        const auto reply = validMixed("mingtwoxiangchimian");
        if (!HasIpcCandidate(reply, "\u660e\u5929\u6211\u60f3\u5403\u9762",
                             "ming+tian+wo+xiang+chi+mian", 19)) {
            client.Disconnect();
            return Fail("IPC sentence mingtwoxiangchimian was not returned");
        }
    }
    {
        const std::string longInput(100, 'x');
        const auto reply = client.QueryMixed(longInput);
        if (reply.timedOut || reply.status != IPC_STATUS_REPLY_READY ||
            reply.errorCode != IPC_ERROR_NONE ||
            (reply.mixedStatus != MixedSearchStatus::Partial &&
             reply.mixedStatus != MixedSearchStatus::Complete) ||
            (reply.flags & IPC_MIXED_REPLY_DEFERRED) != 0 ||
            reply.candidates.size() > IPC_MAX_CANDIDATES) {
            client.Disconnect();
            return Fail("100-character IPC input was not searched within the 128-byte limit");
        }
    }
    {
        IpcMixedRequest bad = {};
        bad.magic = 0;
        std::vector<uint8_t> buffer(sizeof(bad) + 5, 0);
        std::memcpy(buffer.data(), &bad, sizeof(bad));
        std::memcpy(buffer.data() + sizeof(bad), "xian", 4);
        const auto reply = client.SendRaw(IPC_QUERY_MODE_MIXED,
                                          IPC_PROTOCOL_ABI_VERSION,
                                          buffer.data(), buffer.size());
        if (reply.status != IPC_STATUS_ERROR ||
            reply.errorCode != IPC_ERROR_INVALID_MIXED_REQUEST ||
            !reply.replyMagicOk || !reply.abiReplyOk) {
            client.Disconnect();
            return Fail("malformed mode-3 request was not rejected cleanly");
        }
    }
    {
        const char payload[] = "nihao";
        const auto reply = client.SendRaw(99, IPC_PROTOCOL_ABI_VERSION,
                                          payload, sizeof(payload));
        if (reply.status != IPC_STATUS_ERROR ||
            reply.errorCode != IPC_ERROR_UNSUPPORTED_MODE ||
            (reply.capability & IPC_REPLY_CAP_MIXED_QUERY) == 0) {
            client.Disconnect();
            return Fail("unknown query mode did not return unsupported-mode error");
        }
    }
    {
        IpcMixedRequest request = {};
        request.magic = IPC_MIXED_REQUEST_MAGIC;
        request.version = IPC_MIXED_REQUEST_VERSION;
        request.header_size = sizeof(request);
        request.encoded_len = 4;
        request.raw_len = 4;
        std::vector<uint8_t> buffer(sizeof(request) + 5, 0);
        std::memcpy(buffer.data(), &request, sizeof(request));
        std::memcpy(buffer.data() + sizeof(request), "xzai", 4);
        const auto reply = client.SendRaw(IPC_QUERY_MODE_MIXED, 0,
                                          buffer.data(), buffer.size());
        if (reply.status != IPC_STATUS_ERROR ||
            reply.errorCode != IPC_ERROR_PROTOCOL_MISMATCH) {
            client.Disconnect();
            return Fail("mode-3 ABI mismatch was not rejected");
        }
    }

    if (baseline) {
        baseline->lookup = lookup.results;
        baseline->exact = exact.results;
        baseline->compose = compose.results;
    }
    client.Disconnect();
    service.Stop();
    LOG("Valid service mode 0/1/2 + mode 3 IPC tests passed\n");
    return true;
}
bool RunDegradedIpcTests(const std::wstring& directory,
                         const char* label,
                         const LegacyBaseline& baseline,
                         uint64_t dictFingerprint) {
    ServiceProcess service;
    if (!service.Start(directory + L"\\dict.bin")) {
        return Fail((std::string(label) + " service did not start").c_str());
    }
    TestIpcClient client;
    if (!client.Connect()) {
        return Fail((std::string(label) + " client could not connect").c_str());
    }
    const auto lookup = client.QueryLegacy("nihao", IPC_QUERY_MODE_LOOKUP);
    const auto exact = client.QueryLegacy("xian", IPC_QUERY_MODE_EXACT);
    const auto compose = client.QueryLegacy("xianzai", IPC_QUERY_MODE_COMPOSE);
    if (lookup.status != IPC_STATUS_REPLY_READY ||
        exact.status != IPC_STATUS_REPLY_READY ||
        compose.status != IPC_STATUS_REPLY_READY ||
        lookup.results != baseline.lookup ||
        exact.results != baseline.exact ||
        compose.results != baseline.compose) {
        client.Disconnect();
        return Fail((std::string(label) + " changed legacy mode 0/1/2 results").c_str());
    }
    if ((lookup.capability & IPC_REPLY_CAP_MIXED_QUERY) != 0 ||
        lookup.indexVersion != 0 || lookup.fingerprint != dictFingerprint) {
        client.Disconnect();
        return Fail((std::string(label) + " capability/fingerprint mismatch").c_str());
    }

    const auto mixed = client.QueryMixed("xzai");
    if (mixed.timedOut || mixed.status != IPC_STATUS_ERROR ||
        mixed.errorCode != IPC_ERROR_MIXED_UNAVAILABLE ||
        mixed.mixedStatus != MixedSearchStatus::Unsupported ||
        (mixed.capability & IPC_REPLY_CAP_MIXED_QUERY) != 0 ||
        mixed.indexVersion != 0 || !mixed.candidates.empty()) {
        client.Disconnect();
        return Fail((std::string(label) + " mode 3 did not report Unsupported").c_str());
    }
    client.Disconnect();
    service.Stop();
    LOG("Degraded service test passed: %s\n", label);
    return true;
}

bool RunIpcClientRecoveryTests(const std::wstring& directory) {
    const std::wstring dictPath = directory + L"\\dict.bin";

    {
        ServiceProcess service;
        if (!service.Start(dictPath, 80)) {
            return Fail("delayed Service did not start for IpcClient late-reply test");
        }
        IpcClient client(TestEndpoint());
        if (!client.connect()) {
            service.Stop();
            return Fail("IpcClient could not connect to delayed test Service");
        }
        if (client.query("xianzai").empty() || !client.mixedQuerySupported()) {
            client.disconnect();
            service.Stop();
            return Fail("IpcClient legacy probe did not record mixed capability");
        }
        const MixedPinyinReply timedOut = client.queryMixed("xzai", 0, 50);
        if (timedOut.transport != MixedQueryTransport::Timeout ||
            !timedOut.ipc_sent ||
            client.connectionState() != IpcConnectionState::Pending ||
            !client.hasPendingReply()) {
            client.disconnect();
            service.Stop();
            return Fail("IpcClient mode-3 timeout did not enter Pending");
        }
        const MixedPinyinReply busy = client.queryMixed("mtian", 0, 50);
        if (busy.transport != MixedQueryTransport::Busy ||
            client.connectionState() != IpcConnectionState::Pending) {
            client.disconnect();
            service.Stop();
            return Fail("IpcClient did not reject a second request while Pending");
        }
        Sleep(45);
        const auto legacyAfterLate = client.query("xianzai");
        if (legacyAfterLate.empty() || !client.lastQuerySucceeded() ||
            client.connectionState() != IpcConnectionState::Ready ||
            client.hasPendingReply() || client.staleRepliesDrained() < 1 ||
            client.recoveryAttempts() != 0) {
            client.disconnect();
            service.Stop();
            return Fail("IpcClient did not drain the late mode-3 reply before reuse");
        }
        client.disconnect();
        service.Stop();
    }

    {
        ServiceProcess service;
        if (!service.Start(dictPath, 200)) {
            return Fail("long-delay Service did not start for IpcClient crash test");
        }
        IpcClient client(TestEndpoint());
        if (!client.connect()) {
            service.Stop();
            return Fail("IpcClient could not connect for Service crash test");
        }
        if (client.query("xianzai").empty() || !client.mixedQuerySupported()) {
            client.disconnect();
            service.Stop();
            return Fail("IpcClient crash-test probe did not record mixed capability");
        }
        const MixedPinyinReply timedOut = client.queryMixed("xzai", 0, 50);
        if (timedOut.transport != MixedQueryTransport::Timeout ||
            !client.hasPendingReply()) {
            client.disconnect();
            service.Stop();
            return Fail("IpcClient crash-test mode-3 request did not time out");
        }

        service.KillNow();
        Sleep(180);
        const auto whileDown = client.query("xianzai");
        if (!whileDown.empty() || !client.lastQueryBusy() ||
            client.connectionState() != IpcConnectionState::Recovering ||
            client.recoveryAttempts() < 1) {
            client.disconnect();
            service.Stop();
            return Fail("IpcClient did not enter Recovering after Service crash");
        }

        if (!service.Start(dictPath, 0)) {
            client.disconnect();
            return Fail("replacement Service did not start after crash");
        }
        const auto recovered = client.query("xianzai");
        if (recovered.empty() || !client.lastQuerySucceeded() ||
            client.connectionState() != IpcConnectionState::Ready ||
            client.recoverySuccesses() < 1 ||
            !client.mixedQuerySupported()) {
            client.disconnect();
            service.Stop();
            return Fail("IpcClient did not reconnect after Service restart");
        }
        const MixedPinyinReply mixedAfterRestart = client.queryMixed("xzai", 0, 50);
        if (mixedAfterRestart.transport != MixedQueryTransport::Ok ||
            !mixedAfterRestart.HasUsableSearch()) {
            client.disconnect();
            service.Stop();
            return Fail("IpcClient mode 3 did not recover after Service restart");
        }
        client.disconnect();
        service.Stop();
    }

    LOG("IpcClient mode-3 timeout/late-reply/crash-recovery tests passed\n");
    return true;
}

bool RunFixtureIpcTests() {
    wchar_t tempRoot[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tempRoot) == 0) return Fail("GetTempPathW failed");
    const std::wstring root = std::wstring(tempRoot) +
        L"pinyinime_mixed_ipc_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
        std::to_wstring(GetTickCount64());
    const std::wstring inputDir = root + L"\\cn_dicts";
    const std::wstring validDir = root + L"\\valid";
    const std::wstring missingDir = root + L"\\missing";
    const std::wstring corruptDir = root + L"\\corrupt";
    const std::wstring oldDir = root + L"\\old";
    if (!EnsureDirectory(root) || !EnsureDirectory(inputDir) ||
        !EnsureDirectory(validDir) || !EnsureDirectory(missingDir) ||
        !EnsureDirectory(corruptDir) || !EnsureDirectory(oldDir) ||
        !WriteFixture(inputDir)) {
        Fail("cannot create mixed IPC fixture directories");
        DeleteDirectoryFiles(root);
        return false;
    }

    const std::wstring compiler = ExecutableDirectory() + L"dict_compiler.exe";
    const std::wstring validDict = validDir + L"\\dict.bin";
    if (RunCompilerProcess(compiler, inputDir, validDict) != 0) {
        Fail("dict_compiler failed for mixed IPC fixture");
        DeleteDirectoryFiles(root);
        return false;
    }
    if (!CopyFileW(validDict.c_str(), (missingDir + L"\\dict.bin").c_str(), FALSE) ||
        !CopyFileW(validDict.c_str(), (oldDir + L"\\dict.bin").c_str(), FALSE) ||
        !CopyFileW(validDict.c_str(), (corruptDir + L"\\dict.bin").c_str(), FALSE)) {
        Fail("cannot prepare degraded dictionary copies");
        DeleteDirectoryFiles(root);
        return false;
    }
    WriteUtf8(corruptDir + L"\\dict_mixed.bin", "BROKEN");

    std::vector<uint8_t> dictBytes;
    if (!ReadFileBytes(validDict, &dictBytes)) {
        Fail("cannot read valid fixture dict.bin");
        DeleteDirectoryFiles(root);
        return false;
    }
    const uint64_t dictFingerprint =
        pinyin_mixed::Fnv1a64(dictBytes.data(), dictBytes.size());

    bool ok = RunDirectMatcherTests(validDir);
    if (ok) ok = RunIpcClientRecoveryTests(validDir);
    LegacyBaseline baseline;
    if (ok) ok = RunValidIpcTests(validDir, &baseline, dictFingerprint);
    if (ok) ok = RunDegradedIpcTests(missingDir, "missing sidecar", baseline, dictFingerprint);
    if (ok) ok = RunDegradedIpcTests(corruptDir, "corrupt sidecar", baseline, dictFingerprint);
    if (ok) ok = RunDegradedIpcTests(oldDir, "old dictionary without sidecar", baseline, dictFingerprint);
    DeleteDirectoryFiles(root);
    return ok;
}
std::wstring WidenArg(const char* arg) {
    if (!arg || !*arg) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, arg, -1, nullptr, 0);
    if (length <= 0) return {};
    std::wstring result(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, arg, -1, &result[0], length);
    return result;
}

double Percentile(std::vector<int64_t> values, double percent) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const double position = percent * static_cast<double>(values.size() - 1) / 100.0;
    const size_t low = static_cast<size_t>(position);
    const size_t high = (std::min)(low + 1, values.size() - 1);
    const double fraction = position - static_cast<double>(low);
    return static_cast<double>(values[low]) * (1.0 - fraction) +
           static_cast<double>(values[high]) * fraction;
}

bool RunPerformance(const std::string& dictArg,
                    const std::string& rawPath,
                    const std::string& summaryPath,
                    int iterations) {
    if (iterations < 1) iterations = 100;
    const std::wstring dictPath = WidenArg(dictArg.c_str());
    const std::wstring mixedPath = pinyin_mixed::DeriveMixedSidecarPath(dictPath);
    if (GetFileAttributesW(dictPath.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(mixedPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return Fail("performance dictionary or sidecar is missing");
    }
    ServiceProcess service;
    if (!service.Start(dictPath)) return Fail("performance test service did not start");
    TestIpcClient client;
    if (!client.Connect()) return Fail("performance test client could not connect");

    FILE* rawFile = nullptr;
    FILE* summaryFile = nullptr;
    fopen_s(&rawFile, rawPath.c_str(), "wb");
    fopen_s(&summaryFile, summaryPath.c_str(), "wb");
    if (!rawFile || !summaryFile) {
        if (rawFile) std::fclose(rawFile);
        if (summaryFile) std::fclose(summaryFile);
        client.Disconnect();
        return Fail("cannot create performance output files");
    }
    std::fprintf(rawFile,
        "length\titeration\tipc_us\tsearch_us\ttransport_status\tmixed_status\tflags\tstates\tbeam_pruned\traw_matches\tresult_count\toutput_total\tipc_bytes\n");
    std::fprintf(summaryFile,
        "length\titerations\tp50_ipc_us\tp95_ipc_us\tp99_ipc_us\tmax_ipc_us\t"
        "p50_search_us\tp95_search_us\tp99_search_us\tmax_search_us\t"
        "avg_states\tavg_beam_pruned\tavg_result_count\tmax_ipc_bytes\t"
        "complete\tpartial\tdeferred\tother\ttimeouts\n");

    const int lengths[] = {10, 20, 40, 60, 100};
    const char* seed = "xianzwobzd";
    bool noTimeouts = true;
    for (int length : lengths) {
        std::string input;
        while (static_cast<int>(input.size()) < length) input += seed;
        input.resize(static_cast<size_t>(length));
        for (int warm = 0; warm < 5; ++warm) {
            const MixedReply reply = client.QueryMixed(input);
            if (reply.timedOut) noTimeouts = false;
        }
        std::vector<int64_t> ipcSamples;
        std::vector<int64_t> searchSamples;
        std::vector<int64_t> stateSamples;
        std::vector<int64_t> beamSamples;
        std::vector<int64_t> resultSamples;
        std::vector<int64_t> ipcBytesSamples;
        int complete = 0, partial = 0, deferred = 0, other = 0, timeouts = 0;
        for (int i = 0; i < iterations; ++i) {
            const int64_t start = NowMicroseconds();
            const MixedReply reply = client.QueryMixed(input);
            const int64_t ipcUs = NowMicroseconds() - start;
            if (reply.timedOut) {
                ++timeouts;
                noTimeouts = false;
            }
            const uint32_t inputLen = static_cast<uint32_t>(
                sizeof(IpcMixedRequest) + input.size() + 1);
            const int64_t ipcBytes = static_cast<int64_t>(sizeof(IpcHeader)) +
                inputLen + reply.responseBytes;
            ipcSamples.push_back(ipcUs);
            searchSamples.push_back(static_cast<int64_t>(reply.searchElapsedUs));
            stateSamples.push_back(static_cast<int64_t>(reply.statesExpanded));
            beamSamples.push_back(static_cast<int64_t>(reply.beamPruned));
            resultSamples.push_back(static_cast<int64_t>(reply.resultCount));
            ipcBytesSamples.push_back(ipcBytes);
            if (reply.mixedStatus == MixedSearchStatus::Complete) ++complete;
            else if (reply.mixedStatus == MixedSearchStatus::Partial) ++partial;
            else if (reply.mixedStatus == MixedSearchStatus::Deferred) ++deferred;
            else ++other;
            const uint32_t transport = static_cast<uint32_t>(reply.status);
            const uint32_t mixed = static_cast<uint32_t>(reply.mixedStatus);
            std::fprintf(rawFile,
                "%d\t%d\t%lld\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%lld\n",
                length, i, static_cast<long long>(ipcUs), reply.searchElapsedUs,
                transport, mixed, reply.flags, reply.statesExpanded,
                reply.beamPruned, reply.rawMatches, reply.resultCount,
                reply.outputTotal, static_cast<long long>(ipcBytes));
        }
        auto average = [](const std::vector<int64_t>& values) {
            if (values.empty()) return 0.0;
            double sum = 0.0;
            for (int64_t value : values) sum += static_cast<double>(value);
            return sum / static_cast<double>(values.size());
        };
        std::fprintf(summaryFile,
            "%d\t%d\t%.1f\t%.1f\t%.1f\t%lld\t%.1f\t%.1f\t%.1f\t%lld\t"
            "%.2f\t%.2f\t%.2f\t%lld\t%d\t%d\t%d\t%d\t%d\n",
            length, iterations,
            Percentile(ipcSamples, 50), Percentile(ipcSamples, 95),
            Percentile(ipcSamples, 99),
            ipcSamples.empty() ? 0ll : *std::max_element(ipcSamples.begin(), ipcSamples.end()),
            Percentile(searchSamples, 50), Percentile(searchSamples, 95),
            Percentile(searchSamples, 99),
            searchSamples.empty() ? 0ll : *std::max_element(searchSamples.begin(), searchSamples.end()),
            average(stateSamples), average(beamSamples), average(resultSamples),
            ipcBytesSamples.empty() ? 0ll : *std::max_element(ipcBytesSamples.begin(), ipcBytesSamples.end()),
            complete, partial, deferred, other, timeouts);
        LOG("PERF len=%d ipc_p50=%.1f ipc_p95=%.1f ipc_max=%lld search_p50=%.1f search_p95=%.1f states_avg=%.1f results_avg=%.2f complete=%d partial=%d deferred=%d timeouts=%d\n",
            length, Percentile(ipcSamples, 50), Percentile(ipcSamples, 95),
            ipcSamples.empty() ? 0ll : *std::max_element(ipcSamples.begin(), ipcSamples.end()),
            Percentile(searchSamples, 50), Percentile(searchSamples, 95),
            average(stateSamples), average(resultSamples),
            complete, partial, deferred, timeouts);
    }
    std::fclose(rawFile);
    std::fclose(summaryFile);
    client.Disconnect();
    service.Stop();
    return noTimeouts;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 5 && std::string(argv[1]) == "--perf") {
        const int iterations = argc >= 6 ? std::atoi(argv[5]) : 100;
        if (!RunPerformance(argv[2], argv[3], argv[4], iterations)) return 1;
        LOG("Mixed IPC performance test passed\n");
        return 0;
    }
    if (argc != 1) {
        std::fprintf(stderr,
            "Usage: test_mixed_ipc [--perf <dict.bin> <raw.tsv> <summary.tsv> [iterations]]\n");
        return 1;
    }
    if (!RunFixtureIpcTests()) return 1;
    LOG("Mixed IPC test passed\n");
    return 0;
}