// dll/candidate_assembler.cpp — Candidate grouping, dedupe and ordering
#include "candidate_assembler.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace {

int Utf8CharCount(const std::string& text) {
    int count = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

enum class FullCandidateRank {
    ExactWord = 0,
    DictionaryCompletion = 1,
    CoherentComposition = 2,
    MixedDictionaryMatch = 3,
    MixedComposition = 4,
    FragmentComposition = 5,
    SpeculativeCompletion = 6,
};

FullCandidateRank GetFullCandidateRank(const CandidateMeta& candidate) {
    if (candidate.source == CandidateSource::Mixed) {
        if (candidate.match_kind == CandidateMatchKind::MixedDictionaryWord) {
            return FullCandidateRank::MixedDictionaryMatch;
        }
        return FullCandidateRank::MixedComposition;
    }
    if (candidate.score.token_count <= 1) {
        return FullCandidateRank::ExactWord;
    }
    if (!candidate.score.predictive_completion) {
        if (candidate.consumed_syllable.end > 0 &&
            static_cast<std::size_t>(candidate.score.token_count) <
                candidate.consumed_syllable.end) {
            return FullCandidateRank::CoherentComposition;
        }
        return FullCandidateRank::FragmentComposition;
    }
    if (candidate.score.direct_dictionary_completion) {
        return FullCandidateRank::DictionaryCompletion;
    }
    return FullCandidateRank::SpeculativeCompletion;
}

bool BetterFullCandidate(const CandidateMeta& left,
                         const CandidateMeta& right) {
    const FullCandidateRank left_rank = GetFullCandidateRank(left);
    const FullCandidateRank right_rank = GetFullCandidateRank(right);
    if (left_rank != right_rank) {
        return static_cast<int>(left_rank) < static_cast<int>(right_rank);
    }
    // The Service matcher already ranked system mixed candidates with the full
    // path score, syllable boundaries and tie-breaks. Preserve that ordering
    // for unlearned mixed candidates instead of re-sorting them from the single
    // min-frequency value exposed by the wire format. Explicit user learning
    // still participates in the existing score comparison below.
    if (left.source == CandidateSource::Mixed &&
        right.source == CandidateSource::Mixed &&
        left.score.user_frequency == 0 &&
        right.score.user_frequency == 0 &&
        left.mixed_source_rank != right.mixed_source_rank) {
        return left.mixed_source_rank < right.mixed_source_rank;
    }
    if (left_rank == FullCandidateRank::DictionaryCompletion) {
        if (left.score.completion_character_count !=
            right.score.completion_character_count) {
            return left.score.completion_character_count <
                   right.score.completion_character_count;
        }
    }
    // MixedDictionaryMatch is a full-span match with real syllable coverage;
    // unlike legacy predictive completions it is not length-tiered before
    // frequency/user learning. This lets canonical user learning and match
    // quality rerank equal-span mixed words normally.
    if (left_rank != FullCandidateRank::DictionaryCompletion &&
        left.score.token_count != right.score.token_count) {
        // Preserve the established lattice ordering: fewer dictionary tokens
        // are more coherent than a longer character-by-character split even
        // when the latter sums to a larger raw path score.
        return left.score.token_count < right.score.token_count;
    }
    if (left.score.total_score != right.score.total_score) {
        return left.score.total_score > right.score.total_score;
    }
    if (left.score.user_frequency != right.score.user_frequency) {
        return left.score.user_frequency > right.score.user_frequency;
    }
    if (left.source == CandidateSource::Mixed &&
        right.source == CandidateSource::Mixed &&
        left.mixed_source_rank != right.mixed_source_rank) {
        return left.mixed_source_rank < right.mixed_source_rank;
    }
    if ((left.source == CandidateSource::Mixed ||
         right.source == CandidateSource::Mixed) &&
        left.consumed_raw.end != right.consumed_raw.end) {
        return left.consumed_raw.end > right.consumed_raw.end;
    }
    if (left.text != right.text) {
        return left.text < right.text;
    }
    return left.stable_id < right.stable_id;
}

bool BetterDisplayCandidate(const CandidateMeta& candidate,
                            const CandidateMeta& current) {
    if (candidate.score.token_count != current.score.token_count) {
        return candidate.score.token_count < current.score.token_count;
    }
    // The same visible word can be emitted once by the lattice decoder and once
    // by the direct dictionary-key completion. Double-pinyin deliberately
    // disables raw span alignment for decoder-produced candidates, while the
    // completion copy carries the full raw span. Prefer the copy that can
    // actually drive a partial commit before comparing scores; otherwise both
    // copies consume the pre-quota list and the visible result count is halved.
    if (candidate.consumed_raw.valid != current.consumed_raw.valid) {
        return candidate.consumed_raw.valid;
    }
    if (candidate.score.continuation_exact != current.score.continuation_exact) {
        return candidate.score.continuation_exact;
    }
    if (candidate.score.total_score != current.score.total_score) {
        return candidate.score.total_score > current.score.total_score;
    }
    if (candidate.score.user_frequency != current.score.user_frequency) {
        return candidate.score.user_frequency > current.score.user_frequency;
    }
    if (candidate.consumed_raw.end != current.consumed_raw.end) {
        return candidate.consumed_raw.end > current.consumed_raw.end;
    }
    if (candidate.consumed_syllable.end != current.consumed_syllable.end) {
        return candidate.consumed_syllable.end > current.consumed_syllable.end;
    }
    return candidate.stable_id < current.stable_id;
}

void AddBestByText(
    std::unordered_map<std::string, CandidateMeta>& target,
    CandidateMeta candidate) {
    auto it = target.find(candidate.text);
    if (it == target.end() || BetterDisplayCandidate(candidate, it->second)) {
        target[candidate.text] = std::move(candidate);
    }
}

std::string CandidateKey(const CandidateMeta& candidate) {
    return std::to_string(static_cast<int>(candidate.type)) + "|" +
           std::to_string(candidate.consumed_raw.begin) + "|" +
           std::to_string(candidate.consumed_raw.end) + "|" +
           std::to_string(candidate.consumed_syllable.begin) + "|" +
           std::to_string(candidate.consumed_syllable.end) + "|" +
           candidate.text;
}

// Prefix spans are commit boundaries, not just display metadata. Keep them in
// the dedupe key so two identical-looking prefixes from different boundaries
// cannot collapse into the wrong partial-commit span.
void AddBestBySpan(
    std::unordered_map<std::string, CandidateMeta>& target,
    CandidateMeta candidate) {
    const std::string key = CandidateKey(candidate);
    auto it = target.find(key);
    if (it == target.end()) {
        target[key] = std::move(candidate);
        return;
    }
    const bool sourceWins =
        candidate.source != it->second.source
            ? candidate.source == CandidateSource::Legacy
            : candidate.score.token_count < it->second.score.token_count ||
              (candidate.score.token_count == it->second.score.token_count &&
               candidate.score.total_score > it->second.score.total_score);
    if (sourceWins) {
        target[key] = std::move(candidate);
    }
}

std::vector<CandidateMeta> Materialize(
    std::unordered_map<std::string, CandidateMeta>& source) {
    std::vector<CandidateMeta> result;
    result.reserve(source.size());
    for (auto& kv : source) {
        result.push_back(std::move(kv.second));
    }
    return result;
}

std::string MixedSpanKey(const CandidateMeta& candidate) {
    return candidate.text + "|" +
           std::to_string(candidate.consumed_raw.begin) + "|" +
           std::to_string(candidate.consumed_raw.end);
}

void MergeMixedCanonicalMetadata(CandidateMeta& legacy,
                                 const CandidateMeta& mixed) {
    if (legacy.source != CandidateSource::Legacy ||
        mixed.source != CandidateSource::Mixed) {
        return;
    }
    if (legacy.canonical_key.empty() && !mixed.canonical_key.empty()) {
        legacy.canonical_key = mixed.canonical_key;
        legacy.canonical_syllables = mixed.canonical_syllables;
        legacy.search_status = mixed.search_status;
        legacy.search_flags = mixed.search_flags;
        if (legacy.initial_count == 0) legacy.initial_count = mixed.initial_count;
    }
}

bool BetterMixedSpanCandidate(const CandidateMeta& left,
                              const CandidateMeta& right) {
    if (left.type != right.type) {
        return left.type == CandidateType::FullSentence;
    }
    return BetterFullCandidate(left, right);
}

// Legacy exact words and direct dictionary completions remain protected.
// Between mixed candidates and lower-confidence legacy compositions, prefer a
// candidate that consumes strictly more raw input; for equal coverage keep the
// historical tier order (legacy coherent ahead of mixed, mixed ahead of legacy
// speculative fragments).
bool MixedOutranksLegacy(const CandidateMeta& mixed,
                         const CandidateMeta& legacy) {
    if (mixed.source != CandidateSource::Mixed ||
        legacy.source != CandidateSource::Legacy) {
        return false;
    }
    const FullCandidateRank legacyRank = GetFullCandidateRank(legacy);
    if (legacyRank <= FullCandidateRank::DictionaryCompletion) {
        return false;
    }
    if (mixed.mixed_user_priority) {
        return true;
    }
    // A composed mixed sentence may correct a legacy coherent/fragment
    // composition when it covers strictly more raw input. When both consume
    // the same full span, only the Service's top-ranked sentence may displace a
    // legacy coherent composition; lower-ranked mixed candidates and mixed
    // dictionary words keep the historical tier order.
    if (mixed.match_kind == CandidateMatchKind::MixedComposedSentence) {
        if (mixed.consumed_raw.valid && legacy.consumed_raw.valid &&
            mixed.consumed_raw.end != legacy.consumed_raw.end) {
            return mixed.consumed_raw.end > legacy.consumed_raw.end;
        }
        if (mixed.consumed_raw.valid && legacy.consumed_raw.valid &&
            mixed.consumed_raw.end == legacy.consumed_raw.end &&
            mixed.mixed_source_rank == 0) {
            return true;
        }
    }
    return static_cast<int>(GetFullCandidateRank(mixed)) <
           static_cast<int>(legacyRank);
}

bool MixedPrefixLess(const CandidateMeta& left, const CandidateMeta& right) {
    if (left.consumed_raw.end != right.consumed_raw.end) {
        return left.consumed_raw.end > right.consumed_raw.end;
    }
    if (left.score.token_count != right.score.token_count) {
        return left.score.token_count < right.score.token_count;
    }
    if (left.score.total_score != right.score.total_score) {
        return left.score.total_score > right.score.total_score;
    }
    if (left.score.user_frequency != right.score.user_frequency) {
        return left.score.user_frequency > right.score.user_frequency;
    }
    if (left.text != right.text) {
        return left.text < right.text;
    }
    return left.stable_id < right.stable_id;
}

bool StartsWith(const std::string& value, const std::string& prefix) {
    return value.size() >= prefix.size() &&
           value.compare(0, prefix.size(), prefix) == 0;
}

} // namespace

CandidateMeta CandidateAssembler::MakeFallback(
    const std::string& text,
    int frequency,
    std::size_t raw_length) {
    CandidateMeta candidate;
    candidate.text = text;
    candidate.type = CandidateType::Fallback;
    candidate.consumed_raw.begin = 0;
    candidate.consumed_raw.end = raw_length;
    candidate.consumed_raw.valid = raw_length > 0;
    candidate.consumed_syllable.valid = false;
    candidate.score.system_frequency = frequency;
    candidate.score.system_frequency_score = std::log1p(static_cast<double>(frequency));
    candidate.score.path_score = candidate.score.system_frequency_score;
    candidate.score.total_score = candidate.score.path_score;
    candidate.score.token_count = 1;
    candidate.stable_id = MakeStableCandidateId(
        candidate.type,
        candidate.text,
        candidate.consumed_raw,
        candidate.consumed_syllable);
    return candidate;
}

CandidateMeta CandidateAssembler::MakeInputCompletion(
    const std::string& text,
    int system_frequency,
    std::size_t raw_length,
    std::size_t syllable_count,
    bool exact_word,
    bool continuation_match,
    int user_frequency) {
    CandidateMeta candidate;
    candidate.text = text;
    candidate.type = CandidateType::FullSentence;
    candidate.consumed_raw.begin = 0;
    candidate.consumed_raw.end = raw_length;
    candidate.consumed_raw.valid = raw_length > 0;
    candidate.consumed_syllable.begin = 0;
    candidate.consumed_syllable.end = syllable_count;
    candidate.consumed_syllable.valid = syllable_count > 0;
    // Keep system frequency and learned user weight separate, matching the
    // lattice decoder. Once merged into one candidate, either copy can win
    // dedupe without losing one of the two ranking signals.
    candidate.score.system_frequency = (std::max)(0, system_frequency);
    candidate.score.system_frequency_score =
        std::log1p(static_cast<double>(candidate.score.system_frequency));
    candidate.score.user_frequency = (std::max)(0, user_frequency);
    candidate.score.user_frequency_score =
        std::log1p(static_cast<double>(candidate.score.user_frequency));
    // Completion is useful before the final syllable is typed, but Rime-style
    // incomplete candidates carry a small quality penalty. A previous stable
    // segmentation is only a tie-breaking hint; it must never hide a stronger
    // whole-word completion from another segmentation.
    constexpr double kIncompletePenalty = 0.25;
    constexpr double kContinuationBonus = 0.1;
    candidate.score.path_score =
        candidate.score.system_frequency_score +
        candidate.score.user_frequency_score -
        (exact_word ? 0.0 : kIncompletePenalty) +
        (continuation_match ? kContinuationBonus : 0.0);
    candidate.score.total_score = candidate.score.path_score;
    candidate.score.token_count = exact_word ? 1 : 2;
    candidate.score.completion_character_count = Utf8CharCount(text);
    candidate.score.predictive_completion = !exact_word;
    candidate.score.direct_dictionary_completion = true;
    candidate.stable_id = MakeStableCandidateId(
        candidate.type,
        candidate.text,
        candidate.consumed_raw,
        candidate.consumed_syllable);
    return candidate;
}

CandidateMeta CandidateAssembler::MakeComposedCompletion(
    const std::string& text,
    std::size_t rank,
    std::size_t raw_length,
    std::size_t syllable_count,
    bool continuation_match) {
    CandidateMeta candidate;
    candidate.text = text;
    candidate.type = CandidateType::FullSentence;
    candidate.consumed_raw.begin = 0;
    candidate.consumed_raw.end = raw_length;
    candidate.consumed_raw.valid = raw_length > 0;
    candidate.consumed_syllable.begin = 0;
    candidate.consumed_syllable.end = syllable_count;
    candidate.consumed_syllable.valid = syllable_count > 0;
    constexpr double kContinuationBonus = 0.1;
    candidate.score.path_score =
        0.5 - static_cast<double>(rank) * 0.0001 +
        (continuation_match ? kContinuationBonus : 0.0);
    candidate.score.total_score = candidate.score.path_score;
    candidate.score.token_count = 2;
    candidate.score.predictive_completion = true;
    candidate.stable_id = MakeStableCandidateId(
        candidate.type,
        candidate.text,
        candidate.consumed_raw,
        candidate.consumed_syllable);
    return candidate;
}

CandidateMeta CandidateAssembler::MakeMixedCandidate(
    const MixedCandidateInput& input) {
    CandidateMeta candidate;
    candidate.text = input.text;
    candidate.type = input.match_kind == CandidateMatchKind::MixedPrefix
        ? CandidateType::Prefix : CandidateType::FullSentence;
    candidate.consumed_raw.begin = input.raw_begin;
    candidate.consumed_raw.end = input.raw_end;
    candidate.consumed_raw.valid = input.raw_end > input.raw_begin;
    candidate.consumed_syllable.begin = 0;
    candidate.consumed_syllable.end = input.syllable_count;
    candidate.consumed_syllable.valid = input.syllable_count > 0;
    candidate.canonical_key = input.canonical_key;
    candidate.canonical_syllables = input.canonical_syllables;
    candidate.source = CandidateSource::Mixed;
    candidate.match_kind = input.match_kind;
    candidate.search_status = input.search_status;
    candidate.search_flags = input.search_flags;
    candidate.mixed_source_rank = input.mixed_source_rank;
    candidate.initial_count = (std::max)(0, input.initial_count);

    candidate.score.system_frequency = (std::max)(0, input.system_frequency);
    candidate.score.system_frequency_score =
        std::log1p(static_cast<double>(candidate.score.system_frequency));
    candidate.score.user_frequency = (std::max)(0, input.user_frequency);
    candidate.score.user_frequency_score =
        std::log1p(static_cast<double>(candidate.score.user_frequency));
    candidate.score.token_count = (std::max)(1, input.token_count);
    candidate.score.completion_character_count = Utf8CharCount(candidate.text);
    candidate.score.predictive_completion =
        input.match_kind == CandidateMatchKind::MixedPrefix;
    candidate.score.direct_dictionary_completion =
        input.match_kind == CandidateMatchKind::MixedDictionaryWord;
    candidate.score.continuation_exact = input.continuation_exact;

    // Mixed frequency is the Service candidate frequency. The matcher score
    // itself is not serialized, so rank by frequency, user learning for the
    // canonical key, initial quality and token count. A later ContextModel
    // pass adds the same continuation score used by legacy candidates.
    const double initial_penalty = 0.05 * candidate.initial_count;
    const double token_penalty =
        input.match_kind == CandidateMatchKind::MixedComposedSentence
            ? 0.20 * static_cast<double>(candidate.score.token_count - 1)
            : 0.0;
    constexpr double kContinuationBonus = 0.1;
    candidate.score.path_score =
        candidate.score.system_frequency_score +
        candidate.score.user_frequency_score -
        initial_penalty - token_penalty +
        (input.continuation_match ? kContinuationBonus : 0.0);
    candidate.score.total_score = candidate.score.path_score;
    candidate.stable_id = MakeStableCandidateId(
        candidate.type,
        candidate.text,
        candidate.consumed_raw,
        candidate.consumed_syllable);
    // T5 connects canonical learning through the candidate's canonical_key.
    // The legacy raw-key path is only used when canonical_key is empty.
    candidate.suppress_learning = false;
    return candidate;
}

std::vector<CandidateMeta> CandidateAssembler::Assemble(
    LatticeResult lattice,
    std::vector<CandidateMeta> fallback,
    std::size_t max_full,
    std::size_t max_prefix,
    std::size_t max_total) {
    return Assemble(std::move(lattice), std::move(fallback), {},
                    max_full, max_prefix, max_total);
}

std::vector<CandidateMeta> CandidateAssembler::Assemble(
    LatticeResult lattice,
    std::vector<CandidateMeta> fallback,
    std::vector<CandidateMeta> mixed,
    std::size_t max_full,
    std::size_t max_prefix,
    std::size_t max_total) {
    std::unordered_map<std::string, CandidateMeta> full;
    for (CandidateMeta& candidate : lattice.full_sentence) {
        AddBestByText(full, std::move(candidate));
    }
    std::vector<CandidateMeta> full_list = Materialize(full);

    // Exact full words lead. When no exact key exists, direct dictionary
    // completions are grouped by visible character count before frequency so a
    // short high-frequency prediction cannot be displaced by a far longer
    // phrase. Speculative full compositions follow dictionary completions,
    // while lattice ordering still prefers fewer dictionary tokens.
    std::sort(full_list.begin(), full_list.end(), BetterFullCandidate);
    std::vector<CandidateMeta> ordered_full;
    ordered_full.reserve(full_list.size());
    std::unordered_map<std::size_t, std::vector<std::size_t>> full_by_span;
    for (std::size_t i = 0; i < full_list.size(); ++i) {
        full_by_span[full_list[i].consumed_syllable.end].push_back(i);
    }
    std::vector<std::size_t> full_boundaries;
    full_boundaries.reserve(full_by_span.size());
    for (const auto& kv : full_by_span) {
        full_boundaries.push_back(kv.first);
    }
    std::sort(full_boundaries.begin(), full_boundaries.end());
    std::unordered_set<std::size_t> used_full_indices;
    for (std::size_t boundary : full_boundaries) {
        const auto& indices = full_by_span[boundary];
        if (indices.empty()) continue;
        ordered_full.push_back(std::move(full_list[indices.front()]));
        used_full_indices.insert(indices.front());
    }
    for (std::size_t i = 0; i < full_list.size(); ++i) {
        if (used_full_indices.count(i)) continue;
        ordered_full.push_back(std::move(full_list[i]));
    }
    full_list = std::move(ordered_full);

    // Mixed candidates are deduped within their own pool first. Two mixed
    // candidates with the same visible text and raw span are duplicates; a
    // different raw span is retained because it can drive a different partial
    // commit boundary.
    std::unordered_map<std::string, CandidateMeta> mixed_by_span;
    for (CandidateMeta& candidate : mixed) {
        if (candidate.source != CandidateSource::Mixed ||
            candidate.text.empty()) {
            continue;
        }
        const std::string key = MixedSpanKey(candidate);
        auto it = mixed_by_span.find(key);
        if (it == mixed_by_span.end() ||
            BetterMixedSpanCandidate(candidate, it->second)) {
            mixed_by_span[key] = std::move(candidate);
        }
    }
    std::vector<CandidateMeta> mixed_full_list;
    std::vector<CandidateMeta> mixed_prefix_list;
    for (auto& kv : mixed_by_span) {
        if (kv.second.type == CandidateType::Prefix) {
            mixed_prefix_list.push_back(std::move(kv.second));
        } else {
            mixed_full_list.push_back(std::move(kv.second));
        }
    }
    std::sort(mixed_full_list.begin(), mixed_full_list.end(),
              BetterFullCandidate);
    std::sort(mixed_prefix_list.begin(), mixed_prefix_list.end(),
              MixedPrefixLess);

    // Legacy-versus-mixed dedupe is span-aware. Same text + same raw span is
    // one candidate and the legacy copy wins (preserving old metadata/order);
    // same text with a different raw span is intentionally retained.
    std::unordered_set<std::string> legacy_full_span_keys;
    std::unordered_map<std::string, std::size_t> legacy_full_span_index;
    bool has_protected_legacy_full = false;
    std::size_t max_full_raw_end = 0;
    for (std::size_t i = 0; i < full_list.size(); ++i) {
        const std::string key = MixedSpanKey(full_list[i]);
        legacy_full_span_keys.insert(key);
        if (full_list[i].source == CandidateSource::Legacy) {
            legacy_full_span_index.emplace(key, i);
            if (GetFullCandidateRank(full_list[i]) <=
                FullCandidateRank::DictionaryCompletion) {
                has_protected_legacy_full = true;
            }
        }
        if (full_list[i].consumed_raw.valid) {
            max_full_raw_end = (std::max)(
                max_full_raw_end, full_list[i].consumed_raw.end);
        }
    }
    for (const CandidateMeta& candidate : mixed_full_list) {
        if (candidate.consumed_raw.valid) {
            max_full_raw_end = (std::max)(
                max_full_raw_end, candidate.consumed_raw.end);
        }
    }
    bool hoist_service_top_duplicate = false;
    std::uint64_t hoisted_legacy_id = 0;
    for (const CandidateMeta& mixedCandidate : mixed_full_list) {
        const auto it = legacy_full_span_index.find(MixedSpanKey(mixedCandidate));
        if (it == legacy_full_span_index.end()) continue;
        MergeMixedCanonicalMetadata(full_list[it->second], mixedCandidate);
        // If a low-confidence legacy composition duplicates the Service's
        // top-ranked full-span result and no protected legacy exact/direct
        // word exists, promote the legacy copy to the shared top position. The
        // copy keeps legacy provenance/count while avoiding a duplicate text
        // and avoiding a better mixed path being buried behind legacy noise.
        if (!has_protected_legacy_full &&
            mixedCandidate.mixed_source_rank == 0 &&
            mixedCandidate.consumed_raw.valid &&
            mixedCandidate.consumed_raw.end == max_full_raw_end &&
            full_list[it->second].consumed_raw.end ==
                mixedCandidate.consumed_raw.end &&
            GetFullCandidateRank(full_list[it->second]) >
                FullCandidateRank::DictionaryCompletion) {
            hoist_service_top_duplicate = true;
            hoisted_legacy_id = full_list[it->second].stable_id;
        }
    }
    mixed_full_list.erase(
        std::remove_if(mixed_full_list.begin(), mixed_full_list.end(),
            [&](const CandidateMeta& candidate) {
                return legacy_full_span_keys.count(MixedSpanKey(candidate)) != 0;
            }),
        mixed_full_list.end());

    // Explicit user learning is a high-confidence signal for the current
    // canonical key. Give a bounded number of learned mixed full candidates a
    // priority tier ahead of the system pool, while leaving the rest in their
    // normal Service-ranked position so a large user dictionary cannot crowd
    // out every system candidate.
    constexpr std::size_t kMaxPrioritizedLearnedMixed = 8;
    if (std::any_of(mixed_full_list.begin(), mixed_full_list.end(),
            [](const CandidateMeta& candidate) {
                return candidate.score.user_frequency > 0;
            })) {
        std::vector<CandidateMeta> prioritized;
        std::vector<CandidateMeta> regular;
        prioritized.reserve(kMaxPrioritizedLearnedMixed);
        regular.reserve(mixed_full_list.size());
        for (CandidateMeta& candidate : mixed_full_list) {
            if (candidate.score.user_frequency > 0 &&
                prioritized.size() < kMaxPrioritizedLearnedMixed) {
                candidate.mixed_user_priority = true;
                prioritized.push_back(std::move(candidate));
            } else {
                regular.push_back(std::move(candidate));
            }
        }
        mixed_full_list.clear();
        mixed_full_list.reserve(prioritized.size() + regular.size());
        for (CandidateMeta& candidate : prioritized) {
            mixed_full_list.push_back(std::move(candidate));
        }
        for (CandidateMeta& candidate : regular) {
            mixed_full_list.push_back(std::move(candidate));
        }
    }

    // Merge the already Service-ranked mixed list into the legacy order without
    // re-sorting legacy candidates against each other. Exact words and direct
    // completions stay protected; a mixed candidate may move ahead of a legacy
    // composition only when it covers more raw input, or when the historical
    // tier order already favors it. This keeps every legacy-only sequence
    // unchanged while allowing full-span mixed corrections to outrank shorter
    // legacy fragments on long inputs.
    if (!mixed_full_list.empty()) {
        std::vector<CandidateMeta> merged;
        merged.reserve(full_list.size() + mixed_full_list.size());
        std::size_t legacyIndex = 0;
        for (CandidateMeta& mixedCandidate : mixed_full_list) {
            while (legacyIndex < full_list.size() &&
                   !MixedOutranksLegacy(mixedCandidate, full_list[legacyIndex])) {
                merged.push_back(std::move(full_list[legacyIndex++]));
            }
            merged.push_back(std::move(mixedCandidate));
        }
        while (legacyIndex < full_list.size()) {
            merged.push_back(std::move(full_list[legacyIndex++]));
        }
        full_list = std::move(merged);
    }

    if (hoist_service_top_duplicate && !full_list.empty()) {
        auto it = std::find_if(full_list.begin(), full_list.end(),
            [&](const CandidateMeta& candidate) {
                return candidate.source == CandidateSource::Legacy &&
                       candidate.stable_id == hoisted_legacy_id;
            });
        if (it != full_list.end() && it != full_list.begin()) {
            CandidateMeta hoisted = std::move(*it);
            full_list.erase(it);
            full_list.insert(full_list.begin(), std::move(hoisted));
        }
    }

    // Preserve bounded explicit-user-learning mixed candidates that fall just
    // beyond the ordinary full quota. They stay recallable inside the final
    // max_total without displacing protected legacy exact/direct completions.
    std::vector<CandidateMeta> protected_user_mixed;
    if (max_full > 0 && full_list.size() > max_full) {
        for (auto it = full_list.begin() + static_cast<std::ptrdiff_t>(max_full);
             it != full_list.end();) {
            if (it->source == CandidateSource::Mixed &&
                it->mixed_user_priority) {
                protected_user_mixed.push_back(std::move(*it));
                it = full_list.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Preserve the strongest predictive completion when the ordinary quota
    // would cut it. It is appended at the quota edge instead of being promoted
    // ahead of higher-ranked exact words or shorter completions.
    CandidateMeta protected_completion;
    bool has_protected_completion = false;
    if (max_full > 0) {
        auto best_predictive = full_list.end();
        for (auto it = full_list.begin(); it != full_list.end(); ++it) {
            if (!it->score.predictive_completion) continue;
            if (best_predictive == full_list.end() ||
                BetterFullCandidate(*it, *best_predictive)) {
                best_predictive = it;
            }
        }
        if (best_predictive != full_list.end() &&
            static_cast<std::size_t>(best_predictive - full_list.begin()) >=
                max_full) {
            protected_completion = std::move(*best_predictive);
            full_list.erase(best_predictive);
            has_protected_completion = true;
        }
    }
    const std::size_t normal_full_limit =
        has_protected_completion ? max_full - 1 : max_full;
    if (full_list.size() > normal_full_limit) {
        full_list.resize(normal_full_limit);
    }
    for (CandidateMeta& candidate : protected_user_mixed) {
        full_list.push_back(std::move(candidate));
    }
    if (has_protected_completion) {
        full_list.push_back(std::move(protected_completion));
    }

    const std::size_t normal_syllable_limit =
        full_list.empty() ? std::numeric_limits<std::size_t>::max()
                          : full_list.front().consumed_syllable.end;
    const std::size_t full_syllable_limit = normal_syllable_limit;
    const std::string full_anchor =
        full_list.empty() ? std::string() : full_list.front().text;
    const bool has_exact_full_word = std::any_of(
        full_list.begin(), full_list.end(),
        [](const CandidateMeta& candidate) {
            return candidate.source == CandidateSource::Legacy &&
                   GetFullCandidateRank(candidate) == FullCandidateRank::ExactWord;
        });

    std::unordered_map<std::string, CandidateMeta> prefixes;
    for (CandidateMeta& candidate : lattice.prefixes) {
        if (candidate.consumed_syllable.end >= full_syllable_limit) {
            continue;
        }
        AddBestBySpan(prefixes, std::move(candidate));
    }
    std::vector<CandidateMeta> prefix_list = Materialize(prefixes);
    std::sort(prefix_list.begin(), prefix_list.end(),
        [](const CandidateMeta& left, const CandidateMeta& right) {
            if (left.consumed_syllable.end != right.consumed_syllable.end) {
                return left.consumed_syllable.end < right.consumed_syllable.end;
            }
            if (left.score.token_count != right.score.token_count) {
                return left.score.token_count < right.score.token_count;
            }
            if (left.score.total_score != right.score.total_score) {
                return left.score.total_score > right.score.total_score;
            }
            if (left.score.user_frequency != right.score.user_frequency) {
                return left.score.user_frequency > right.score.user_frequency;
            }
            return left.text < right.text;
        });
    // One representative per consumed boundary first, then deeper-boundary
    // alternates. This yields the Microsoft-style ordering where a full
    // sentence is followed by 你, then alternatives at ni+jin.
    std::vector<CandidateMeta> ordered_prefixes;
    ordered_prefixes.reserve(prefix_list.size());
    std::unordered_map<std::size_t, std::vector<std::size_t>> by_boundary;
    for (std::size_t i = 0; i < prefix_list.size(); ++i) {
        by_boundary[prefix_list[i].consumed_syllable.end].push_back(i);
    }
    std::vector<std::size_t> boundaries;
    boundaries.reserve(by_boundary.size());
    for (const auto& kv : by_boundary) {
        boundaries.push_back(kv.first);
    }
    std::sort(boundaries.begin(), boundaries.end());
    std::unordered_set<std::size_t> used_indices;
    std::vector<std::size_t> ordered_boundaries = boundaries;
    if (!has_exact_full_word) {
        std::reverse(ordered_boundaries.begin(), ordered_boundaries.end());
    }
    for (std::size_t boundary : ordered_boundaries) {
        const auto& indices = by_boundary[boundary];
        if (indices.empty()) continue;
        std::size_t best = indices.front();
        for (std::size_t candidateIndex : indices) {
            const CandidateMeta& candidate = prefix_list[candidateIndex];
            const CandidateMeta& current = prefix_list[best];
            const bool candidateAnchored =
                !full_anchor.empty() && StartsWith(full_anchor, candidate.text);
            const bool currentAnchored =
                !full_anchor.empty() && StartsWith(full_anchor, current.text);
            if (candidateAnchored != currentAnchored) {
                if (candidateAnchored) best = candidateIndex;
                continue;
            }
            if (candidate.score.token_count != current.score.token_count) {
                if (candidate.score.token_count < current.score.token_count) {
                    best = candidateIndex;
                }
                continue;
            }
            if (candidate.score.total_score != current.score.total_score) {
                if (candidate.score.total_score > current.score.total_score) {
                    best = candidateIndex;
                }
                continue;
            }
            if (candidate.text < current.text) best = candidateIndex;
        }
        if (used_indices.count(best)) continue;
        ordered_prefixes.push_back(std::move(prefix_list[best]));
        used_indices.insert(best);
    }

    const std::string anchor_prefix = ordered_prefixes.empty()
        ? std::string()
        : ordered_prefixes.front().text;
    std::vector<CandidateMeta> consistent_rest;
    std::vector<CandidateMeta> other_rest;
    for (auto boundaryIt = boundaries.rbegin(); boundaryIt != boundaries.rend(); ++boundaryIt) {
        for (std::size_t index : by_boundary[*boundaryIt]) {
            if (used_indices.count(index)) continue;
            CandidateMeta candidate = std::move(prefix_list[index]);
            if (!anchor_prefix.empty() &&
                candidate.text.compare(0, anchor_prefix.size(), anchor_prefix) == 0) {
                consistent_rest.push_back(std::move(candidate));
            } else {
                other_rest.push_back(std::move(candidate));
            }
        }
    }
    std::sort(consistent_rest.begin(), consistent_rest.end(),
        [](const CandidateMeta& left, const CandidateMeta& right) {
            if (left.score.token_count != right.score.token_count) {
                return left.score.token_count < right.score.token_count;
            }
            if (left.score.total_score != right.score.total_score) {
                return left.score.total_score > right.score.total_score;
            }
            return left.text < right.text;
        });
    for (CandidateMeta& candidate : consistent_rest) {
        ordered_prefixes.push_back(std::move(candidate));
    }
    for (CandidateMeta& candidate : other_rest) {
        ordered_prefixes.push_back(std::move(candidate));
    }
    prefix_list = std::move(ordered_prefixes);

    // Mixed prefixes are supplementary only: they never replace a legacy
    // prefix representative. Remove span duplicates against every legacy pool,
    // then append them after the legacy ordered prefixes and apply the shared
    // max_prefix quota.
    std::unordered_set<std::string> legacy_all_span_keys = legacy_full_span_keys;
    std::unordered_set<std::string> legacy_prefix_span_keys;
    for (const CandidateMeta& candidate : prefix_list) {
        const std::string key = MixedSpanKey(candidate);
        legacy_prefix_span_keys.insert(key);
        legacy_all_span_keys.insert(key);
    }
    for (const CandidateMeta& candidate : fallback) {
        legacy_all_span_keys.insert(MixedSpanKey(candidate));
    }

    // Preserve canonical metadata when a mixed duplicate loses to a legacy
    // candidate. The visible candidate remains legacy for ordering/rank, but
    // the canonical key and real syllable boundaries survive for T5 commit and
    // learning.
    std::unordered_map<std::string, CandidateMeta*> legacy_span_targets;
    for (CandidateMeta& candidate : full_list) {
        if (candidate.source == CandidateSource::Legacy) {
            legacy_span_targets.emplace(MixedSpanKey(candidate), &candidate);
        }
    }
    for (CandidateMeta& candidate : prefix_list) {
        if (candidate.source == CandidateSource::Legacy) {
            legacy_span_targets.emplace(MixedSpanKey(candidate), &candidate);
        }
    }
    for (CandidateMeta& candidate : fallback) {
        if (candidate.source == CandidateSource::Legacy) {
            legacy_span_targets.emplace(MixedSpanKey(candidate), &candidate);
        }
    }
    for (CandidateMeta& candidate : full_list) {
        if (candidate.source != CandidateSource::Mixed) continue;
        const auto it = legacy_span_targets.find(MixedSpanKey(candidate));
        if (it != legacy_span_targets.end()) {
            MergeMixedCanonicalMetadata(*it->second, candidate);
        }
    }
    for (const CandidateMeta& candidate : mixed_prefix_list) {
        const auto it = legacy_span_targets.find(MixedSpanKey(candidate));
        if (it != legacy_span_targets.end()) {
            MergeMixedCanonicalMetadata(*it->second, candidate);
        }
    }

    std::unordered_set<std::string> mixed_full_span_keys;
    for (const CandidateMeta& candidate : full_list) {
        if (candidate.source == CandidateSource::Mixed) {
            mixed_full_span_keys.insert(MixedSpanKey(candidate));
        }
    }
    mixed_prefix_list.erase(
        std::remove_if(mixed_prefix_list.begin(), mixed_prefix_list.end(),
            [&](const CandidateMeta& candidate) {
                if (candidate.consumed_syllable.end >= full_syllable_limit) {
                    return true;
                }
                const std::string key = MixedSpanKey(candidate);
                return legacy_all_span_keys.count(key) != 0 ||
                       mixed_full_span_keys.count(key) != 0;
            }),
        mixed_prefix_list.end());
    if (prefix_list.size() > max_prefix) {
        prefix_list.resize(max_prefix);
    }
    const std::size_t mixed_prefix_limit =
        max_prefix > prefix_list.size() ? max_prefix - prefix_list.size() : 0;
    if (mixed_prefix_list.size() > mixed_prefix_limit) {
        mixed_prefix_list.resize(mixed_prefix_limit);
    }

    // Remove mixed full entries that duplicate a legacy prefix or fallback
    // span. Legacy full duplicates were already removed above.
    full_list.erase(
        std::remove_if(full_list.begin(), full_list.end(),
            [&](const CandidateMeta& candidate) {
                if (candidate.source != CandidateSource::Mixed) return false;
                const std::string key = MixedSpanKey(candidate);
                return legacy_prefix_span_keys.count(key) != 0 ||
                       legacy_all_span_keys.count(key) != 0;
            }),
        full_list.end());

    std::unordered_set<std::string> seen_legacy_text;
    std::unordered_set<std::string> seen_mixed_span;
    std::vector<CandidateMeta> result;
    result.reserve(std::min(max_total, full_list.size() + prefix_list.size() +
                                     mixed_prefix_list.size() + fallback.size()));
    auto append = [&](std::vector<CandidateMeta>& candidates) {
        for (CandidateMeta& candidate : candidates) {
            if (result.size() >= max_total) {
                return;
            }
            if (candidate.source == CandidateSource::Mixed) {
                const std::string span = MixedSpanKey(candidate);
                if (!seen_mixed_span.insert(span).second) continue;
            } else if (!seen_legacy_text.insert(candidate.text).second) {
                continue;
            }
            result.push_back(std::move(candidate));
        }
    };
    // Retain the established legacy display priority. Mixed dictionary/
    // composition candidates occupy the layer after legacy exact/direct/
    // coherent candidates and before legacy fragment/speculative candidates.
    // Same-text mixed copies were already removed when their raw span matched
    // a legacy candidate; mixed copies with a different span remain distinct.
    std::vector<CandidateMeta> exact_full_words;
    std::vector<CandidateMeta> direct_completions;
    std::vector<CandidateMeta> remaining_full;
    exact_full_words.reserve(full_list.size());
    direct_completions.reserve(full_list.size());
    remaining_full.reserve(full_list.size());
    for (CandidateMeta& candidate : full_list) {
        const bool legacy_exact =
            candidate.source == CandidateSource::Legacy &&
            candidate.score.token_count == 1;
        const bool legacy_direct =
            candidate.source == CandidateSource::Legacy &&
            candidate.score.predictive_completion &&
            candidate.score.direct_dictionary_completion;
        if (legacy_exact) {
            exact_full_words.push_back(std::move(candidate));
        } else if (legacy_direct) {
            direct_completions.push_back(std::move(candidate));
        } else {
            remaining_full.push_back(std::move(candidate));
        }
    }

    if (!exact_full_words.empty()) {
        append(exact_full_words);
        append(prefix_list);
        append(direct_completions);
        append(remaining_full);
    } else if (!direct_completions.empty()) {
        append(direct_completions);
        append(prefix_list);
        append(remaining_full);
    } else {
        if (!remaining_full.empty()) {
            CandidateMeta promoted = std::move(remaining_full.front());
            remaining_full.erase(remaining_full.begin());
            std::vector<CandidateMeta> promoted_list;
            promoted_list.push_back(std::move(promoted));
            append(promoted_list);
            append(prefix_list);
            append(remaining_full);
        } else {
            append(prefix_list);
        }
    }
    // Mixed prefix candidates are supplementary: keep them after full-span
    // candidates so a short partial mixed match cannot displace a complete
    // mixed word such as mtian's 每天/明天.
    append(mixed_prefix_list);
    append(fallback);
    return result;
}

