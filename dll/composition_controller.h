// dll/composition_controller.h — Partial commit planning and application
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "candidate_meta.h"
#include "input_session.h"

struct CommitPlan {
    CandidateMeta candidate;
    std::string confirmed_text;
    std::string learning_key;
    std::string remaining_raw;
    std::string remaining_display;
    std::size_t remaining_cursor = 0;
    std::uint64_t expected_generation = 0;
    std::uint64_t expected_commit_generation = 0;
    bool partial = false;
    std::unordered_map<std::string, double> continuation_hints;
};

class CompositionController {
public:
    // Returns the complete canonical learning key when the candidate carries
    // validated canonical_key + canonical_syllables metadata; returns empty
    // for legacy candidates or invalid/incomplete canonical metadata.
    static std::string CanonicalLearningKey(const CandidateMeta& candidate);

    static std::optional<CommitPlan> Prepare(
        const InputSession& session,
        const std::string& lookup_key,
        const CandidateMeta& candidate,
        const std::vector<CandidateMeta>& current_candidates);

    static bool Apply(InputSession& session, const CommitPlan& plan);
};

