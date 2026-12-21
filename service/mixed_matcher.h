// service/mixed_matcher.h — bounded mixed-pinyin Trie search for the Service.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "../shared/dict_binary.h"
#include "../shared/ipc_protocol.h"
#include "../shared/mixed_index.h"
#include "../shared/mixed_input.h"

namespace pinyin_mixed {

struct MixedSearchOptions {
    // Bounded quality-first production profile. The Service still returns at
    // most max_candidates full candidates, and the IPC client keeps its
    // existing 50 ms wait, so the 35 ms primary / 25 ms long-query budgets leave
    // transport headroom instead of turning search expansion into timeouts.
    uint32_t max_raw_query_bytes = 128;
    uint32_t beam_width = 32;
    uint32_t max_states_per_start = 768;
    uint32_t max_total_states = 32768;
    uint32_t max_terms_per_node = 32;
    uint32_t max_complete_matches_per_start = 512;
    uint32_t max_two_token_partners = 80;
    uint32_t max_two_token_pairs = 6144;
    uint32_t max_matches_per_start = 256;
    uint32_t max_matches_per_end = 64;
    uint32_t max_matches_per_end_syllable = 48;
    uint32_t max_raw_matches_per_start = 3072;
    uint32_t max_total_matches = 32768;
    uint32_t max_dp_transitions = 98304;
    uint32_t max_candidates = 48;
    uint32_t max_prefix_candidates = 48;
    uint64_t deadline_us = 35000;
    uint64_t hard_deadline_us = 40000;
    uint64_t full_only_deadline_us = 3000;
    uint32_t long_query_threshold_bytes = 48;
    uint64_t long_query_deadline_us = 25000;
    // Long raw strings use the bounded legacy search profile so the wider
    // short-query beam does not turn a 39-char full-pinyin sentence into a
    // deadline-hit empty result. Diagnostic profiles can opt out.
    bool adaptive_long_profile = true;
    uint32_t adaptive_long_threshold_bytes = 24;
    bool allow_initial = true;
    bool prefer_full_path = false;
    bool enable_refinement = false;
    uint32_t refine_max_raw_bytes = 40;
    uint32_t refine_beam_width = 32;
    uint32_t refine_max_states_per_start = 256;
    uint32_t refine_max_total_states = 8192;
    uint32_t refine_max_matches_per_start = 192;
    uint32_t refine_max_total_matches = 4096;
    uint32_t refine_max_dp_transitions = 32768;
};

struct MixedCandidateData {
    std::string text;
    std::string canonical_key;
    std::string canonical_syllables;
    int32_t frequency = 0;
    uint16_t raw_begin = 0;
    uint16_t raw_end = 0;
    uint16_t syllable_count = 0;
    uint8_t token_count = 0;
    uint8_t initial_count = 0;
    MixedCandidateKind kind = MixedCandidateKind::FullDictionaryWord;
    double score = 0.0;
};

struct MixedSearchReply {
    MixedSearchStatus status = MixedSearchStatus::Error;
    uint32_t flags = 0;
    uint16_t best_raw_end = 0;
    uint64_t states_expanded = 0;
    uint64_t beam_pruned = 0;
    uint64_t raw_matches = 0;
    uint64_t search_elapsed_us = 0;
    uint32_t output_total = 0;
    std::vector<MixedCandidateData> full_candidates;
    std::vector<MixedCandidateData> prefix_candidates;
    std::string error;
};

class MixedMatcher {
public:
    MixedMatcher() = default;
    MixedMatcher(const MixedMatcher&) = delete;
    MixedMatcher& operator=(const MixedMatcher&) = delete;
    MixedMatcher(MixedMatcher&&) noexcept = default;
    MixedMatcher& operator=(MixedMatcher&&) noexcept = default;

    bool attach(const MixedIndexReader& index, const BinaryDictReader& dict,
                std::string* error = nullptr);
    void reset() noexcept {
        m_index = nullptr;
        m_dict = nullptr;
        m_ready = false;
    }
    bool isReady() const noexcept { return m_ready; }

    MixedSearchReply search(const MixedInput& input,
                            const MixedSearchOptions& options) const;

private:
    const MixedIndexReader* m_index = nullptr;
    const BinaryDictReader* m_dict = nullptr;
    bool m_ready = false;
};

} // namespace pinyin_mixed
