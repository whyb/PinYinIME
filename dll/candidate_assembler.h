// dll/candidate_assembler.h — Merges decoder candidates with fallback candidates
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "candidate_meta.h"
#include "lattice_decoder.h"

struct MixedCandidateInput {
    std::string text;
    std::string canonical_key;
    std::string canonical_syllables;
    int system_frequency = 0;
    int user_frequency = 0;
    std::size_t raw_begin = 0;
    std::size_t raw_end = 0;
    std::size_t syllable_count = 0;
    int token_count = 1;
    int initial_count = 0;
    CandidateMatchKind match_kind = CandidateMatchKind::MixedDictionaryWord;
    CandidateSearchStatus search_status = CandidateSearchStatus::Complete;
    std::uint32_t search_flags = 0;
    std::uint32_t mixed_source_rank = 0xFFFFFFFFu;
    bool continuation_match = false;
    bool continuation_exact = false;
};

class CandidateAssembler {
public:
    static CandidateMeta MakeFallback(
        const std::string& text,
        int frequency,
        std::size_t raw_length);

    static CandidateMeta MakeInputCompletion(
        const std::string& text,
        int system_frequency,
        std::size_t raw_length,
        std::size_t syllable_count,
        bool exact_word,
        bool continuation_match = false,
        int user_frequency = 0);

    static CandidateMeta MakeComposedCompletion(
        const std::string& text,
        std::size_t rank,
        std::size_t raw_length,
        std::size_t syllable_count,
        bool continuation_match = false);

    static CandidateMeta MakeMixedCandidate(const MixedCandidateInput& input);

    static std::vector<CandidateMeta> Assemble(
        LatticeResult lattice,
        std::vector<CandidateMeta> fallback,
        std::size_t max_full,
        std::size_t max_prefix,
        std::size_t max_total);

    static std::vector<CandidateMeta> Assemble(
        LatticeResult lattice,
        std::vector<CandidateMeta> fallback,
        std::vector<CandidateMeta> mixed,
        std::size_t max_full,
        std::size_t max_prefix,
        std::size_t max_total);
};

