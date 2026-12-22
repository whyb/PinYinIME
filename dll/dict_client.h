// dll/dict_client.h — IPC-based dictionary client (drop-in replacement for PinyinDict)
//
// This class provides the same `find()` / `prefixSearch()` interface as the
// old in-process dictionary, but routes both legacy lookup modes and the new
// structured mixed-pinyin mode through the background dictionary service.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ipc_client.h"
#include "../shared/ime_ipc.h"
#include "../shared/mixed_input.h"
#include "../shared/professional_dictionaries.h"

class DictClient {
public:
    struct Entry {
        std::string word;
        int freq;
        Entry() : freq(0) {}
        Entry(const std::string& w, int f) : word(w), freq(f) {}
    };

    // Legacy Chinese/English mixed-dictionary switch (still sent through mode
    // 0 LOOKUP). This is intentionally distinct from mode-3 mixed pinyin.
    struct MixedQuery {
        bool enabled = false;
        uint32_t scheme = IPC_SCHEME_FULL_PINYIN;
        std::string rawSchemeKey;
    };

    void setProfessionalDictionaryMask(std::uint64_t mask) {
        m_professionalDictionaryMask = NormalizeProfessionalDictionaryMask(mask);
    }

    std::uint64_t professionalDictionaryMask() const {
        return m_professionalDictionaryMask;
    }

    DictClient() = default;
    explicit DictClient(const IpcEndpoint& endpoint)
        : m_endpoint(endpoint), m_ipc(endpoint) {}

    // Activation runs on the host application's UI thread. Never wait for the
    // dictionary service here; a cold service must not freeze the app.
    void init() {
        // Do not attach a channel before the Service publishes readiness; this
        // matches the reconnect rule and closes the startup race window.
        if (IpcClient::isServiceReady(m_endpoint) && m_ipc.connect()) {
            OutputDebugStringA("[DictClient] Connected to dict service\n");
            ++m_dataEpoch;
        } else {
            OutputDebugStringA("[DictClient] Service not ready; continuing without blocking\n");
        }
        m_observedIdentityKnown = false;
        m_lastConnectAttempt = GetTickCount64();
    }

    void shutdown() {
        m_ipc.disconnect();
        ++m_dataEpoch;
        m_lastConnectAttempt = 0;
        m_observedIdentityKnown = false;
    }

    void trySwapBackground() {
        // No-op in IPC mode: the Service owns dictionary lifecycle.
    }

    // Legacy exact + prefix lookup (modes 0/1/2 unchanged).
    std::vector<Entry> find(const std::string& key) {
        return find(key, MixedQuery{});
    }

    std::vector<Entry> find(const std::string& key, const MixedQuery& mixed) {
        std::vector<Entry> result;
        if (key.empty()) return result;
        ensureConnected();
        if (!m_ipc.isConnected()) return result;

        auto candidates = m_ipc.query(key, IPC_QUERY_MODE_LOOKUP, mixed.enabled,
                                      mixed.scheme, mixed.rawSchemeKey,
                                      m_professionalDictionaryMask);
        NoteLegacyQueryOutcome();
        result.reserve(candidates.size());
        for (auto& c : candidates) {
            result.emplace_back(std::move(c.first), c.second);
        }
        return result;
    }

    std::vector<Entry> findExact(const std::string& key) {
        std::vector<Entry> result;
        if (key.empty()) return result;
        ensureConnected();
        if (!m_ipc.isConnected()) return result;

        auto candidates = m_ipc.query(key, IPC_QUERY_MODE_EXACT, false,
                                      IPC_SCHEME_FULL_PINYIN, {},
                                      m_professionalDictionaryMask);
        NoteLegacyQueryOutcome();
        result.reserve(candidates.size());
        for (auto& c : candidates) {
            result.emplace_back(std::move(c.first), c.second);
        }
        return result;
    }

    // Generic sentence composition (mode 1).
    std::vector<Entry> compose(const std::string& key) {
        std::vector<Entry> result;
        if (key.empty()) return result;
        ensureConnected();
        if (!m_ipc.isConnected()) return result;

        auto candidates = m_ipc.compose(key);
        NoteLegacyQueryOutcome();
        result.reserve(candidates.size());
        for (auto& c : candidates) {
            result.emplace_back(std::move(c.first), c.second);
        }
        return result;
    }

    // Prefix search (mode 0). Kept for compatibility with older callers.
    void prefixSearch(const std::string& prefix,
                      std::unordered_map<std::string, int>& out,
                      int maxPerKey = 3,
                      int maxDepth = 0) {
        (void)maxPerKey;
        (void)maxDepth;
        if (prefix.empty()) return;
        ensureConnected();
        if (!m_ipc.isConnected()) return;

        auto candidates = m_ipc.query(prefix, IPC_QUERY_MODE_LOOKUP, false,
                                      IPC_SCHEME_FULL_PINYIN, {},
                                      m_professionalDictionaryMask);
        NoteLegacyQueryOutcome();
        for (auto& c : candidates) {
            auto it = out.find(c.first);
            if (it == out.end() || c.second > it->second) {
                out[c.first] = c.second;
            }
        }
    }

    // Mode-3 mixed-pinyin query. This method never sends mode 3 to a Service
    // whose capability has not been observed, and never mutates the legacy
    // query success/data epoch on a mixed timeout or malformed reply.
    MixedPinyinReply queryMixedPinyin(const std::string& encoded,
                                      uint32_t flags = 0) {
        MixedPinyinReply reply;
        m_lastMixedQuerySucceeded = false;

        MixedInput parsed;
        std::string parseError;
        if (!ParseMixedInput(encoded, &parsed, &parseError)) {
            reply.transport = MixedQueryTransport::InvalidInput;
            reply.status = MixedSearchStatus::InvalidInput;
            reply.error_code = IPC_ERROR_INVALID_MIXED_REQUEST;
            return reply;
        }
        if ((flags & ~IPC_MIXED_REQUEST_FLAG_SUPPLEMENT) != 0 ||
            parsed.raw.size() > IPC_MAX_MIXED_RAW_LEN ||
            parsed.encoded.size() + 1 > IPC_MIXED_REQUEST_DATA_SIZE) {
            reply.transport = MixedQueryTransport::LocalDeferred;
            reply.status = MixedSearchStatus::Deferred;
            reply.flags = IPC_MIXED_REPLY_DEFERRED;
            reply.error_code = IPC_ERROR_NONE;
            return reply;
        }

        ensureConnected();
        if (!m_ipc.isConnected()) {
            reply.transport = MixedQueryTransport::Disconnected;
            reply.error_code = IPC_ERROR_DICT_NOT_READY;
            return reply;
        }
        if (!m_ipc.serviceMetadataKnown()) {
            reply.transport = MixedQueryTransport::NotProbed;
            reply.status = MixedSearchStatus::Unsupported;
            reply.error_code = IPC_ERROR_MIXED_UNAVAILABLE;
            return reply;
        }
        if (!m_ipc.mixedQuerySupported()) {
            reply.transport = MixedQueryTransport::Unsupported;
            reply.status = MixedSearchStatus::Unsupported;
            reply.error_code = IPC_ERROR_MIXED_UNAVAILABLE;
            reply.capability = m_ipc.serviceCapability();
            reply.generation_fingerprint = m_ipc.serviceGenerationFingerprint();
            reply.mixed_index_version = m_ipc.mixedIndexVersion();
            return reply;
        }

        reply = m_ipc.queryMixed(parsed.encoded, flags);
        if (reply.ipc_sent) ++m_mixedRequestsSent;
        // A mixed response may be the first place a seamless Service generation
        // switch is observed. Updating dataEpoch here is correct; timeout and
        // transport failure do not increment it.
        ObserveServiceIdentity();
        reply.capability = m_ipc.serviceCapability();
        reply.generation_fingerprint = m_ipc.serviceGenerationFingerprint();
        reply.mixed_index_version = m_ipc.mixedIndexVersion();
        if (reply.transport == MixedQueryTransport::Ok) {
            ++m_mixedResponsesOk;
            m_lastMixedQuerySucceeded = reply.HasUsableSearch();
        }
        return reply;
    }

    bool isReady() const {
        return m_ipc.isConnected();
    }

    bool lastQuerySucceeded() const { return m_ipc.lastQuerySucceeded(); }
    bool lastQueryBlockedByPending() const {
        return m_ipc.lastQueryBusy() && !m_ipc.lastQuerySucceeded();
    }
    std::uint64_t dataEpoch() const { return m_dataEpoch; }

    bool serviceMetadataKnown() const { return m_ipc.serviceMetadataKnown(); }
    uint32_t serviceCapability() const { return m_ipc.serviceCapability(); }
    uint64_t serviceGenerationFingerprint() const {
        return m_ipc.serviceGenerationFingerprint();
    }
    uint32_t mixedIndexVersion() const { return m_ipc.mixedIndexVersion(); }
    bool mixedQuerySupported() const { return m_ipc.mixedQuerySupported(); }

    bool lastMixedQuerySucceeded() const { return m_lastMixedQuerySucceeded; }
    std::uint64_t mixedRequestsSent() const { return m_mixedRequestsSent; }
    std::uint64_t mixedResponsesOk() const { return m_mixedResponsesOk; }

private:
    void NoteLegacyQueryOutcome() {
        if (!m_ipc.lastQuerySucceeded() && !m_ipc.lastQueryBusy()) {
            ++m_dataEpoch;
        }
        ObserveServiceIdentity();
    }

    void ObserveServiceIdentity() {
        if (!m_ipc.serviceMetadataKnown()) return;
        const uint32_t capability = m_ipc.serviceCapability();
        const uint64_t fingerprint = m_ipc.serviceGenerationFingerprint();
        const uint32_t indexVersion = m_ipc.mixedIndexVersion();
        if (m_observedIdentityKnown &&
            (capability != m_observedCapability ||
             fingerprint != m_observedFingerprint ||
             indexVersion != m_observedIndexVersion)) {
            ++m_dataEpoch;
        }
        m_observedIdentityKnown = true;
        m_observedCapability = capability;
        m_observedFingerprint = fingerprint;
        m_observedIndexVersion = indexVersion;
    }

    void ensureConnected() {
        if (m_ipc.isConnected()) return;
        const ULONGLONG now = GetTickCount64();
        if (m_lastConnectAttempt != 0 &&
            now - m_lastConnectAttempt < kConnectRetryIntervalMs) {
            return;
        }
        m_lastConnectAttempt = now;
        if (IpcClient::isServiceReady(m_endpoint) && m_ipc.connect()) {
            ++m_dataEpoch;
            m_observedIdentityKnown = false;
            OutputDebugStringA("[DictClient] Reconnected to dict service\n");
        }
    }

    static constexpr ULONGLONG kConnectRetryIntervalMs = 1000;

    IpcEndpoint m_endpoint;
    IpcClient m_ipc;
    std::uint64_t m_dataEpoch = 1;
    std::uint64_t m_professionalDictionaryMask = kDefaultProfessionalDictionaryMask;
    ULONGLONG m_lastConnectAttempt = 0;

    bool m_observedIdentityKnown = false;
    uint32_t m_observedCapability = 0;
    uint64_t m_observedFingerprint = 0;
    uint32_t m_observedIndexVersion = 0;

    bool m_lastMixedQuerySucceeded = false;
    std::uint64_t m_mixedRequestsSent = 0;
    std::uint64_t m_mixedResponsesOk = 0;
};
