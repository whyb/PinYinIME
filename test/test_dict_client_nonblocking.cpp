// test/test_dict_client_nonblocking.cpp — activation, IPC payload safety and
// timeout recovery tests for DictClient/IpcClient.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../dll/dict_client.h"
#include "../dll/ipc_client.h"
#include "../shared/ipc_protocol.h"

namespace {

int g_failures = 0;

void Check(bool ok, const char* name) {
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++g_failures;
}

struct RequestRecord {
    uint32_t queryId = 0;
    uint32_t inputLen = 0;
    uint32_t mode = 0;
    uint32_t flags = 0;
    uint32_t scheme = 0;
    std::vector<uint8_t> payload;
};

class FakeIpcServer {
public:
    FakeIpcServer() {
        static std::atomic<uint32_t> nextId{0};
        const std::wstring suffix =
            std::to_wstring(GetCurrentProcessId()) + L"_" +
            std::to_wstring(nextId.fetch_add(1));
        m_endpoint.mapping = L"Local\\PinyinIME_T8_Mapping_" + suffix;
        m_endpoint.query_event = L"Local\\PinyinIME_T8_Query_" + suffix;
        m_endpoint.reply_event = L"Local\\PinyinIME_T8_Reply_" + suffix;
        m_endpoint.mutex = L"Local\\PinyinIME_T8_Mutex_" + suffix;
        m_endpoint.ready_event = L"Local\\PinyinIME_T8_Ready_" + suffix;
        m_endpoint.fallback_mapping = m_endpoint.mapping;
        m_endpoint.fallback_query_event = m_endpoint.query_event;
        m_endpoint.fallback_reply_event = m_endpoint.reply_event;
        m_endpoint.fallback_mutex = m_endpoint.mutex;
        m_endpoint.fallback_ready_event = m_endpoint.ready_event;
        m_stopName = L"Local\\PinyinIME_T8_Stop_" + suffix;
    }

    ~FakeIpcServer() { Stop(); }

    FakeIpcServer(const FakeIpcServer&) = delete;
    FakeIpcServer& operator=(const FakeIpcServer&) = delete;

    const IpcEndpoint& endpoint() const { return m_endpoint; }

    bool Start() {
        Stop();
        m_hQuery = CreateEventW(nullptr, FALSE, FALSE, m_endpoint.query_event.c_str());
        m_hReply = CreateEventW(nullptr, FALSE, FALSE, m_endpoint.reply_event.c_str());
        m_hMutex = CreateMutexW(nullptr, FALSE, m_endpoint.mutex.c_str());
        m_hReady = CreateEventW(nullptr, TRUE, FALSE, m_endpoint.ready_event.c_str());
        m_hStop = CreateEventW(nullptr, TRUE, FALSE, m_stopName.c_str());
        m_hMapping = CreateFileMappingW(
            INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, IPC_MAPPING_SIZE,
            m_endpoint.mapping.c_str());
        if (!m_hQuery || !m_hReply || !m_hMutex || !m_hReady || !m_hStop ||
            !m_hMapping) {
            Stop();
            return false;
        }
        m_view = MapViewOfFile(m_hMapping, FILE_MAP_ALL_ACCESS, 0, 0, 0);
        if (!m_view) {
            Stop();
            return false;
        }
        std::memset(m_view, 0, IPC_MAPPING_SIZE);
        IpcHeader* hdr = ipcHeader(m_view);
        hdr->query_id = 0;
        hdr->status = IPC_STATUS_IDLE;
        ResetEvent(m_hQuery);
        ResetEvent(m_hReply);
        ResetEvent(m_hStop);
        SetEvent(m_hReady);
        m_worker = std::thread([this] { WorkerLoop(); });
        return true;
    }

    void Stop() {
        if (m_worker.joinable()) {
            if (m_hStop) SetEvent(m_hStop);
            if (m_hQuery) SetEvent(m_hQuery);
            m_worker.join();
        }
        if (m_view) {
            UnmapViewOfFile(m_view);
            m_view = nullptr;
        }
        if (m_hMapping) { CloseHandle(m_hMapping); m_hMapping = nullptr; }
        if (m_hQuery) { CloseHandle(m_hQuery); m_hQuery = nullptr; }
        if (m_hReply) { CloseHandle(m_hReply); m_hReply = nullptr; }
        if (m_hMutex) { CloseHandle(m_hMutex); m_hMutex = nullptr; }
        if (m_hReady) { CloseHandle(m_hReady); m_hReady = nullptr; }
        if (m_hStop) { CloseHandle(m_hStop); m_hStop = nullptr; }
    }

    // Simulates a replacement Service reusing the same named objects while the
    // client still holds handles to the old channel.
    bool ResetChannelState() {
        if (m_worker.joinable()) {
            SetEvent(m_hStop);
            SetEvent(m_hQuery);
            m_worker.join();
        }
        std::memset(m_view, 0, IPC_MAPPING_SIZE);
        IpcHeader* hdr = ipcHeader(m_view);
        hdr->query_id = 0;
        hdr->status = IPC_STATUS_IDLE;
        ResetEvent(m_hQuery);
        ResetEvent(m_hReply);
        ResetEvent(m_hStop);
        SetEvent(m_hReady);
        m_worker = std::thread([this] { WorkerLoop(); });
        return m_view != nullptr;
    }

    void SetWriteOutput(bool enabled) { m_writeOutput.store(enabled); }
    void SetMode3DelayMs(uint32_t delayMs) { m_mode3DelayMs.store(delayMs); }
    void SetHangOnMode3(bool hang) { m_hangOnMode3.store(hang); }
    void SetNoClaimNoReply(bool enabled) { m_noClaimNoReply.store(enabled); }

    void ArmOutputSentinel(uint8_t value = 0xA5) {
        std::memset(static_cast<char*>(m_view) + IPC_OUTPUT_OFFSET,
                    value, IPC_MAPPING_SIZE - IPC_OUTPUT_OFFSET);
    }

    bool OutputSentinelIntact(uint8_t value = 0xA5) const {
        const unsigned char* p = static_cast<const unsigned char*>(m_view) +
                                 IPC_OUTPUT_OFFSET;
        for (uint32_t i = IPC_OUTPUT_OFFSET; i < IPC_MAPPING_SIZE; ++i) {
            if (*p++ != value) return false;
        }
        return true;
    }

    std::vector<uint8_t> Snapshot() const {
        return std::vector<uint8_t>(
            static_cast<const uint8_t*>(m_view),
            static_cast<const uint8_t*>(m_view) + IPC_MAPPING_SIZE);
    }

    bool MappingEquals(const std::vector<uint8_t>& expected) const {
        return expected.size() == IPC_MAPPING_SIZE &&
               std::memcmp(expected.data(), m_view, IPC_MAPPING_SIZE) == 0;
    }

    void ClearRequests() {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        m_requests.clear();
    }

    int RequestCount() const {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        return static_cast<int>(m_requests.size());
    }

    int MixedRequestCount() const {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        int count = 0;
        for (const auto& request : m_requests) {
            if (request.mode == IPC_QUERY_MODE_MIXED) ++count;
        }
        return count;
    }

    RequestRecord LastRequest() const {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        return m_requests.empty() ? RequestRecord{} : m_requests.back();
    }

private:
    static uint32_t ReadStatus(IpcHeader* hdr) {
        return static_cast<uint32_t>(InterlockedCompareExchange(
            reinterpret_cast<volatile LONG*>(&hdr->status), 0, 0));
    }

    void RecordRequest(void* base, uint32_t queryId, uint32_t inputLen,
                       uint32_t mode) {
        IpcHeader* hdr = ipcHeader(base);
        RequestRecord record;
        record.queryId = queryId;
        record.inputLen = inputLen;
        record.mode = mode;
        record.flags = hdr->reserved[1];
        record.scheme = hdr->reserved[2];
        const size_t safeLen = (std::min)(
            static_cast<size_t>(inputLen), static_cast<size_t>(IPC_MAX_INPUT_LEN));
        record.payload.resize(safeLen);
        if (safeLen > 0) {
            std::memcpy(record.payload.data(), ipcInputBuf(base), safeLen);
        }
        std::lock_guard<std::mutex> lock(m_recordMutex);
        m_requests.push_back(std::move(record));
    }

    void PublishLegacyReply(void* base, IpcHeader* hdr, uint32_t requestId) {
        uint32_t count = 0;
        if (m_writeOutput.load()) {
            char* destination = ipcStringArea(base);
            const char* input = ipcInputBuf(base);
            const size_t canonicalLen = strnlen(input, IPC_MAX_INPUT_LEN);
            std::string text = "resp:";
            text.append(input, (std::min)(canonicalLen, static_cast<size_t>(80)));
            if (text.size() + 1 <= IPC_STRING_AREA_SIZE) {
                std::memcpy(destination, text.c_str(), text.size() + 1);
                IpcCandidate* candidate = ipcOutputBuf(base);
                candidate[0].word_offset = IPC_STRING_AREA_OFFSET;
                candidate[0].frequency = 321;
                count = 1;
            }
        }
        if (hdr->query_id != requestId) {
            InterlockedCompareExchange(
                reinterpret_cast<volatile LONG*>(&hdr->status),
                IPC_STATUS_IDLE, IPC_STATUS_PROCESSING);
            return;
        }
        hdr->output_count = count;
        hdr->output_total = count;
        hdr->error_code = IPC_ERROR_NONE;
        hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
        hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
        hdr->reserved[5] = IPC_REPLY_CAP_MIXED_QUERY;
        hdr->reserved[6] = 0x55667788u;
        hdr->reserved[7] = 0x11223344u;
        hdr->reserved[8] = 1;
        if (InterlockedCompareExchange(
                reinterpret_cast<volatile LONG*>(&hdr->status),
                IPC_STATUS_REPLY_READY, IPC_STATUS_PROCESSING) ==
            IPC_STATUS_PROCESSING) {
            SetEvent(m_hReply);
        }
    }

    void PublishMixedReply(void* base, IpcHeader* hdr, uint32_t requestId) {
        if (hdr->query_id != requestId) {
            InterlockedCompareExchange(
                reinterpret_cast<volatile LONG*>(&hdr->status),
                IPC_STATUS_IDLE, IPC_STATUS_PROCESSING);
            return;
        }
        IpcMixedReplyHeader* header = ipcMixedReplyHeader(base);
        std::memset(header, 0, sizeof(*header));
        header->version = IPC_MIXED_REPLY_VERSION;
        header->status = static_cast<uint32_t>(MixedSearchStatus::Complete);
        header->flags = 0;
        header->result_count = 0;
        header->output_total = 0;
        header->best_raw_end = 0;
        header->reserved[0] = sizeof(IpcHeader) + sizeof(IpcMixedReplyHeader);
        header->reserved[1] = hdr->input_len;
        hdr->output_count = 0;
        hdr->output_total = 0;
        hdr->error_code = IPC_ERROR_NONE;
        hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
        hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
        hdr->reserved[5] = IPC_REPLY_CAP_MIXED_QUERY;
        hdr->reserved[6] = 0x55667788u;
        hdr->reserved[7] = 0x11223344u;
        hdr->reserved[8] = 1;
        hdr->reserved[9] = static_cast<uint32_t>(MixedSearchStatus::Complete);
        if (InterlockedCompareExchange(
                reinterpret_cast<volatile LONG*>(&hdr->status),
                IPC_STATUS_REPLY_READY, IPC_STATUS_PROCESSING) ==
            IPC_STATUS_PROCESSING) {
            SetEvent(m_hReply);
        }
    }

    void WorkerLoop() {
        HANDLE waits[2] = { m_hQuery, m_hStop };
        for (;;) {
            const DWORD wait = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (wait == WAIT_OBJECT_0 + 1) return;
            if (wait != WAIT_OBJECT_0) return;

            IpcHeader* hdr = ipcHeader(m_view);
            if (ReadStatus(hdr) != IPC_STATUS_QUERY_PENDING) continue;
            const uint32_t requestId = hdr->query_id;
            const uint32_t mode = hdr->reserved[0];
            const uint32_t inputLen = hdr->input_len;
            if (m_noClaimNoReply.load()) {
                RecordRequest(m_view, requestId, inputLen, mode);
                continue;
            }
            if (InterlockedCompareExchange(
                    reinterpret_cast<volatile LONG*>(&hdr->status),
                    IPC_STATUS_PROCESSING, IPC_STATUS_QUERY_PENDING) !=
                IPC_STATUS_QUERY_PENDING) {
                continue;
            }
            RecordRequest(m_view, requestId, inputLen, mode);

            if (mode == IPC_QUERY_MODE_MIXED && m_hangOnMode3.load()) {
                (void)WaitForSingleObject(m_hStop, INFINITE);
                return;
            }
            const uint32_t delayMs =
                (mode == IPC_QUERY_MODE_MIXED) ? m_mode3DelayMs.load() : 0;
            if (delayMs > 0) {
                if (WaitForSingleObject(m_hStop, delayMs) == WAIT_OBJECT_0) {
                    return;
                }
            }
            if (mode == IPC_QUERY_MODE_MIXED) {
                PublishMixedReply(m_view, hdr, requestId);
            } else {
                PublishLegacyReply(m_view, hdr, requestId);
            }
        }
    }

    IpcEndpoint m_endpoint;
    std::wstring m_stopName;
    HANDLE m_hMapping = nullptr;
    HANDLE m_hQuery = nullptr;
    HANDLE m_hReply = nullptr;
    HANDLE m_hMutex = nullptr;
    HANDLE m_hReady = nullptr;
    HANDLE m_hStop = nullptr;
    void* m_view = nullptr;
    std::thread m_worker;

    std::atomic<bool> m_writeOutput{true};
    std::atomic<bool> m_hangOnMode3{false};
    std::atomic<bool> m_noClaimNoReply{false};
    std::atomic<uint32_t> m_mode3DelayMs{0};
    mutable std::mutex m_recordMutex;
    std::vector<RequestRecord> m_requests;
};

std::string Repeat(char ch, size_t count) { return std::string(count, ch); }

bool RejectedWithoutWrite(IpcClient& client, FakeIpcServer& server,
                          const std::string& key, bool mixed,
                          const std::string& raw, const char* label) {
    server.ClearRequests();
    const std::vector<uint8_t> before = server.Snapshot();
    const auto result = client.query(key, IPC_QUERY_MODE_LOOKUP, mixed,
                                     IPC_SCHEME_FULL_PINYIN, raw);
    const bool ok = result.empty() &&
                    client.lastQueryRejectedTooLong() &&
                    !client.lastQueryBusy() &&
                    !client.lastQuerySucceeded() &&
                    server.RequestCount() == 0 &&
                    server.MappingEquals(before) &&
                    client.connectionState() == IpcConnectionState::Ready;
    Check(ok, label);
    return ok;
}

void RunH1PayloadSafetyTests() {
    std::printf("\n=== H1 IPC payload boundary tests ===\n");
    FakeIpcServer server;
    Check(server.Start(), "H1 fake server starts");
    server.SetWriteOutput(false);
    IpcClient client(server.endpoint());
    Check(client.connect(), "H1 client connects");
    Check(client.connectionState() == IpcConnectionState::Ready,
          "H1 client starts in Ready state");

    {
        server.ClearRequests();
        const auto before = server.Snapshot();
        const auto result = client.query("");
        Check(result.empty() && server.RequestCount() == 0 &&
                  !client.lastQueryRejectedTooLong() &&
                  server.MappingEquals(before),
              "empty input is ignored without touching IPC shared memory");
    }

    {
        server.ClearRequests();
        server.ArmOutputSentinel();
        const auto result = client.query("a");
        const RequestRecord request = server.LastRequest();
        Check(result.empty() && client.lastQuerySucceeded() &&
                  request.inputLen == 2 && request.payload.size() == 2 &&
                  request.payload[0] == 'a' && request.payload[1] == 0 &&
                  server.OutputSentinelIntact(),
              "minimum legal legacy input (1 byte + NUL) is unchanged");
    }

    {
        server.ClearRequests();
        server.ArmOutputSentinel();
        const std::string maximum = Repeat('a', IPC_MAX_INPUT_LEN - 1);
        const auto result = client.query(maximum);
        const RequestRecord request = server.LastRequest();
        Check(result.empty() && client.lastQuerySucceeded() &&
                  request.inputLen == IPC_MAX_INPUT_LEN &&
                  request.payload.size() == IPC_MAX_INPUT_LEN &&
                  request.payload.back() == 0 &&
                  client.connectionState() == IpcConnectionState::Ready,
              "maximum legal legacy payload (511 + NUL = 512) succeeds");
        Check(server.OutputSentinelIntact(),
              "maximum legal legacy payload does not write past input region");
    }

    {
        server.ClearRequests();
        server.ArmOutputSentinel();
        const auto result =
            client.query("a", IPC_QUERY_MODE_LOOKUP, true,
                         IPC_SCHEME_FULL_PINYIN, "");
        const RequestRecord request = server.LastRequest();
        Check(result.empty() && client.lastQuerySucceeded() &&
                  request.flags == IPC_QUERY_FLAG_MIXED_CN_EN &&
                  request.inputLen == 3 && request.payload.size() == 3 &&
                  request.payload[0] == 'a' && request.payload[1] == 0 &&
                  request.payload[2] == 0,
              "minimum mixedChineseEnglish payload (canonical + separator) is unchanged");
    }

    {
        server.ClearRequests();
        const auto result =
            client.query("a", IPC_QUERY_MODE_LOOKUP, true,
                         IPC_SCHEME_FULL_PINYIN, "raw");
        const RequestRecord request = server.LastRequest();
        const std::string bytes(request.payload.begin(), request.payload.end());
        Check(result.empty() && client.lastQuerySucceeded() &&
                  bytes == std::string("a\0raw\0", 6),
              "mixed payload preserves canonical + NUL + raw + final NUL");
    }

    {
        server.ClearRequests();
        server.ArmOutputSentinel();
        const std::string maximumMixed = Repeat('b', IPC_MAX_INPUT_LEN - 2);
        const auto result =
            client.query(maximumMixed, IPC_QUERY_MODE_LOOKUP, true,
                         IPC_SCHEME_FULL_PINYIN, "");
        const RequestRecord request = server.LastRequest();
        Check(result.empty() && client.lastQuerySucceeded() &&
                  request.inputLen == IPC_MAX_INPUT_LEN &&
                  request.payload.size() == IPC_MAX_INPUT_LEN &&
                  request.payload[IPC_MAX_INPUT_LEN - 2] == 0 &&
                  request.payload.back() == 0 &&
                  server.OutputSentinelIntact(),
              "maximum legal mixed payload (510 + separator + NUL = 512) succeeds");
    }

    {
        server.ClearRequests();
        server.ArmOutputSentinel();
        const std::string key(509, 'c');
        const auto result =
            client.query(key, IPC_QUERY_MODE_LOOKUP, true,
                         IPC_SCHEME_FULL_PINYIN, "r");
        const RequestRecord request = server.LastRequest();
        Check(result.empty() && client.lastQuerySucceeded() &&
                  request.inputLen == IPC_MAX_INPUT_LEN &&
                  request.payload[509] == 0 &&
                  request.payload[510] == 'r' &&
                  request.payload[511] == 0 &&
                  server.OutputSentinelIntact(),
              "mixed payload at exact 512-byte boundary keeps raw byte");
    }

    {
        // The UTF-8 text is 13 bytes (xian + 现在 + abc), not 9 chars. Pad by
        // bytes so canonical + separator + 1-byte raw occupies exactly 511.
        const std::string utf8 = std::string("xian") + "\xE7\x8E\xB0\xE5\x9C\xA8" + "abc";
        Check(utf8.size() == 13, "UTF-8 mixed test input is 13 encoded bytes");
        std::string exact = utf8 + Repeat('a', 509 - utf8.size());
        server.ClearRequests();
        server.ArmOutputSentinel();
        const auto accepted =
            client.query(exact, IPC_QUERY_MODE_LOOKUP, true,
                         IPC_SCHEME_FULL_PINYIN, "z");
        const RequestRecord request = server.LastRequest();
        Check(accepted.empty() && client.lastQuerySucceeded() &&
                  request.inputLen == IPC_MAX_INPUT_LEN &&
                  request.payload[511] == 0 && server.OutputSentinelIntact(),
              "UTF-8/English byte length at boundary is accepted");
        const std::string over = exact + "a";
        RejectedWithoutWrite(client, server, over, true, "z",
                             "UTF-8/English one byte over boundary is rejected without writing");
    }

    RejectedWithoutWrite(client, server, Repeat('x', IPC_MAX_INPUT_LEN), false, {},
                         "legacy payload one byte over 512 is rejected without writing");
    RejectedWithoutWrite(client, server, Repeat('x', IPC_MAX_INPUT_LEN - 1), true, "r",
                         "mixed payload one byte over 512 is rejected without writing");
    RejectedWithoutWrite(client, server, Repeat('x', IPC_MAX_INPUT_LEN), true, "",
                         "mixed canonical key without separator room is rejected");
    RejectedWithoutWrite(client, server, Repeat('x', 4096), true, Repeat('y', 4096),
                         "overlong mixed key/raw request is rejected without writing");
    RejectedWithoutWrite(client, server, Repeat('x', 1u << 20), false, {},
                         "malicious 1 MiB legacy input is rejected without writing");

    client.disconnect();
    Check(client.connectionState() == IpcConnectionState::Disconnected &&
              !client.isConnected(),
          "explicit disconnect returns client to Disconnected state");
    server.Stop();
}

void RunH2StateMachineTests() {
    std::printf("\n=== H2 timeout/recovery state-machine tests ===\n");

    {
        FakeIpcServer server;
        Check(server.Start(), "H2 normal server starts");
        server.SetWriteOutput(true);
        IpcClient client(server.endpoint());
        Check(client.connect(), "H2 normal client connects");
        const auto result = client.query("hello");
        Check(result.size() == 1 && result[0].first == "resp:hello" &&
                  client.connectionState() == IpcConnectionState::Ready,
              "normal IPC reply transitions Pending -> Ready");
        client.disconnect();
        server.Stop();
    }

    {
        FakeIpcServer server;
        Check(server.Start(), "mutex-lifecycle server starts");
        server.SetWriteOutput(true);
        std::atomic<bool> firstDone{false};
        std::atomic<bool> releaseFirst{false};
        std::atomic<bool> firstOk{false};
        std::thread first([&] {
            IpcClient client(server.endpoint());
            if (client.connect()) {
                const auto result = client.query("first");
                firstOk.store(result.size() == 1 && result[0].first == "resp:first");
                firstDone.store(true);
                while (!releaseFirst.load()) Sleep(1);
                client.disconnect();
            } else {
                firstDone.store(true);
            }
        });
        while (!firstDone.load()) Sleep(1);
        IpcClient second(server.endpoint());
        const bool secondConnected = second.connect();
        const auto secondResult = secondConnected ? second.query("second") : std::vector<std::pair<std::string, int>>{};
        const bool mutexReleased = firstOk.load() && secondConnected &&
                                   secondResult.size() == 1 &&
                                   secondResult[0].first == "resp:second";
        releaseFirst.store(true);
        first.join();
        second.disconnect();
        Check(mutexReleased,
              "cross-thread client mutex is actually released after a query");
        server.Stop();
    }

    {
        FakeIpcServer server;
        Check(server.Start(), "late-reply server starts");
        server.SetWriteOutput(true);
        server.SetMode3DelayMs(100);
        IpcClient client(server.endpoint());
        Check(client.connect(), "late-reply client connects");
        Check(client.query("probe").size() == 1 &&
                  client.serviceMetadataKnown() && client.mixedQuerySupported(),
              "legacy probe records mixed capability");

        const MixedPinyinReply timedOut = client.queryMixed("xzai", 0, 50);
        Check(timedOut.transport == MixedQueryTransport::Timeout &&
                  timedOut.ipc_sent &&
                  client.connectionState() == IpcConnectionState::Pending &&
                  client.hasPendingReply(),
              "mode-3 timeout enters Pending and retains request identity");

        const int mixedBefore = server.MixedRequestCount();
        const MixedPinyinReply busy = client.queryMixed("mtian", 0, 50);
        Check(busy.transport == MixedQueryTransport::Busy &&
                  server.MixedRequestCount() == mixedBefore &&
                  client.connectionState() == IpcConnectionState::Pending,
              "immediate mode-3 request is Busy and does not overwrite the in-flight channel");

        const auto blockedLegacy = client.query("xianzai");
        Check(blockedLegacy.empty() && client.lastQueryBusy() &&
                  server.MixedRequestCount() == mixedBefore &&
                  client.hasPendingReply(),
              "legacy request is blocked while the in-flight reply is unresolved");

        Sleep(80);
        const auto recovered = client.query("after");
        Check(recovered.size() == 1 && recovered[0].first == "resp:after" &&
                  client.connectionState() == IpcConnectionState::Ready &&
                  !client.hasPendingReply() &&
                  client.staleRepliesDrained() >= 1 &&
                  client.recoveryAttempts() == 0,
              "late mode-3 reply is drained and cannot masquerade as the next response");
        client.disconnect();
        server.Stop();
    }

    {
        FakeIpcServer server;
        Check(server.Start(), "same-channel restart server starts");
        server.SetWriteOutput(true);
        IpcClient client(server.endpoint());
        Check(client.connect(), "same-channel restart client connects");
        Check(client.query("probe").size() == 1,
              "same-channel restart probe succeeds");
        server.SetHangOnMode3(true);
        const MixedPinyinReply timedOut = client.queryMixed("xzai", 0, 50);
        Check(timedOut.transport == MixedQueryTransport::Timeout &&
                  client.connectionState() == IpcConnectionState::Pending,
              "hung mode-3 request times out into Pending");

        server.SetHangOnMode3(false);
        Check(server.ResetChannelState(),
              "replacement Service resets the same shared channel");
        const auto recovered = client.query("after-restart");
        Check(recovered.size() == 1 &&
                  recovered[0].first == "resp:after-restart" &&
                  client.connectionState() == IpcConnectionState::Ready &&
                  client.staleRepliesDrained() >= 1,
              "replacement Service query_id/status reset clears stale pending and recovers");
        const MixedPinyinReply mixed = client.queryMixed("xzai", 0, 50);
        Check(mixed.transport == MixedQueryTransport::Ok &&
                  mixed.status == MixedSearchStatus::Complete,
              "mode 3 works after same-channel Service replacement");
        client.disconnect();
        server.Stop();
    }

    {
        FakeIpcServer server;
        Check(server.Start(), "permanent-hang server starts");
        server.SetWriteOutput(true);
        IpcClient client(server.endpoint());
        Check(client.connect(), "permanent-hang client connects");
        Check(client.query("probe").size() == 1,
              "permanent-hang capability probe succeeds");
        server.SetHangOnMode3(true);
        const MixedPinyinReply timedOut = client.queryMixed("xzai", 0, 50);
        Check(timedOut.transport == MixedQueryTransport::Timeout &&
                  client.connectionState() == IpcConnectionState::Pending,
              "permanent no-reply request times out into Pending");

        Sleep(180);
        const auto firstRetry = client.query("still-hung-1");
        Check(firstRetry.empty() && client.lastQueryBusy() &&
                  client.connectionState() == IpcConnectionState::Recovering &&
                  client.recoveryAttempts() >= 1,
              "live but permanently hung Service is quarantined as Recovering, not permanent Pending");
        const MixedPinyinReply gated = client.queryMixed("mtian", 0, 50);
        Check(gated.transport == MixedQueryTransport::NotProbed &&
                  client.connectionState() == IpcConnectionState::Recovering,
              "mode 3 stays capability-gated while the hung channel is quarantined");
        Sleep(120);
        const auto secondRetry = client.query("still-hung-2");
        Check(secondRetry.empty() && client.lastQueryBusy() &&
                  client.connectionState() == IpcConnectionState::Recovering,
              "repeated requests keep attempting recovery instead of blocking inside Pending");

        server.SetHangOnMode3(false);
        Check(server.ResetChannelState(),
              "replacement Service replaces the permanently hung channel");
        const auto recovered = client.query("after-hang");
        Check(recovered.size() == 1 &&
                  recovered[0].first == "resp:after-hang" &&
                  client.connectionState() == IpcConnectionState::Ready &&
                  !client.hasPendingReply() &&
                  client.recoverySuccesses() >= 1,
              "normal query succeeds after the permanently hung Service is replaced");
        client.disconnect();
        server.Stop();
    }

    {
        FakeIpcServer server;
        Check(server.Start(), "exit/recovery server starts");
        server.SetWriteOutput(true);
        IpcClient client(server.endpoint());
        Check(client.connect(), "exit/recovery client connects");
        Check(client.query("probe").size() == 1,
              "exit/recovery capability probe succeeds");
        server.SetHangOnMode3(true);
        const MixedPinyinReply timedOut = client.queryMixed("xzai", 0, 50);
        Check(timedOut.transport == MixedQueryTransport::Timeout &&
                  client.hasPendingReply(),
              "mode 3 hangs and times out before Service exit");

        server.Stop();  // Service process exits; client keeps stale channel handles.
        Sleep(180);     // Exceed pending recovery grace.
        const auto whileDown = client.query("while-down");
        Check(whileDown.empty() && client.lastQueryBusy() &&
                  client.connectionState() == IpcConnectionState::Recovering &&
                  client.recoveryAttempts() >= 1,
              "Service exit during pending enters Recovering instead of permanent Busy");

        Check(server.Start(), "replacement Service starts after exit");
        server.SetWriteOutput(true);
        server.SetHangOnMode3(false);
        server.SetNoClaimNoReply(false);
        server.SetMode3DelayMs(0);
        server.ClearRequests();
        const MixedPinyinReply notProbed = client.queryMixed("xzai", 0, 50);
        Check(notProbed.transport == MixedQueryTransport::NotProbed &&
                  server.MixedRequestCount() == 0,
              "recovered channel requires a legacy capability probe before mode 3");
        const auto recovered = client.query("back");
        Check(recovered.size() == 1 && recovered[0].first == "resp:back" &&
                  client.connectionState() == IpcConnectionState::Ready &&
                  client.recoverySuccesses() >= 1 &&
                  client.serviceMetadataKnown() && client.mixedQuerySupported(),
              "next legacy query reconnects and re-probes capability");
        const MixedPinyinReply mixed = client.queryMixed("xzai", 0, 50);
        Check(mixed.transport == MixedQueryTransport::Ok &&
                  mixed.status == MixedSearchStatus::Complete,
              "mode 3 succeeds after Service exit and restart");
        client.disconnect();
        server.Stop();
    }

    {
        FakeIpcServer server;
        Check(server.Start(), "consecutive-timeout server starts");
        server.SetWriteOutput(true);
        server.SetNoClaimNoReply(true);
        IpcClient client(server.endpoint());
        Check(client.connect(), "consecutive-timeout client connects");
        bool allTimedOut = true;
        for (int i = 0; i < 3; ++i) {
            const auto result = client.query("slow");
            allTimedOut = allTimedOut && result.empty() &&
                          client.lastQueryTimedOut() &&
                          !client.lastQueryBusy() &&
                          !client.hasPendingReply();
        }
        Check(allTimedOut,
              "three unclaimed timeouts cancel cleanly without leaving pending state");

        server.SetNoClaimNoReply(false);
        const auto recovered = client.query("fourth");
        Check(recovered.size() == 1 &&
                  recovered[0].first == "resp:fourth" &&
                  client.connectionState() == IpcConnectionState::Ready &&
                  client.recoveryAttempts() >= 1 &&
                  client.recoverySuccesses() >= 1,
              "consecutive timeouts trigger reconnect and the next normal query succeeds");
        client.disconnect();
        server.Stop();
    }
}

void RunNonBlockingInitTest() {
    std::printf("=== DictClient non-blocking init test ===\n");
    DictClient client;
    const ULONGLONG start = GetTickCount64();
    client.init();
    const ULONGLONG elapsed = GetTickCount64() - start;
    client.shutdown();

    std::printf("DictClient::init elapsed=%llu ms connected=%s\n",
                static_cast<unsigned long long>(elapsed),
                client.isReady() ? "yes" : "no");
    Check(elapsed < 1000, "DictClient::init does not block activation thread");
}

}  // namespace

int main() {
    RunNonBlockingInitTest();
    RunH1PayloadSafetyTests();
    RunH2StateMachineTests();
    if (g_failures != 0) {
        std::fprintf(stderr, "FAIL: %d IPC hardening checks failed\n", g_failures);
        return 1;
    }
    std::printf("DictClient IPC hardening tests passed\n");
    return 0;
}
