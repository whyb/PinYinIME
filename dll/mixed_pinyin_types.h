// dll/mixed_pinyin_types.h — DLL-side structured results for mode-3 mixed-pinyin queries.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "../shared/ipc_protocol.h"

enum class MixedQueryTransport : uint8_t {
    Ok = 0,
    Unsupported = 1,
    NotProbed = 2,
    Disabled = 3,
    LocalDeferred = 4,
    InvalidInput = 5,
    Timeout = 6,
    Busy = 7,
    Disconnected = 8,
    ProtocolError = 9,
    Failed = 10,
};

enum class MixedQueryDispatchState : uint8_t {
    Idle = 0,
    NotApplicable = 1,
    Disabled = 2,
    ProtectedByEvidence = 3,
    LegacyTransportUnhealthy = 4,
    NotProbed = 5,
    UnsupportedService = 6,
    LocalDeferred = 7,
    CacheHit = 8,
    Queried = 9,
    StaleDiscarded = 10,
    Backoff = 11,
};

struct MixedPinyinCandidate {
    std::string word;
    std::string canonical_key;
    std::string canonical_syllables;
    int32_t frequency = 0;
    uint16_t raw_begin = 0;
    uint16_t raw_end = 0;
    uint16_t syllable_count = 0;
    uint8_t token_count = 0;
    uint8_t initial_count = 0;
    uint8_t kind = 0;
    uint8_t flags = 0;
};

struct MixedPinyinReply {
    MixedQueryTransport transport = MixedQueryTransport::Failed;
    uint32_t error_code = IPC_ERROR_INTERNAL;
    MixedSearchStatus status = MixedSearchStatus::Error;
    uint32_t flags = 0;
    uint32_t output_total = 0;
    uint32_t best_raw_end = 0;
    uint32_t states_expanded = 0;
    uint32_t beam_pruned = 0;
    uint32_t raw_matches = 0;
    uint32_t search_elapsed_us = 0;
    uint32_t response_bytes = 0;
    uint32_t capability = 0;
    uint64_t generation_fingerprint = 0;
    uint32_t mixed_index_version = 0;
    bool ipc_sent = false;
    std::vector<MixedPinyinCandidate> candidates;

    bool HasUsableSearch() const {
        return transport == MixedQueryTransport::Ok &&
            (status == MixedSearchStatus::Complete ||
             status == MixedSearchStatus::Partial ||
             status == MixedSearchStatus::Deferred);
    }

    // Complete and Partial are deterministic search results for the current
    // request identity (Partial retains its explicit partial status/flags).
    // Deferred is only a temporary display/degradation state and must not be
    // treated as a completed cache entry.
    bool IsCacheable() const {
        return transport == MixedQueryTransport::Ok &&
               (status == MixedSearchStatus::Complete ||
                status == MixedSearchStatus::Partial);
    }
};

// Immutable request identity captured before an IPC round trip. A reply is only
// allowed into the current engine snapshot when every field still matches.
struct MixedQueryRequestContext {
    std::string raw_input;
    std::string encoded_input;
    std::string lookup_key;
    uint64_t session_generation = 0;
    uint64_t commit_generation = 0;
    uint64_t dict_data_epoch = 0;
    uint64_t request_sequence = 0;
    uint32_t input_mode = 0;
    uint32_t double_pinyin_scheme = 0;
    bool valid = false;
};

struct MixedPinyinSnapshot {
    // True only when this reply belongs to the current raw input, lookup key,
    // session/commit generation and dictionary data epoch.
    bool valid = false;
    MixedQueryRequestContext request;
    std::string cache_key;
    uint32_t legacy_evidence_kind = 0;
    MixedPinyinReply reply;
};
