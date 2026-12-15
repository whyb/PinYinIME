// dll/composition_controller.cpp — Span-driven partial commit controller
#include "composition_controller.h"

#include <algorithm>
#include <cmath>

#include "../shared/pinyin_syllables.h"

namespace {

bool StartsWith(const std::string& value, const std::string& prefix) {
    return value.size() >= prefix.size() &&
           value.compare(0, prefix.size(), prefix) == 0;
}

} // namespace

std::optional<CommitPlan> CompositionController::Prepare(
    const InputSession& session,
    const std::string& lookup_key,
    const CandidateMeta& candidate,
    const std::vector<CandidateMeta>& current_candidates) {
    if (candidate.text.empty() || !session.hasInput()) {
        return std::nullopt;
    }

    CommitPlan plan;
    plan.candidate = candidate;
    plan.confirmed_text = candidate.text;
    plan.expected_generation = session.generation();
    plan.expected_commit_generation = session.commitGeneration();

    const CandidateSpan& raw = candidate.consumed_raw;
    if (!raw.valid || raw.end <= raw.begin || raw.end > session.rawInput().size()) {
        return std::nullopt;
    }

    if (raw.begin == 0 && raw.end == session.rawInput().size()) {
        plan.learning_key = lookup_key;
        plan.partial = false;
        return plan;
    }

    if (raw.begin != 0) {
        return std::nullopt;
    }

    plan.partial = true;
    if (lookup_key.size() == session.rawInput().size()) {
        plan.learning_key = lookup_key.substr(raw.begin, raw.end - raw.begin);
    } else if (candidate.consumed_syllable.valid &&
               candidate.consumed_syllable.begin == 0 &&
               candidate.consumed_syllable.end > 0) {
        // Double-pinyin raw spans and canonical full-pinyin keys have different
        // lengths. Reconstruct the consumed canonical prefix from syllable
        // boundaries instead of learning the entire uncommitted lookup key.
        const auto segments = pinyin_syllables::Segment(lookup_key);
        if (candidate.consumed_syllable.end <= segments.size()) {
            std::string prefix;
            bool complete = true;
            for (size_t i = 0; i < candidate.consumed_syllable.end; ++i) {
                if (!segments[i].complete) {
                    complete = false;
                    break;
                }
                prefix += lookup_key.substr(segments[i].begin,
                                            segments[i].end - segments[i].begin);
            }
            if (complete) plan.learning_key = std::move(prefix);
        }
    }
    // If the spans cannot be mapped safely, leave learning_key empty. A wrong
    // full-key -> prefix-word record is worse than not learning this commit.

    for (const CandidateMeta& continuation : current_candidates) {
        if (continuation.stable_id == candidate.stable_id &&
            continuation.type == candidate.type &&
            continuation.consumed_raw.begin == candidate.consumed_raw.begin &&
            continuation.consumed_raw.end == candidate.consumed_raw.end &&
            continuation.text == candidate.text) {
            continue;
        }
        if (!continuation.consumed_raw.valid ||
            continuation.consumed_raw.begin != raw.begin ||
            continuation.consumed_raw.end <= raw.end) {
            continue;
        }
        if (!StartsWith(continuation.text, candidate.text)) {
            continue;
        }
        const std::string suffix = continuation.text.substr(candidate.text.size());
        if (suffix.empty()) continue;
        const double weight = 1.0 + std::min(
            2.0, std::log1p(std::max(0.0, continuation.score.total_score)) / 10.0);
        auto& existing = plan.continuation_hints[suffix];
        existing = std::max(existing, weight);
    }

    InputSession preview = session;
    if (!preview.applyPartialCommit(
            raw.end, plan.confirmed_text, plan.learning_key, plan.continuation_hints)) {
        return std::nullopt;
    }
    plan.remaining_raw = preview.rawInput();
    plan.remaining_display = preview.displayText();
    plan.remaining_cursor = preview.displayCursorOffset();
    return plan;
}

bool CompositionController::Apply(InputSession& session, const CommitPlan& plan) {
    if (session.generation() != plan.expected_generation ||
        session.commitGeneration() != plan.expected_commit_generation) {
        return false;
    }
    if (!plan.partial) {
        return session.clearPending();
    }
    return session.applyPartialCommit(
        plan.candidate.consumed_raw.end,
        plan.confirmed_text,
        plan.learning_key,
        plan.continuation_hints);
}

