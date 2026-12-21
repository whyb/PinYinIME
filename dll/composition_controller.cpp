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

std::string CompositionController::CanonicalLearningKey(
    const CandidateMeta& candidate) {
    if (candidate.canonical_key.empty() ||
        candidate.canonical_syllables.empty() ||
        !candidate.consumed_syllable.valid ||
        candidate.consumed_syllable.begin != 0 ||
        candidate.consumed_syllable.end == 0) {
        return {};
    }
    const auto segments = pinyin_syllables::Segment(candidate.canonical_key);
    if (segments.empty() ||
        segments.size() != candidate.consumed_syllable.end) {
        return {};
    }
    for (const auto& segment : segments) {
        if (!segment.complete) return {};
    }

    std::string reconstructed;
    reconstructed.reserve(candidate.canonical_key.size());
    std::size_t syllableCount = 0;
    std::size_t segmentStart = 0;
    for (std::size_t i = 0; i <= candidate.canonical_syllables.size(); ++i) {
        if (i != candidate.canonical_syllables.size() &&
            candidate.canonical_syllables[i] != '+') {
            continue;
        }
        if (i == segmentStart) return {};
        for (std::size_t j = segmentStart; j < i; ++j) {
            const unsigned char ch = static_cast<unsigned char>(
                candidate.canonical_syllables[j]);
            if (ch < 'a' || ch > 'z') return {};
            reconstructed.push_back(static_cast<char>(ch));
        }
        ++syllableCount;
        segmentStart = i + 1;
    }
    if (syllableCount != segments.size() ||
        reconstructed != candidate.canonical_key) {
        return {};
    }
    return candidate.canonical_key;
}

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

    const bool hasCanonicalMetadata = !candidate.canonical_key.empty();
    const std::string canonicalLearningKey = hasCanonicalMetadata
        ? CanonicalLearningKey(candidate)
        : std::string();

    if (raw.begin == 0 && raw.end == session.rawInput().size()) {
        // A mixed/deduped candidate must learn its canonical pronunciation,
        // never the raw mixed lookup key (xianz/xzai/etc). If canonical
        // metadata is present but invalid/incomplete, leave the key empty
        // instead of falling back to the raw key.
        plan.learning_key = hasCanonicalMetadata
            ? canonicalLearningKey : lookup_key;
        plan.partial = false;
        return plan;
    }

    if (raw.begin != 0) {
        return std::nullopt;
    }

    plan.partial = true;
    if (hasCanonicalMetadata) {
        plan.learning_key = canonicalLearningKey;
    } else if (lookup_key.size() == session.rawInput().size()) {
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

