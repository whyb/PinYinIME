// dll/lattice_decoder.cpp — Word-lattice decoding over syllable paths
#include "lattice_decoder.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>

namespace {

constexpr std::size_t kBeamPerSyllable = 16;
constexpr std::size_t kMaxWordKeyBytes = 32;
constexpr double kAdditionalTokenPenalty = 1.0;

std::size_t Utf8CharCount(const std::string& text) {
    std::size_t count = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

struct State {
    std::string text;
    std::int64_t system_frequency = 0;
    std::int64_t user_frequency = 0;
    double system_frequency_score = 0.0;
    double user_frequency_score = 0.0;
    double path_score = 0.0;
    int token_count = 0;
};

CandidateSpan RawPrefixSpan(
    const SyllablePath& path,
    std::size_t syllable_end) {
    CandidateSpan span;
    if (syllable_end == 0 || syllable_end > path.syllables.size()) {
        return span;
    }
    const SyllableNode& last = path.syllables[syllable_end - 1];
    span.begin = path.syllables.front().raw_begin;
    span.end = last.raw_end;
    span.valid = path.syllables.front().raw_span_valid && last.raw_span_valid;
    return span;
}

CandidateMeta MakeCandidate(
    std::string text,
    CandidateType type,
    const CandidateSpan& raw_span,
    std::size_t syllable_end,
    const State& state) {
    CandidateMeta candidate;
    candidate.text = std::move(text);
    candidate.type = type;
    candidate.consumed_raw = raw_span;
    candidate.consumed_syllable.begin = 0;
    candidate.consumed_syllable.end = syllable_end;
    candidate.consumed_syllable.valid = true;
    candidate.score.system_frequency = state.system_frequency;
    candidate.score.user_frequency = state.user_frequency;
    candidate.score.system_frequency_score = state.system_frequency_score;
    candidate.score.user_frequency_score = state.user_frequency_score;
    candidate.score.path_score = state.path_score;
    candidate.score.total_score = state.path_score;
    candidate.score.token_count = state.token_count;
    candidate.stable_id = MakeStableCandidateId(
        candidate.type,
        candidate.text,
        candidate.consumed_raw,
        candidate.consumed_syllable);
    return candidate;
}

void AddOrReplaceBest(
    std::unordered_map<std::string, CandidateMeta>& candidates,
    CandidateMeta candidate) {
    const std::string key =
        std::to_string(static_cast<int>(candidate.type)) + "|" +
        std::to_string(candidate.consumed_raw.begin) + "|" +
        std::to_string(candidate.consumed_raw.end) + "|" +
        std::to_string(candidate.consumed_syllable.begin) + "|" +
        std::to_string(candidate.consumed_syllable.end) + "|" +
        candidate.text;
    auto it = candidates.find(key);
    if (it == candidates.end() ||
        candidate.score.token_count < it->second.score.token_count ||
        (candidate.score.token_count == it->second.score.token_count &&
         candidate.score.total_score > it->second.score.total_score)) {
        candidates[key] = std::move(candidate);
    }
}

void PruneStates(std::vector<State>& states) {
    if (states.size() <= kBeamPerSyllable) {
        return;
    }
    std::sort(states.begin(), states.end(), [](const State& left, const State& right) {
        if (left.token_count != right.token_count) {
            return left.token_count < right.token_count;
        }
        if (left.path_score != right.path_score) {
            return left.path_score > right.path_score;
        }
        return left.text < right.text;
    });

    std::vector<State> unique;
    unique.reserve(kBeamPerSyllable);
    std::unordered_map<std::string, std::size_t> seen;
    for (State& state : states) {
        auto [it, inserted] = seen.emplace(state.text, unique.size());
        if (!inserted) {
            continue;
        }
        unique.push_back(std::move(state));
        if (unique.size() == kBeamPerSyllable) {
            break;
        }
    }
    states = std::move(unique);
}

} // namespace

LatticeResult LatticeDecoder::Decode(
    const SyllableGraph& graph,
    std::size_t max_full_candidates,
    std::size_t max_prefixes_per_boundary,
    const ExactLexiconLookup& lookup) {
    LatticeResult result;
    if (graph.empty() || !lookup) {
        return result;
    }

    std::unordered_map<std::string, std::vector<LexiconEntry>> exact_cache;
    std::unordered_map<std::string, CandidateMeta> full_candidates;
    std::unordered_map<std::string, CandidateMeta> prefix_candidates;
    std::unordered_map<std::size_t, std::size_t> prefix_count_by_boundary;

    for (const SyllablePath& path : graph.paths()) {
        const std::size_t syllable_count = path.syllables.size();
        std::vector<std::vector<State>> states(syllable_count + 1);
        states[0].push_back(State{});

        for (std::size_t begin = 0; begin < syllable_count; ++begin) {
            PruneStates(states[begin]);
            if (states[begin].empty()) {
                continue;
            }

            for (std::size_t end = begin + 1; end <= syllable_count; ++end) {
                const std::size_t key_begin = path.syllables[begin].canonical_begin;
                const std::size_t key_end = path.syllables[end - 1].canonical_end;
                if (key_end - key_begin > kMaxWordKeyBytes) {
                    break;
                }

                const std::string key =
                    path.canonical_key.substr(key_begin, key_end - key_begin);
                auto cache_it = exact_cache.find(key);
                if (cache_it == exact_cache.end()) {
                    cache_it = exact_cache.emplace(key, lookup(key)).first;
                }
                if (cache_it->second.empty()) {
                    continue;
                }

                const std::size_t consumed_syllables = end - begin;
                const CandidateSpan raw_span = RawPrefixSpan(path, end);
                for (const LexiconEntry& entry : cache_it->second) {
                    if (Utf8CharCount(entry.word) != consumed_syllables) {
                        continue;
                    }

                    const double system_score =
                        std::log1p(static_cast<double>(entry.system_frequency));
                    const double user_score =
                        std::log1p(static_cast<double>(entry.user_frequency));
                    for (const State& base : states[begin]) {
                        State next = base;
                        next.text += entry.word;
                        next.system_frequency += entry.system_frequency;
                        next.user_frequency += entry.user_frequency;
                        next.system_frequency_score += system_score;
                        next.user_frequency_score += user_score;
                        next.path_score += system_score + user_score;
                        if (next.token_count > 0) {
                            next.path_score -= kAdditionalTokenPenalty;
                        }
                        ++next.token_count;
                        states[end].push_back(next);

                        if (end < syllable_count) {
                            CandidateMeta prefix = MakeCandidate(
                                next.text, CandidateType::Prefix, raw_span, end, next);
                            const std::size_t count =
                                prefix_count_by_boundary[end]++;
                            if (count < max_prefixes_per_boundary * 8) {
                                AddOrReplaceBest(prefix_candidates, std::move(prefix));
                            }
                        }
                    }
                }
            }
        }

        PruneStates(states[syllable_count]);
        for (const State& state : states[syllable_count]) {
            CandidateMeta full = MakeCandidate(
                state.text,
                CandidateType::FullSentence,
                RawPrefixSpan(path, syllable_count),
                syllable_count,
                state);
            AddOrReplaceBest(full_candidates, std::move(full));
        }
    }

    result.full_sentence.reserve(std::min(max_full_candidates, full_candidates.size()));
    for (auto& kv : full_candidates) {
        result.full_sentence.push_back(std::move(kv.second));
    }
    std::sort(result.full_sentence.begin(), result.full_sentence.end(),
        [](const CandidateMeta& left, const CandidateMeta& right) {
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
    if (result.full_sentence.size() > max_full_candidates) {
        result.full_sentence.resize(max_full_candidates);
    }

    result.prefixes.reserve(prefix_candidates.size());
    for (auto& kv : prefix_candidates) {
        result.prefixes.push_back(std::move(kv.second));
    }
    std::sort(result.prefixes.begin(), result.prefixes.end(),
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

    // Keep only the strongest candidates for each consumed boundary. The
    // assembler performs global dedupe and final paging.
    std::vector<CandidateMeta> limited_prefixes;
    limited_prefixes.reserve(result.prefixes.size());
    std::unordered_map<std::size_t, std::size_t> kept;
    for (auto& candidate : result.prefixes) {
        std::size_t& count = kept[candidate.consumed_syllable.end];
        if (count >= max_prefixes_per_boundary) {
            continue;
        }
        ++count;
        limited_prefixes.push_back(std::move(candidate));
    }
    result.prefixes = std::move(limited_prefixes);
    return result;
}

