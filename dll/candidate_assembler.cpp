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
    FragmentComposition = 3,
    SpeculativeCompletion = 4,
};

FullCandidateRank GetFullCandidateRank(const CandidateMeta& candidate) {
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
    if (left_rank == FullCandidateRank::DictionaryCompletion) {
        if (left.score.completion_character_count !=
            right.score.completion_character_count) {
            return left.score.completion_character_count <
                   right.score.completion_character_count;
        }
    } else if (left.score.token_count != right.score.token_count) {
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
    if (it == target.end() ||
        candidate.score.token_count < it->second.score.token_count ||
        (candidate.score.token_count == it->second.score.token_count &&
         candidate.score.total_score > it->second.score.total_score)) {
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

std::vector<CandidateMeta> CandidateAssembler::Assemble(
    LatticeResult lattice,
    std::vector<CandidateMeta> fallback,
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
            return candidate.score.token_count == 1;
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
    if (prefix_list.size() > max_prefix) {
        prefix_list.resize(max_prefix);
    }

    std::unordered_set<std::string> seen_text;
    std::vector<CandidateMeta> result;
    result.reserve(std::min(max_total, full_list.size() + prefix_list.size() + fallback.size()));
    auto append = [&](std::vector<CandidateMeta>& candidates) {
        for (CandidateMeta& candidate : candidates) {
            if (result.size() >= max_total) {
                return;
            }
            if (!seen_text.insert(candidate.text).second) {
                continue;
            }
            result.push_back(std::move(candidate));
        }
    };
    // When no exact whole-input word exists (incomplete input such as j,
    // jiangze, or jiangzeminz), direct dictionary completions lead partial
    // prefixes and are grouped by visible character count before weight. When
    // an exact word exists, keep the established exact -> prefix -> longer
    // completion order so complete inputs such as shangwu are not drowned by
    // predictive extensions. The best composition still leads when neither an
    // exact word nor a direct completion exists.
    std::vector<CandidateMeta> exact_full_words;
    std::vector<CandidateMeta> direct_completions;
    std::vector<CandidateMeta> composed_full_sentences;
    exact_full_words.reserve(full_list.size());
    direct_completions.reserve(full_list.size());
    composed_full_sentences.reserve(full_list.size());
    for (CandidateMeta& candidate : full_list) {
        if (candidate.score.token_count == 1) {
            exact_full_words.push_back(std::move(candidate));
        } else if (candidate.score.predictive_completion &&
                   candidate.score.direct_dictionary_completion) {
            direct_completions.push_back(std::move(candidate));
        } else {
            composed_full_sentences.push_back(std::move(candidate));
        }
    }

    CandidateMeta promoted_composition;
    bool has_promoted_composition = false;
    if (exact_full_words.empty() && direct_completions.empty() &&
        !composed_full_sentences.empty()) {
        promoted_composition = std::move(composed_full_sentences.front());
        composed_full_sentences.erase(composed_full_sentences.begin());
        has_promoted_composition = true;
    }

    std::vector<CandidateMeta> promoted_list;
    if (has_promoted_composition) {
        promoted_list.push_back(std::move(promoted_composition));
    }
    if (exact_full_words.empty()) {
        append(promoted_list);
        append(direct_completions);
        append(prefix_list);
    } else {
        append(exact_full_words);
        append(prefix_list);
        append(direct_completions);
    }
    append(composed_full_sentences);
    append(fallback);
    return result;
}

