// dll/dict_client.h — IPC-based dictionary client (drop-in replacement for PinyinDict)
//
// This class provides the same `find()` and `prefixSearch()` interface as
// PinyinDict, but routes all queries through the IPC channel to the background
// dictionary service. This eliminates in-process dictionary loading entirely.
//
// MIGRATION PATH FROM OLD PinyinDict:
//   旧代码:
//     PinyinDict m_dict;
//     m_dict.init();
//     auto* entries = m_dict.find("nihao");
//
//   新代码:
//     DictClient m_dict;
//     m_dict.init();              // connects to IPC, waits for service
//     auto entries = m_dict.find("nihao");  // returns vector<pair<string,int>>
//
// IMPORTANT DIFFERENCES:
//   1. find() returns std::vector<Entry> by value (not pointer to internal state).
//      This is because the data comes from shared memory that may change between calls.
//   2. prefixSearch() sends the prefix to the service, which does both exact
//      lookup AND prefix expansion internally.
//   3. trySwapBackground() is a no-op — the service handles all dictionary updates.
//   4. shutdown() disconnects from the IPC channel.
//
#pragma once
#include <string>
#include <vector>
#include <unordered_map>
#include <utility>
#include <algorithm>

#include "ipc_client.h"
#include "../shared/ime_ipc.h"

class DictClient {
public:
    struct Entry {
        std::string word;
        int freq;
        Entry() : freq(0) {}
        Entry(const std::string& w, int f) : word(w), freq(f) {}
    };

    struct MixedQuery {
        bool enabled = false;
        uint32_t scheme = IPC_SCHEME_FULL_PINYIN;
        std::string rawSchemeKey;
    };

    DictClient() = default;

    // ── Initialize: connect to the dict service ──────────────────────────

    void init() {
        // Activation runs on the host application's UI thread. Never wait for
        // the dictionary service here; a cold service must not freeze the app.
        m_ipc.connect();

        if (m_ipc.isConnected()) {
            OutputDebugStringA("[DictClient] Connected to dict service\n");
        } else {
            OutputDebugStringA("[DictClient] Service not ready; continuing without blocking\n");
        }
        if (m_ipc.isConnected()) ++m_dataEpoch;
        m_lastConnectAttempt = GetTickCount64();
    }

    // ── Shutdown ────────────────────────────────────────────────────────

    void shutdown() {
        m_ipc.disconnect();
        ++m_dataEpoch;
        m_lastConnectAttempt = 0;
    }

    // ── trySwapBackground: no-op in IPC mode ────────────────────────────
    //
    // In the old architecture, this checked whether the background loading
    // thread had finished and swapped dictionaries. In IPC mode, the service
    // handles all updates — this is a compatibility no-op.

    void trySwapBackground() {
        // No-op: service manages dictionary lifecycle
    }

    // ── Exact key lookup ────────────────────────────────────────────────
    //
    // Queries the service for the exact pinyin key.
    // Returns entries sorted by frequency (descending).
    // Returns empty vector if key not found, service unreachable, or timeout.

    std::vector<Entry> find(const std::string& key) {
        return find(key, MixedQuery{});
    }

    std::vector<Entry> find(const std::string& key, const MixedQuery& mixed) {
        std::vector<Entry> result;

        if (key.empty()) return result;
        ensureConnected();
        if (!m_ipc.isConnected()) return result;

        auto candidates = m_ipc.query(key, IPC_QUERY_MODE_LOOKUP, mixed.enabled,
                                      mixed.scheme, mixed.rawSchemeKey);
        if (!m_ipc.lastQuerySucceeded()) ++m_dataEpoch;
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

        auto candidates = m_ipc.query(key, IPC_QUERY_MODE_EXACT);
        if (!m_ipc.lastQuerySucceeded()) ++m_dataEpoch;
        result.reserve(candidates.size());
        for (auto& c : candidates) {
            result.emplace_back(std::move(c.first), c.second);
        }
        return result;
    }

    // ── Generic sentence composition ────────────────────────────────────
    //
    // Sends the complete canonical pinyin string to the service, which
    // performs dictionary-driven lattice/beam composition. The returned
    // text may span multiple dictionary tokens.
    std::vector<Entry> compose(const std::string& key) {
        std::vector<Entry> result;
        if (key.empty()) return result;
        ensureConnected();
        if (!m_ipc.isConnected()) return result;

        auto candidates = m_ipc.compose(key);
        if (!m_ipc.lastQuerySucceeded()) ++m_dataEpoch;
        result.reserve(candidates.size());
        for (auto& c : candidates) {
            result.emplace_back(std::move(c.first), c.second);
        }
        return result;
    }

    // ── Prefix search ───────────────────────────────────────────────────
    //
    // Sends the prefix to the service. The service does both exact lookup
    // and prefix expansion, returning combined results.
    //
    // maxPerKey, maxDepth: hints for the service (prefix expansion params).
    //   These were used by the local trie traversal. In IPC mode, the service
    //   applies its own prefix expansion logic.

    void prefixSearch(const std::string& prefix,
                      std::unordered_map<std::string, int>& out,
                      int maxPerKey = 3,
                      int maxDepth = 0) {
        if (prefix.empty()) return;
        ensureConnected();
        if (!m_ipc.isConnected()) return;

        auto candidates = m_ipc.query(prefix);
        if (!m_ipc.lastQuerySucceeded()) ++m_dataEpoch;
        for (auto& c : candidates) {
            auto it = out.find(c.first);
            if (it == out.end() || c.second > it->second) {
                out[c.first] = c.second;
            }
        }
    }

    // ── Check if connected ──────────────────────────────────────────────

    bool isReady() const {
        return m_ipc.isConnected();
    }

    bool lastQuerySucceeded() const { return m_ipc.lastQuerySucceeded(); }
    std::uint64_t dataEpoch() const { return m_dataEpoch; }

private:
    void ensureConnected() {
        if (m_ipc.isConnected()) return;
        const ULONGLONG now = GetTickCount64();
        if (m_lastConnectAttempt != 0 &&
            now - m_lastConnectAttempt < kConnectRetryIntervalMs) {
            return;
        }
        m_lastConnectAttempt = now;
        if (IpcClient::isServiceReady() && m_ipc.connect()) {
            ++m_dataEpoch;
            OutputDebugStringA("[DictClient] Reconnected to dict service\n");
        }
    }

    static constexpr ULONGLONG kConnectRetryIntervalMs = 1000;
    IpcClient m_ipc;
    std::uint64_t m_dataEpoch = 1;
    ULONGLONG m_lastConnectAttempt = 0;
};
