// dll/composition_controller.cpp — Span-driven partial commit controller
#include "composition_controller.h"

#include <algorithm>
#include <cmath>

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
    } else {
        // Double-pinyin raw/canonical spans are not yet fully aligned. Keep a
        // full-key fallback rather than inferring a key from candidate text.
        plan.learning_key = lookup_key;
    }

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

