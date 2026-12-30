// dll/ipc_client.h — DLL-side IPC client for communicating with DictService
//
// This client performs synchronous queries against the background dictionary
// service with a 50 ms total request budget. It supports the legacy text query
// modes (0/1/2) and the structured mixed-pinyin mode (3).
//
// THREADING:
//   This client is designed for use on the TSF key event thread.
//   It is not thread-safe; create one client per thread/process.
//
// CONNECTION CACHING:
//   Shared-memory and event handles are cached across queries. connect() is
//   fast after the first call.
//
// SANDBOX COMPATIBILITY:
//   The service creates objects with a low-integrity DACL and mandatory label.
//   This client uses OpenFileMappingW/OpenEventW/OpenMutexW and tries Global\
//   before Local\.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "../shared/ime_ipc.h"
#include "../shared/ipc_protocol.h"
#include "../shared/mixed_input.h"
#include "../shared/unique_handle.h"
#include "mixed_pinyin_types.h"

enum class IpcConnectionState : uint8_t {
    Disconnected = 0,
    Connecting = 1,
    Ready = 2,
    Pending = 3,
    Recovering = 4,
};

static_assert(IPC_MAX_INPUT_LEN >= 2,
              "IPC input region must hold at least one byte plus terminator");

struct IpcEndpoint {
    std::wstring mapping = PinyinIME_IPC_MAPPING;
    std::wstring query_event = PinyinIME_IPC_EVT_QUERY;
    std::wstring reply_event = PinyinIME_IPC_EVT_REPLY;
    std::wstring mutex = PinyinIME_IPC_MUTEX;
    std::wstring fallback_mapping = PinyinIME_IPC_MAPPING_FALLBACK;
    std::wstring fallback_query_event = PinyinIME_IPC_EVT_QUERY_FALLBACK;
    std::wstring fallback_reply_event = PinyinIME_IPC_EVT_REPLY_FALLBACK;
    std::wstring fallback_mutex = PinyinIME_IPC_MUTEX_FALLBACK;
    std::wstring ready_event = PinyinIME_SERVICE_READY_EVENT;
    std::wstring fallback_ready_event = PinyinIME_SERVICE_READY_EVENT_FALLBACK;
};

// Test harnesses may opt into the isolated Local\TestPinyinIME_* namespace
// without modifying production registration or touching the machine service.
inline IpcEndpoint ResolveDefaultIpcEndpoint() {
    IpcEndpoint endpoint;
    wchar_t flag[8] = {};
    const DWORD length = GetEnvironmentVariableW(
        L"PINYINIME_USE_TEST_IPC", flag, static_cast<DWORD>(std::size(flag)));
    if (length > 0 && length < std::size(flag) && flag[0] != L'0') {
        endpoint.mapping = L"Local\\TestPinyinIME_IpcChannel";
        endpoint.query_event = L"Local\\TestPinyinIME_EvtQuery";
        endpoint.reply_event = L"Local\\TestPinyinIME_EvtReply";
        endpoint.mutex = L"Local\\TestPinyinIME_IpcMutex";
        endpoint.fallback_mapping = endpoint.mapping;
        endpoint.fallback_query_event = endpoint.query_event;
        endpoint.fallback_reply_event = endpoint.reply_event;
        endpoint.fallback_mutex = endpoint.mutex;
        endpoint.ready_event = L"Local\\TestPinyinIME_ServiceReady";
        endpoint.fallback_ready_event = endpoint.ready_event;
    }
    return endpoint;
}

class IpcClient {
public:
    IpcClient() : m_endpoint(ResolveDefaultIpcEndpoint()) {}
    explicit IpcClient(const IpcEndpoint& endpoint) : m_endpoint(endpoint) {}

    ~IpcClient() {
        disconnect();
    }

    IpcClient(const IpcClient&) = delete;
    IpcClient& operator=(const IpcClient&) = delete;
    IpcClient(IpcClient&&) = default;
    IpcClient& operator=(IpcClient&&) = default;

    // Opens the shared-memory and event handles. Tries the primary namespace
    // first, then the fallback namespace. Subsequent calls are no-ops.
    bool connect() {
        if (m_connected) return true;
        m_state = IpcConnectionState::Connecting;

        IpcNamespace used = IpcNamespace::Global;
        if (TryAttach(&used)) {
            m_namespaceUsed = used;
            ClearServiceMetadata();
            ClearPendingReply();
            m_connected = true;
            m_consecutiveTimeouts = 0;
            m_mixedConsecutiveTimeouts = 0;
            m_recoveryRetryAt = 0;
            m_state = IpcConnectionState::Ready;
            return true;
        }
        m_state = IpcConnectionState::Disconnected;
        return false;
    }

    void disconnect() {
        ReleaseMutexHandle();
        CloseChannelHandles();
        m_connected = false;
        m_state = IpcConnectionState::Disconnected;
        m_consecutiveTimeouts = 0;
        m_mixedConsecutiveTimeouts = 0;
        m_lastQuerySucceeded = false;
        m_lastQueryBusy = false;
        m_lastQueryTimedOut = false;
        m_lastQueryProtocolError = false;
        m_lastQueryRejectedTooLong = false;
        m_lastMixedTransportOk = false;
        m_staleRepliesDrained = 0;
        m_recoveryAttempts = 0;
        m_recoverySuccesses = 0;
        m_recoveryRetryAt = 0;
        ClearPendingReply();
        ClearServiceMetadata();
    }

    bool isConnected() const { return m_connected; }
    IpcConnectionState connectionState() const { return m_state; }
    bool hasPendingReply() const { return m_pendingReply; }
    uint64_t staleRepliesDrained() const { return m_staleRepliesDrained; }
    uint64_t recoveryAttempts() const { return m_recoveryAttempts; }
    uint64_t recoverySuccesses() const { return m_recoverySuccesses; }

    // True only when the last legacy query received a valid service reply. An
    // empty result with a valid reply is distinguishable from timeout/failure.
    bool lastQuerySucceeded() const { return m_lastQuerySucceeded; }
    bool lastQueryBusy() const { return m_lastQueryBusy; }
    bool lastQueryTimedOut() const { return m_lastQueryTimedOut; }
    bool lastQueryProtocolError() const { return m_lastQueryProtocolError; }
    bool lastQueryRejectedTooLong() const { return m_lastQueryRejectedTooLong; }

    bool lastMixedTransportOk() const { return m_lastMixedTransportOk; }

    bool serviceMetadataKnown() const { return m_serviceMetadataKnown; }
    uint32_t serviceCapability() const { return m_serviceCapability; }
    uint64_t serviceGenerationFingerprint() const { return m_serviceFingerprint; }
    uint32_t mixedIndexVersion() const { return m_mixedIndexVersion; }
    bool mixedQuerySupported() const {
        return m_serviceMetadataKnown &&
               (m_serviceCapability & IPC_REPLY_CAP_MIXED_QUERY) != 0;
    }

    // Sends a legacy query string to the service. Mode 0/1/2 keep exactly the
    // old request/response layout. The total wait budget (mutex + reply) is
    // IPC_QUERY_TIMEOUT_MS. A request that does not fit IPC_MAX_INPUT_LEN is
    // rejected before touching the shared-memory channel.
    std::vector<std::pair<std::string, int>> query(
        const std::string& pinyin,
        IpcQueryMode mode = IPC_QUERY_MODE_LOOKUP,
        bool mixedChineseEnglish = false,
        uint32_t scheme = IPC_SCHEME_FULL_PINYIN,
        const std::string& rawSchemeKey = {},
        uint64_t professionalMask = 0) {
        std::vector<std::pair<std::string, int>> results;
        m_lastQuerySucceeded = false;
        m_lastQueryBusy = false;
        m_lastQueryTimedOut = false;
        m_lastQueryProtocolError = false;
        m_lastQueryRejectedTooLong = false;

        if (!m_connected || pinyin.empty()) return results;

        std::string payload;
        if (!BuildLegacyRequestPayload(pinyin, mixedChineseEnglish,
                                       rawSchemeKey, &payload)) {
            m_lastQueryRejectedTooLong = true;
            return results;
        }
        const size_t len = payload.size() + 1;
        if (len == 0 || len > IPC_MAX_INPUT_LEN) {
            m_lastQueryRejectedTooLong = true;
            return results;
        }

        const ULONGLONG deadline = GetTickCount64() + IPC_QUERY_TIMEOUT_MS;
        void* base = nullptr;
        IpcHeader* hdr = nullptr;
        uint32_t newId = 0;
        bool metadataInvalidated = false;
        if (!PrepareRequestChannel(deadline, &base, &hdr, &newId,
                                   &metadataInvalidated)) {
            m_lastQueryBusy = true;
            return results;
        }
        (void)metadataInvalidated;

        char* input = ipcInputBuf(base);
        std::memcpy(input, payload.data(), payload.size());
        input[payload.size()] = '\0';
        hdr->input_len = static_cast<uint32_t>(len);
        hdr->output_count = 0;
        hdr->output_total = 0;
        hdr->error_code = IPC_ERROR_NONE;
        std::memset(hdr->reserved, 0, sizeof(hdr->reserved));
        hdr->reserved[0] = static_cast<uint32_t>(mode);
        if (mixedChineseEnglish) hdr->reserved[1] |= IPC_QUERY_FLAG_MIXED_CN_EN;
        hdr->reserved[2] = scheme;
        hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
        ipcSetRequestProfessionalMask(hdr, professionalMask);

        if (!CommitChannelRequest(base, newId)) {
            m_lastQueryBusy = true;
            ReleaseMutexHandle();
            return results;
        }

        const DWORD remaining = RemainingBudgetMs(deadline);
        const DWORD waitResult = WaitForSingleObject(m_hEvtReply.get(), remaining);
        if (waitResult != WAIT_OBJECT_0) {
            MarkCurrentRequestTimedOut(base, newId, false);
            m_lastQueryTimedOut = (waitResult == WAIT_TIMEOUT);
            m_lastQueryBusy = !m_lastQueryTimedOut;
            ReleaseMutexHandle();
            return results;
        }

        const uint32_t replyStatus = ReadStatus(hdr);
        if (replyStatus != IPC_STATUS_REPLY_READY &&
            replyStatus != IPC_STATUS_ERROR) {
            MarkCurrentRequestTimedOut(base, newId, false);
            m_lastQueryBusy = true;
            ReleaseMutexHandle();
            return results;
        }

        m_consecutiveTimeouts = 0;
        const bool identityValid =
            hdr->query_id == newId &&
            hdr->reserved[3] == IPC_PROTOCOL_ABI_VERSION &&
            hdr->reserved[4] == IPC_PROTOCOL_ABI_REPLY_MAGIC;
        if (!identityValid) {
            ResetReplyStatus(hdr, replyStatus);
            if (hdr->reserved[3] != IPC_PROTOCOL_ABI_VERSION ||
                hdr->reserved[4] != IPC_PROTOCOL_ABI_REPLY_MAGIC) {
                m_consecutiveTimeouts = 3;
            }
            m_lastQueryProtocolError = true;
            ClearPendingReply();
            ReleaseMutexHandle();
            return results;
        }

        RecordServiceMetadata(hdr);
        ClearPendingReply();

        if (replyStatus == IPC_STATUS_REPLY_READY &&
            hdr->error_code == IPC_ERROR_NONE) {
            m_lastQuerySucceeded = true;
            uint32_t count = hdr->output_count;
            if (count > IPC_MAX_CANDIDATES) count = IPC_MAX_CANDIDATES;
            if (count > 0) {
                IpcCandidate* candidates = ipcOutputBuf(base);
                results.reserve(count);
                for (uint32_t i = 0; i < count; ++i) {
                    const uint32_t wordOff = candidates[i].word_offset;
                    if (wordOff < IPC_STRING_AREA_OFFSET ||
                        wordOff - IPC_STRING_AREA_OFFSET >= IPC_STRING_AREA_SIZE) {
                        continue;
                    }
                    const char* word = static_cast<const char*>(base) + wordOff;
                    const size_t available = IPC_MAPPING_SIZE - wordOff;
                    if (strnlen(word, available) >= available) continue;
                    results.emplace_back(std::string(word), candidates[i].frequency);
                }
            }
        }

        ResetReplyStatus(hdr, replyStatus);
        ReleaseMutexHandle();
        return results;
    }

    // Structured mode-3 mixed-pinyin query. Unlike query(), this method does
    // not touch the legacy m_lastQuerySucceeded state and never treats a
    // missing capability as "try anyway": an old Service must not receive
    // binary mode-3 payloads through its mode-0 parser.
    MixedPinyinReply queryMixed(const std::string& encoded,
                                uint32_t flags = 0,
                                DWORD timeoutMs = IPC_QUERY_TIMEOUT_MS) {
        MixedPinyinReply reply;
        m_lastMixedTransportOk = false;

        MixedInput input;
        std::string parseError;
        if (!ParseMixedInput(encoded, &input, &parseError)) {
            reply.transport = MixedQueryTransport::InvalidInput;
            reply.status = MixedSearchStatus::InvalidInput;
            reply.error_code = IPC_ERROR_INVALID_MIXED_REQUEST;
            return reply;
        }
        if ((flags & ~IPC_MIXED_REQUEST_FLAG_SUPPLEMENT) != 0 ||
            input.raw.size() > IPC_MAX_MIXED_RAW_LEN ||
            input.encoded.size() >= IPC_MIXED_REQUEST_DATA_SIZE) {
            reply.transport = MixedQueryTransport::LocalDeferred;
            reply.status = MixedSearchStatus::Deferred;
            reply.flags = IPC_MIXED_REPLY_DEFERRED;
            reply.error_code = IPC_ERROR_NONE;
            return reply;
        }
        if (!m_connected) {
            reply.transport = MixedQueryTransport::Disconnected;
            reply.error_code = IPC_ERROR_DICT_NOT_READY;
            return reply;
        }
        if (!m_serviceMetadataKnown) {
            reply.transport = MixedQueryTransport::NotProbed;
            reply.status = MixedSearchStatus::Unsupported;
            reply.error_code = IPC_ERROR_MIXED_UNAVAILABLE;
            return reply;
        }
        if (!mixedQuerySupported()) {
            reply.transport = MixedQueryTransport::Unsupported;
            reply.status = MixedSearchStatus::Unsupported;
            reply.error_code = IPC_ERROR_MIXED_UNAVAILABLE;
            reply.capability = m_serviceCapability;
            reply.generation_fingerprint = m_serviceFingerprint;
            reply.mixed_index_version = m_mixedIndexVersion;
            return reply;
        }

        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        void* base = nullptr;
        IpcHeader* hdr = nullptr;
        uint32_t newId = 0;
        bool metadataInvalidated = false;
        if (!PrepareRequestChannel(deadline, &base, &hdr, &newId,
                                   &metadataInvalidated)) {
            reply.transport = MixedQueryTransport::Busy;
            return reply;
        }
        if (metadataInvalidated || !m_serviceMetadataKnown ||
            !mixedQuerySupported()) {
            ReleaseMutexHandle();
            reply.transport = MixedQueryTransport::NotProbed;
            reply.status = MixedSearchStatus::Unsupported;
            reply.error_code = IPC_ERROR_MIXED_UNAVAILABLE;
            return reply;
        }

        const size_t requestInputLen =
            sizeof(IpcMixedRequest) + input.encoded.size() + 1;
        if (input.encoded.size() >= IPC_MIXED_REQUEST_DATA_SIZE ||
            requestInputLen > IPC_MAX_INPUT_LEN) {
            ReleaseMutexHandle();
            reply.transport = MixedQueryTransport::LocalDeferred;
            reply.status = MixedSearchStatus::Deferred;
            reply.flags = IPC_MIXED_REPLY_DEFERRED;
            reply.error_code = IPC_ERROR_NONE;
            return reply;
        }

        IpcMixedRequest request = {};
        request.magic = IPC_MIXED_REQUEST_MAGIC;
        request.version = IPC_MIXED_REQUEST_VERSION;
        request.header_size = sizeof(IpcMixedRequest);
        request.flags = flags;
        request.encoded_len = static_cast<uint32_t>(input.encoded.size());
        request.raw_len = static_cast<uint32_t>(input.raw.size());
        request.boundary_count = static_cast<uint32_t>(input.boundaries.size());
        std::memcpy(ipcMixedRequest(base), &request, sizeof(request));
        char* payload = ipcMixedRequestData(base);
        std::memcpy(payload, input.encoded.data(), input.encoded.size());
        payload[input.encoded.size()] = '\0';

        hdr->input_len = static_cast<uint32_t>(requestInputLen);
        hdr->output_count = 0;
        hdr->output_total = 0;
        hdr->error_code = IPC_ERROR_NONE;
        std::memset(hdr->reserved, 0, sizeof(hdr->reserved));
        hdr->reserved[0] = IPC_QUERY_MODE_MIXED;
        hdr->reserved[1] = 0;
        hdr->reserved[2] = IPC_SCHEME_FULL_PINYIN;
        hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;

        if (!CommitChannelRequest(base, newId)) {
            ReleaseMutexHandle();
            reply.transport = MixedQueryTransport::Busy;
            return reply;
        }
        reply.ipc_sent = true;

        const DWORD remaining = RemainingBudgetMs(deadline);
        const DWORD waitResult = WaitForSingleObject(m_hEvtReply.get(), remaining);
        if (waitResult != WAIT_OBJECT_0) {
            MarkCurrentRequestTimedOut(base, newId, true);
            reply.transport = (waitResult == WAIT_TIMEOUT)
                ? MixedQueryTransport::Timeout : MixedQueryTransport::Failed;
            return FinishMixedWithMutex(reply);
        }

        const uint32_t replyStatus = ReadStatus(hdr);
        if (replyStatus != IPC_STATUS_REPLY_READY &&
            replyStatus != IPC_STATUS_ERROR) {
            MarkCurrentRequestTimedOut(base, newId, true);
            reply.transport = MixedQueryTransport::ProtocolError;
            return FinishMixedWithMutex(reply);
        }

        if (hdr->query_id != newId ||
            hdr->reserved[3] != IPC_PROTOCOL_ABI_VERSION ||
            hdr->reserved[4] != IPC_PROTOCOL_ABI_REPLY_MAGIC) {
            ResetReplyStatus(hdr, replyStatus);
            ClearPendingReply();
            m_mixedConsecutiveTimeouts = 3;
            reply.transport = MixedQueryTransport::ProtocolError;
            reply.error_code = IPC_ERROR_PROTOCOL_MISMATCH;
            ReleaseMutexHandle();
            return reply;
        }

        RecordServiceMetadata(hdr);
        reply.capability = m_serviceCapability;
        reply.generation_fingerprint = m_serviceFingerprint;
        reply.mixed_index_version = m_mixedIndexVersion;
        reply.error_code = hdr->error_code;

        if ((m_serviceCapability & IPC_REPLY_CAP_MIXED_QUERY) == 0) {
            ResetReplyStatus(hdr, replyStatus);
            ClearPendingReply();
            m_mixedConsecutiveTimeouts = 0;
            reply.transport = MixedQueryTransport::Unsupported;
            reply.status = MixedSearchStatus::Unsupported;
            reply.error_code = IPC_ERROR_MIXED_UNAVAILABLE;
            ReleaseMutexHandle();
            return reply;
        }

        const IpcMixedReplyHeader* header = ipcMixedReplyHeader(base);
        const bool baseHeaderValid =
            header->version == IPC_MIXED_REPLY_VERSION &&
            header->result_count <= IPC_MAX_CANDIDATES &&
            header->result_count == hdr->output_count &&
            header->output_total == hdr->output_total &&
            header->best_raw_end <= input.raw.size();
        const bool statusKnown =
            header->status <= static_cast<uint32_t>(MixedSearchStatus::InvalidInput);
        if (replyStatus == IPC_STATUS_ERROR) {
            if (!baseHeaderValid || !statusKnown || header->result_count != 0) {
                ResetReplyStatus(hdr, replyStatus);
                ClearPendingReply();
                m_mixedConsecutiveTimeouts = 3;
                reply.transport = MixedQueryTransport::ProtocolError;
                reply.error_code = IPC_ERROR_PROTOCOL_MISMATCH;
                ReleaseMutexHandle();
                return reply;
            }
            reply.status = static_cast<MixedSearchStatus>(header->status);
            reply.flags = header->flags;
            reply.output_total = header->output_total;
            reply.best_raw_end = header->best_raw_end;
            reply.states_expanded = header->states_expanded;
            reply.beam_pruned = header->beam_pruned;
            reply.raw_matches = header->raw_matches;
            reply.search_elapsed_us = header->search_elapsed_us;
            reply.response_bytes = header->reserved[0];
            reply.transport = MixedQueryTransport::Ok;
            ResetReplyStatus(hdr, replyStatus);
            ClearPendingReply();
            m_mixedConsecutiveTimeouts = 0;
            m_lastMixedTransportOk = true;
            ReleaseMutexHandle();
            return reply;
        }

        const bool successHeaderValid =
            baseHeaderValid &&
            header->reserved[0] <= IPC_MAPPING_SIZE &&
            header->reserved[0] >= sizeof(IpcHeader) + sizeof(IpcMixedReplyHeader);
        if (!successHeaderValid || !statusKnown) {
            ResetReplyStatus(hdr, replyStatus);
            ClearPendingReply();
            m_mixedConsecutiveTimeouts = 3;
            reply.transport = MixedQueryTransport::ProtocolError;
            reply.error_code = IPC_ERROR_PROTOCOL_MISMATCH;
            ReleaseMutexHandle();
            return reply;
        }

        reply.status = static_cast<MixedSearchStatus>(header->status);
        reply.flags = header->flags;
        reply.output_total = header->output_total;
        reply.best_raw_end = header->best_raw_end;
        reply.states_expanded = header->states_expanded;
        reply.beam_pruned = header->beam_pruned;
        reply.raw_matches = header->raw_matches;
        reply.search_elapsed_us = header->search_elapsed_us;
        reply.response_bytes = header->reserved[0];

        if (hdr->error_code != IPC_ERROR_NONE ||
            (reply.status != MixedSearchStatus::Complete &&
             reply.status != MixedSearchStatus::Partial &&
             reply.status != MixedSearchStatus::Deferred) ||
            ((reply.flags & IPC_MIXED_REPLY_CANDIDATE_TRUNCATED) != 0 &&
             reply.status == MixedSearchStatus::Complete)) {
            ResetReplyStatus(hdr, replyStatus);
            ClearPendingReply();
            m_mixedConsecutiveTimeouts = 3;
            reply.transport = MixedQueryTransport::ProtocolError;
            reply.error_code = IPC_ERROR_PROTOCOL_MISMATCH;
            ReleaseMutexHandle();
            return reply;
        }

        bool candidatesValid = true;
        const IpcMixedCandidate* rawCandidates = ipcMixedOutputBuf(base);
        reply.candidates.reserve(header->result_count);
        for (uint32_t i = 0; i < header->result_count; ++i) {
            const IpcMixedCandidate& raw = rawCandidates[i];
            MixedPinyinCandidate candidate;
            if (!ReadMixedString(base, raw.word_offset, &candidate.word) ||
                !ReadMixedString(base, raw.canonical_offset, &candidate.canonical_key) ||
                !ReadMixedString(base, raw.canonical_syllables_offset,
                                 &candidate.canonical_syllables) ||
                !ValidateMixedCandidate(raw, candidate, input.raw.size())) {
                candidatesValid = false;
                break;
            }
            candidate.frequency = raw.frequency;
            candidate.raw_begin = raw.raw_begin;
            candidate.raw_end = raw.raw_end;
            candidate.syllable_count = raw.syllable_count;
            candidate.token_count = raw.token_count;
            candidate.initial_count = raw.initial_count;
            candidate.kind = raw.kind;
            candidate.flags = raw.flags;
            reply.candidates.push_back(std::move(candidate));
        }

        if (!candidatesValid) {
            reply.candidates.clear();
            reply.transport = MixedQueryTransport::ProtocolError;
            reply.error_code = IPC_ERROR_PROTOCOL_MISMATCH;
            ResetReplyStatus(hdr, replyStatus);
            ClearPendingReply();
            m_mixedConsecutiveTimeouts = 3;
            ReleaseMutexHandle();
            return reply;
        }

        reply.transport = MixedQueryTransport::Ok;
        ResetReplyStatus(hdr, replyStatus);
        ClearPendingReply();
        m_mixedConsecutiveTimeouts = 0;
        m_lastMixedTransportOk = true;
        ReleaseMutexHandle();
        return reply;
    }

    std::vector<std::pair<std::string, int>> compose(const std::string& pinyin) {
        return query(pinyin, IPC_QUERY_MODE_COMPOSE);
    }

    static bool isServiceReady() {
        return isServiceReady(ResolveDefaultIpcEndpoint());
    }

    static bool isServiceReady(const IpcEndpoint& endpoint) {
        unique_handle hReady(OpenEventW(SYNCHRONIZE, FALSE, endpoint.ready_event.c_str()));
        if (hReady.valid() && WaitForSingleObject(hReady.get(), 0) == WAIT_OBJECT_0) {
            return true;
        }
        unique_handle hFallback(
            OpenEventW(SYNCHRONIZE, FALSE, endpoint.fallback_ready_event.c_str()));
        return hFallback.valid() &&
               WaitForSingleObject(hFallback.get(), 0) == WAIT_OBJECT_0;
    }

    IpcNamespace getNamespaceUsed() const { return m_namespaceUsed; }

private:
    static uint32_t ReadStatus(IpcHeader* hdr) {
        return static_cast<uint32_t>(InterlockedCompareExchange(
            reinterpret_cast<volatile LONG*>(&hdr->status), 0, 0));
    }

    static DWORD RemainingBudgetMs(ULONGLONG deadline) {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) return 0;
        const ULONGLONG remaining = deadline - now;
        return remaining > 0xFFFFFFFFull
            ? 0xFFFFFFFFu : static_cast<DWORD>(remaining);
    }

    static bool ReadMixedString(void* base, uint32_t offset, std::string* out) {
        if (!out || offset < IPC_MIXED_STRING_AREA_OFFSET || offset >= IPC_MAPPING_SIZE) {
            return false;
        }
        const char* pointer = static_cast<const char*>(base) + offset;
        const size_t available = IPC_MAPPING_SIZE - offset;
        if (strnlen(pointer, available) >= available) return false;
        *out = pointer;
        return !out->empty();
    }

    static bool ValidateMixedCandidate(const IpcMixedCandidate& raw,
                                       const MixedPinyinCandidate& candidate,
                                       size_t raw_length) {
        if (raw.flags & 0x80u) return false;
        if ((raw.flags & IPC_MIXED_CANDIDATE_VALID) == 0) return false;
        if (raw.raw_begin > raw.raw_end || raw.raw_end > raw_length) return false;
        if (raw.kind > static_cast<uint8_t>(MixedCandidateKind::Prefix)) return false;
        if (raw.syllable_count == 0 || raw.token_count == 0) return false;

        auto lowercase_letters = [](const std::string& value) {
            if (value.empty()) return false;
            for (unsigned char ch : value) {
                if (ch < 'a' || ch > 'z') return false;
            }
            return true;
        };
        if (!lowercase_letters(candidate.canonical_key)) return false;

        size_t syllableCount = 1;
        size_t segmentStart = 0;
        for (size_t i = 0; i <= candidate.canonical_syllables.size(); ++i) {
            if (i == candidate.canonical_syllables.size() ||
                candidate.canonical_syllables[i] == '+') {
                if (i == segmentStart) return false;
                for (size_t j = segmentStart; j < i; ++j) {
                    const unsigned char ch =
                        static_cast<unsigned char>(candidate.canonical_syllables[j]);
                    if (ch < 'a' || ch > 'z') return false;
                }
                if (i < candidate.canonical_syllables.size()) {
                    ++syllableCount;
                    segmentStart = i + 1;
                }
            }
        }
        return syllableCount == raw.syllable_count;
    }

    void ClearServiceMetadata() {
        m_serviceMetadataKnown = false;
        m_serviceCapability = 0;
        m_serviceFingerprint = 0;
        m_mixedIndexVersion = 0;
    }

    void ClearPendingReply() {
        m_pendingReply = false;
        m_pendingQueryId = 0;
        m_pendingSince = 0;
        if (m_connected && m_state == IpcConnectionState::Pending) {
            m_state = IpcConnectionState::Ready;
        }
    }

    void RecordServiceMetadata(const IpcHeader* hdr) {
        m_serviceMetadataKnown = true;
        m_serviceCapability = hdr->reserved[5];
        m_serviceFingerprint =
            static_cast<uint64_t>(hdr->reserved[6]) |
            (static_cast<uint64_t>(hdr->reserved[7]) << 32);
        m_mixedIndexVersion = hdr->reserved[8];
    }

    static bool BuildLegacyRequestPayload(const std::string& pinyin,
                                          bool mixedChineseEnglish,
                                          const std::string& rawSchemeKey,
                                          std::string* payload) {
        if (!payload || pinyin.empty()) return false;
        constexpr size_t kMaxPayloadBytes =
            static_cast<size_t>(IPC_MAX_INPUT_LEN) - 1;
        if (pinyin.size() > kMaxPayloadBytes) return false;

        if (!mixedChineseEnglish) {
            *payload = pinyin;
            return payload->size() <= kMaxPayloadBytes;
        }

        // A mixed request is canonical + NUL separator + raw scheme key. The
        // final protocol terminator occupies the last byte of the 512-byte
        // input region, so the entire payload must remain <= 511 bytes.
        if (pinyin.size() >= kMaxPayloadBytes) return false;
        const size_t afterCanonical = kMaxPayloadBytes - pinyin.size();
        if (afterCanonical < 1) return false;
        const size_t rawBudget = afterCanonical - 1;
        if (rawSchemeKey.size() > rawBudget) return false;

        std::string built;
        built.reserve(pinyin.size() + 1 + rawSchemeKey.size());
        built.assign(pinyin);
        built.push_back('\0');
        built.append(rawSchemeKey);
        if (built.size() > kMaxPayloadBytes) return false;
        *payload = std::move(built);
        return true;
    }

    static uint32_t NextRequestId(IpcHeader* hdr) {
        for (;;) {
            const uint32_t id = static_cast<uint32_t>(
                InterlockedIncrement(reinterpret_cast<volatile LONG*>(&hdr->query_id)));
            if (id != 0) return id;
        }
    }

    bool TryAttach(IpcNamespace* namespaceUsed) {
        if (!namespaceUsed) return false;
        if (tryConnect(m_endpoint.mapping,
                       m_endpoint.query_event,
                       m_endpoint.reply_event,
                       m_endpoint.mutex)) {
            *namespaceUsed = IpcNamespace::Global;
            return true;
        }
        if (tryConnect(m_endpoint.fallback_mapping,
                       m_endpoint.fallback_query_event,
                       m_endpoint.fallback_reply_event,
                       m_endpoint.fallback_mutex)) {
            *namespaceUsed = IpcNamespace::Local;
            return true;
        }
        return false;
    }

    void CloseChannelHandles() {
        m_hIpcMutex.reset();
        m_ipcView.reset();
        m_ipcMapping.reset();
        m_hEvtQuery.reset();
        m_hEvtReply.reset();
        m_mutexHeld = false;
    }

    bool AcquireMutexUntil(ULONGLONG deadline) {
        if (!m_hIpcMutex.valid()) {
            m_mutexHeld = false;
            return true;
        }
        const DWORD waitResult = WaitForSingleObject(
            m_hIpcMutex.get(), RemainingBudgetMs(deadline));
        m_mutexHeld = (waitResult == WAIT_OBJECT_0 || waitResult == WAIT_ABANDONED);
        return m_mutexHeld;
    }

    void ReleaseMutexHandle() {
        if (m_hIpcMutex.valid() && m_mutexHeld) {
            ReleaseMutex(m_hIpcMutex.get());
        }
        m_mutexHeld = false;
    }

    enum class PendingResolution : uint8_t {
        Cleared,
        Busy,
        Reconnect,
    };

    PendingResolution ResolvePendingLocked(void* base, IpcHeader* hdr,
                                           bool* channelReset) {
        (void)base;
        if (channelReset) *channelReset = false;
        if (!m_pendingReply) return PendingResolution::Cleared;

        const DWORD signaled = WaitForSingleObject(m_hEvtReply.get(), 0);
        MemoryBarrier();
        const uint32_t currentId = hdr->query_id;
        const uint32_t status = ReadStatus(hdr);
        const bool terminal = status == IPC_STATUS_REPLY_READY ||
                              status == IPC_STATUS_ERROR;

        if (signaled == WAIT_OBJECT_0 && terminal) {
            if (!ResetReplyStatus(hdr, status)) {
                return PendingResolution::Busy;
            }
            if (currentId != m_pendingQueryId) {
                if (channelReset) *channelReset = true;
                ClearServiceMetadata();
            }
            ClearPendingReply();
            ++m_staleRepliesDrained;
            return PendingResolution::Cleared;
        }

        // IDLE with a different query id means either a new Service reset the
        // shared channel or another client has already moved it past our old
        // request. In both cases the old request can no longer publish.
        if (status == IPC_STATUS_IDLE && currentId != m_pendingQueryId) {
            if (channelReset) *channelReset = true;
            ClearServiceMetadata();
            ClearPendingReply();
            ++m_staleRepliesDrained;
            return PendingResolution::Cleared;
        }

        // Another client owns a newer in-flight request. Never overwrite it.
        if ((status == IPC_STATUS_QUERY_PENDING || status == IPC_STATUS_PROCESSING) &&
            currentId != m_pendingQueryId) {
            ClearPendingReply();
            return PendingResolution::Busy;
        }

        const ULONGLONG now = GetTickCount64();
        if (m_pendingSince == 0) m_pendingSince = now;
        const bool graceElapsed =
            now >= m_pendingSince &&
            now - m_pendingSince >= kPendingRecoveryGraceMs;
        if (!graceElapsed || now < m_recoveryRetryAt) {
            return PendingResolution::Busy;
        }
        return PendingResolution::Reconnect;
    }

    // Acquires the cross-process mutex and leaves the channel idle for a new
    // request. On return true the caller owns the mutex and must release it.
    bool PrepareRequestChannel(ULONGLONG deadline, void** baseOut,
                               IpcHeader** hdrOut, uint32_t* newIdOut,
                               bool* metadataInvalidated) {
        if (metadataInvalidated) *metadataInvalidated = false;
        if (!m_connected || !baseOut || !hdrOut || !newIdOut) return false;

        for (int attempt = 0; attempt < 2; ++attempt) {
            if (!m_ipcView.get()) {
                IpcNamespace used = IpcNamespace::Global;
                if (!TryAttach(&used)) {
                    m_state = IpcConnectionState::Recovering;
                    return false;
                }
                m_namespaceUsed = used;
                ClearServiceMetadata();
                if (metadataInvalidated) *metadataInvalidated = true;
                m_state = IpcConnectionState::Recovering;
            }

            if (!AcquireMutexUntil(deadline)) return false;
            void* base = m_ipcView.get();
            if (!base) {
                ReleaseMutexHandle();
                return false;
            }
            IpcHeader* hdr = ipcHeader(base);

            if (!m_pendingReply &&
                (m_consecutiveTimeouts >= 3 || m_mixedConsecutiveTimeouts >= 3)) {
                ReleaseMutexHandle();
                CloseChannelHandles();
                m_state = IpcConnectionState::Recovering;
                ++m_recoveryAttempts;
                m_consecutiveTimeouts = 0;
                m_mixedConsecutiveTimeouts = 0;
                m_recoveryRetryAt = GetTickCount64() + kRecoveryRetryIntervalMs;
                ClearServiceMetadata();
                if (metadataInvalidated) *metadataInvalidated = true;
                continue;
            }

            const bool wasRecovering =
                (m_state == IpcConnectionState::Recovering);
            bool channelReset = false;
            PendingResolution resolution =
                ResolvePendingLocked(base, hdr, &channelReset);
            if (resolution == PendingResolution::Busy) {
                ReleaseMutexHandle();
                return false;
            }
            if (resolution == PendingResolution::Reconnect) {
                ReleaseMutexHandle();
                CloseChannelHandles();
                m_state = IpcConnectionState::Recovering;
                ++m_recoveryAttempts;
                m_recoveryRetryAt = GetTickCount64() + kRecoveryRetryIntervalMs;
                ClearServiceMetadata();
                if (metadataInvalidated) *metadataInvalidated = true;
                continue;
            }
            if (channelReset) {
                ClearServiceMetadata();
                if (metadataInvalidated) *metadataInvalidated = true;
            }

            uint32_t status = ReadStatus(hdr);
            if (status == IPC_STATUS_REPLY_READY || status == IPC_STATUS_ERROR) {
                if (!ResetReplyStatus(hdr, status)) {
                    ReleaseMutexHandle();
                    return false;
                }
                status = ReadStatus(hdr);
            }
            if (status != IPC_STATUS_IDLE) {
                ReleaseMutexHandle();
                return false;
            }

            // The channel is idle and we hold the cross-process mutex. Drain
            // any stale auto-reset notifications before publishing a request.
            (void)WaitForSingleObject(m_hEvtReply.get(), 0);
            (void)ResetEvent(m_hEvtQuery.get());

            if (wasRecovering) ++m_recoverySuccesses;
            m_recoveryRetryAt = 0;
            m_state = IpcConnectionState::Ready;
            *baseOut = base;
            *hdrOut = hdr;
            *newIdOut = NextRequestId(hdr);
            return true;
        }
        return false;
    }

    bool CommitChannelRequest(void* base, uint32_t expectedId) {
        IpcHeader* hdr = ipcHeader(base);
        if (hdr->query_id != expectedId) return false;
        MemoryBarrier();
        const LONG previous = InterlockedCompareExchange(
            reinterpret_cast<volatile LONG*>(&hdr->status),
            IPC_STATUS_QUERY_PENDING, IPC_STATUS_IDLE);
        if (previous != IPC_STATUS_IDLE) return false;
        m_pendingReply = false;
        m_pendingQueryId = 0;
        m_pendingSince = 0;
        m_state = IpcConnectionState::Pending;
        SetEvent(m_hEvtQuery.get());
        return true;
    }

    bool ResetReplyStatus(IpcHeader* hdr, uint32_t replyStatus) {
        if (!hdr) return false;
        const LONG previous = InterlockedCompareExchange(
            reinterpret_cast<volatile LONG*>(&hdr->status),
            IPC_STATUS_IDLE, static_cast<LONG>(replyStatus));
        return previous == static_cast<LONG>(replyStatus);
    }

    void MarkCurrentRequestTimedOut(void* base, uint32_t requestId, bool mixed) {
        IpcHeader* hdr = ipcHeader(base);
        const LONG observed = InterlockedCompareExchange(
            reinterpret_cast<volatile LONG*>(&hdr->status),
            IPC_STATUS_IDLE, IPC_STATUS_QUERY_PENDING);
        bool keepPending = false;
        if (observed == IPC_STATUS_QUERY_PENDING) {
            // Canceled before the Service claimed the request.
        } else if (observed == IPC_STATUS_REPLY_READY ||
                   observed == IPC_STATUS_ERROR) {
            if (WaitForSingleObject(m_hEvtReply.get(), 0) != WAIT_OBJECT_0 ||
                !ResetReplyStatus(hdr, static_cast<uint32_t>(observed))) {
                keepPending = true;
            }
        } else if (observed == IPC_STATUS_IDLE ||
                   observed == IPC_STATUS_PROCESSING) {
            // Old Services use IDLE while still processing. New Services use
            // PROCESSING. Either way the old request can still publish later.
            keepPending = true;
        } else {
            keepPending = true;
        }

        if (keepPending) {
            m_pendingReply = true;
            m_pendingQueryId = requestId;
            m_pendingSince = GetTickCount64();
            m_recoveryRetryAt = 0;
            m_state = IpcConnectionState::Pending;
        } else {
            ClearPendingReply();
        }
        if (mixed) ++m_mixedConsecutiveTimeouts;
        else ++m_consecutiveTimeouts;
    }

    MixedPinyinReply FinishMixedWithMutex(MixedPinyinReply reply) {
        ReleaseMutexHandle();
        return reply;
    }

    bool tryConnect(const std::wstring& mappingName,
                    const std::wstring& queryEventName,
                    const std::wstring& replyEventName,
                    const std::wstring& mutexName) {
        unique_handle hMapping(OpenFileMappingW(
            FILE_MAP_ALL_ACCESS, FALSE, mappingName.c_str()));
        if (!hMapping.valid()) return false;

        void* view = MapViewOfFile(hMapping.get(), FILE_MAP_ALL_ACCESS, 0, 0, 0);
        if (!view) return false;

        unique_handle hQuery(OpenEventW(
            EVENT_MODIFY_STATE, FALSE, queryEventName.c_str()));
        unique_handle hReply(OpenEventW(
            SYNCHRONIZE, FALSE, replyEventName.c_str()));
        if (!hQuery.valid() || !hReply.valid()) {
            UnmapViewOfFile(view);
            return false;
        }

        unique_handle hMutex(OpenMutexW(
            SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, mutexName.c_str()));

        m_ipcView.reset(view);
        m_ipcMapping.reset(hMapping.release());
        m_hEvtQuery.reset(hQuery.release());
        m_hEvtReply.reset(hReply.release());
        m_hIpcMutex.reset(hMutex.release());
        return true;
    }

    IpcEndpoint m_endpoint;
    unique_handle m_ipcMapping;
    scoped_unmap m_ipcView;
    unique_handle m_hEvtQuery;
    unique_handle m_hEvtReply;
    unique_handle m_hIpcMutex;

    bool m_connected = false;
    IpcNamespace m_namespaceUsed = IpcNamespace::Global;
    IpcConnectionState m_state = IpcConnectionState::Disconnected;
    bool m_mutexHeld = false;

    bool m_lastQuerySucceeded = false;
    bool m_lastQueryBusy = false;
    bool m_lastQueryTimedOut = false;
    bool m_lastQueryProtocolError = false;
    bool m_lastQueryRejectedTooLong = false;
    bool m_lastMixedTransportOk = false;
    int m_consecutiveTimeouts = 0;
    int m_mixedConsecutiveTimeouts = 0;

    bool m_pendingReply = false;
    uint32_t m_pendingQueryId = 0;
    ULONGLONG m_pendingSince = 0;
    ULONGLONG m_recoveryRetryAt = 0;
    uint64_t m_staleRepliesDrained = 0;
    uint64_t m_recoveryAttempts = 0;
    uint64_t m_recoverySuccesses = 0;

    bool m_serviceMetadataKnown = false;
    uint32_t m_serviceCapability = 0;
    uint64_t m_serviceFingerprint = 0;
    uint32_t m_mixedIndexVersion = 0;

    static constexpr ULONGLONG kPendingRecoveryGraceMs = 150;
    static constexpr ULONGLONG kRecoveryRetryIntervalMs = 100;
};
