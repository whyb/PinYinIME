// service/mixed_matcher.cpp — bounded mixed-pinyin Trie search.
#include "mixed_matcher.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace pinyin_mixed {
namespace {

using Clock = std::chrono::steady_clock;
constexpr size_t kMaxSyllables = kMixedIndexMaxSyllables;

struct RawMatch {
    uint32_t word_offset = 0;
    int32_t frequency = 0;
    uint32_t end = 0;
    uint16_t syllable_count = 0;
    uint8_t initial_count = 0;
    std::array<uint16_t, kMaxSyllables> syllables{};
};

struct Match {
    uint32_t word_offset = 0;
    int32_t frequency = 0;
    uint32_t end = 0;
    uint16_t syllable_count = 0;
    uint16_t word_bytes = 0;
    uint8_t initial_count = 0;
    uint8_t word_chars = 0;
    const char* word = nullptr;
    std::array<uint16_t, kMaxSyllables> syllables{};
};

struct HeapItem {
    uint32_t node = 0;
    uint32_t pos = 0;
    uint16_t depth = 0;
    uint16_t initial_count = 0;
    uint32_t bound = 0;
    uint64_t order = 0;
    std::array<uint16_t, kMaxSyllables> syllables{};
};

struct BeamState {
    std::string text;
    std::array<uint16_t, kMaxSyllables> syllables{};
    double score = 0.0;
    int32_t min_frequency = 0;
    uint16_t last_raw_len = 0;
    uint16_t syllable_count = 0;
    uint8_t tokens = 0;
    uint8_t initial_count = 0;
};

bool HasCrossingBoundary(const std::vector<uint32_t>& boundaries,
                         uint32_t begin, uint32_t end) {
    if (begin + 1 >= end || boundaries.empty()) return false;
    const auto it = std::lower_bound(boundaries.begin(), boundaries.end(), begin + 1);
    return it != boundaries.end() && *it < end;
}

std::string CanonicalKeyOf(const std::array<uint16_t, kMaxSyllables>& syllables,
                           uint16_t count) {
    std::string result;
    for (uint16_t i = 0; i < count; ++i) {
        const std::string_view syllable = pinyin_syllables::kSyllables[syllables[i]];
        result.append(syllable.data(), syllable.size());
    }
    return result;
}

std::string CanonicalSyllablesOf(const std::array<uint16_t, kMaxSyllables>& syllables,
                                 uint16_t count) {
    std::string result;
    for (uint16_t i = 0; i < count; ++i) {
        if (i > 0) result.push_back('+');
        const std::string_view syllable = pinyin_syllables::kSyllables[syllables[i]];
        result.append(syllable.data(), syllable.size());
    }
    return result;
}

bool SyllablesLess(const std::array<uint16_t, kMaxSyllables>& left,
                   uint16_t leftCount,
                   const std::array<uint16_t, kMaxSyllables>& right,
                   uint16_t rightCount) {
    const uint16_t common = (std::min)(leftCount, rightCount);
    for (uint16_t i = 0; i < common; ++i) {
        if (left[i] != right[i]) return left[i] < right[i];
    }
    return leftCount < rightCount;
}

size_t Utf8CharCount(const std::string& text) {
    size_t count = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xC0u) != 0x80u) ++count;
    }
    return count;
}

double TokenScore(int32_t frequency, size_t chars) {
    return std::log((static_cast<double>((std::max)(1, frequency)) + 1.0) / 1.0e7) -
           8.0 + static_cast<double>(chars);
}

bool SameBeamIdentity(const BeamState& left, const BeamState& right) {
    if (left.text != right.text || left.tokens != right.tokens ||
        left.syllable_count != right.syllable_count) {
        return false;
    }
    return left.syllable_count == 0 ||
           std::memcmp(left.syllables.data(), right.syllables.data(),
                       static_cast<size_t>(left.syllable_count) * sizeof(uint16_t)) == 0;
}

size_t PruneBeam(std::vector<BeamState>& states, size_t limit) {
    if (limit == 0) {
        const size_t dropped = states.size();
        states.clear();
        return dropped;
    }
    if (states.size() <= limit) return 0;

    std::sort(states.begin(), states.end(), [](const BeamState& left,
                                               const BeamState& right) {
        if (left.score != right.score) return left.score > right.score;
        if (left.tokens != right.tokens) return left.tokens < right.tokens;
        if (left.text != right.text) return left.text < right.text;
        return SyllablesLess(left.syllables, left.syllable_count,
                             right.syllables, right.syllable_count);
    });

    std::vector<BeamState> out;
    out.reserve(limit);
    std::vector<uint8_t> used(states.size(), 0);
    std::unordered_set<uint64_t> seen_shape;
    seen_shape.reserve(limit * 2 + 1);

    auto add = [&](size_t index) -> bool {
        for (const BeamState& existing : out) {
            if (SameBeamIdentity(existing, states[index])) return false;
        }
        used[index] = 1;
        out.push_back(std::move(states[index]));
        return true;
    };

    for (size_t i = 0; i < states.size() && out.size() < limit; ++i) {
        const uint64_t shape = (static_cast<uint64_t>(states[i].last_raw_len) << 32) |
                               states[i].tokens;
        if (!seen_shape.insert(shape).second) continue;
        if (add(i)) {
            // Keep shape diversity for the first pass only.
        }
    }
    for (size_t i = 0; i < states.size() && out.size() < limit; ++i) {
        if (used[i]) continue;
        add(i);
    }

    const size_t dropped = states.size() - out.size();
    states = std::move(out);
    return dropped;
}

bool ValidMixedInput(const MixedInput& input) {
    if (input.raw.empty()) return false;
    for (unsigned char ch : input.raw) {
        if (ch < 'a' || ch > 'z') return false;
    }
    uint32_t previous = 0;
    for (uint32_t boundary : input.boundaries) {
        if (boundary == 0 || boundary >= input.raw.size() || boundary <= previous) {
            return false;
        }
        previous = boundary;
    }
    return true;
}

} // namespace

bool MixedMatcher::attach(const MixedIndexReader& index,
                          const BinaryDictReader& dict,
                          std::string* error) {
    m_index = nullptr;
    m_dict = nullptr;
    m_ready = false;
    if (!index.isReady()) {
        SetMixedError(error, "mixed index reader is not ready");
        return false;
    }
    if (!dict.isReady()) {
        SetMixedError(error, "source dictionary reader is not ready");
        return false;
    }
    const MixedIndexHeader& header = index.header();
    if (header.source_dict_entry_count != dict.entryCount() ||
        header.source_dict_key_count != dict.stateCount()) {
        SetMixedError(error, "mixed index and dictionary counts do not match");
        return false;
    }
    m_index = &index;
    m_dict = &dict;
    m_ready = true;
    if (error) error->clear();
    return true;
}
namespace {

MixedSearchReply SearchOnce(const MixedIndexReader& index,
                            const BinaryDictReader& dict,
                            const MixedInput& input,
                            const MixedSearchOptions& options,
                            Clock::time_point deadline) {
    MixedSearchReply reply;
    const std::string& raw = input.raw;
    const uint32_t rawLength = static_cast<uint32_t>(raw.size());
    const uint32_t maxCandidates = (std::max)(1u, options.max_candidates);
    const uint32_t maxPrefixCandidates = (std::max)(1u, options.max_prefix_candidates);
    const uint32_t beamWidth = (std::max)(1u, options.beam_width);

    const MixedIndexNode* nodes = index.nodes();
    const MixedIndexEdge* edges = index.edges();
    const MixedIndexTerm* terms = index.terms();

    uint64_t totalPushed = 0;
    uint64_t statesExpanded = 0;
    uint64_t rawMatches = 0;
    uint64_t storedMatches = 0;
    uint64_t beamPruned = 0;
    uint64_t transitions = 0;
    bool stateBudgetHit = false;
    bool deadlineHit = false;
    bool matchTruncated = false;
    bool candidateTruncated = false;
    bool stopSearch = false;
    uint16_t bestRawEnd = 0;

    auto nowExpired = [&]() -> bool { return Clock::now() >= deadline; };

    auto filterRawMatches = [&](std::vector<RawMatch>& local,
                                std::vector<Match>* out) {
        out->clear();
        if (local.empty()) return;
        std::sort(local.begin(), local.end(), [](const RawMatch& left, const RawMatch& right) {
            if (left.frequency != right.frequency) return left.frequency > right.frequency;
            if (left.end != right.end) return left.end < right.end;
            if (left.syllable_count != right.syllable_count) {
                return left.syllable_count < right.syllable_count;
            }
            if (left.initial_count != right.initial_count) {
                return left.initial_count < right.initial_count;
            }
            return left.word_offset < right.word_offset;
        });

        const uint32_t perStartLimit = (std::max)(1u, options.max_matches_per_start);
        const uint32_t perEndLimit = (std::max)(1u, options.max_matches_per_end);
        const uint32_t perGroupLimit = (std::max)(1u, options.max_matches_per_end_syllable);
        const uint32_t totalLimit = options.max_total_matches;
        const size_t groupCount = (static_cast<size_t>(rawLength) + 1) * 17;
        const uint32_t completeEndLimit = (std::max)(
            perEndLimit, (std::max)(1u, options.max_candidates));
        std::vector<uint8_t> chosen(local.size(), 0);
        std::vector<uint32_t> perEnd(rawLength + 1, 0);
        std::vector<uint32_t> perGroup(groupCount, 0);
        auto append = [&](size_t i) -> bool {
            const RawMatch& m = local[i];
            if (m.frequency <= 0 || m.end == 0 || m.end > rawLength ||
                m.syllable_count == 0 || m.syllable_count > 16) {
                return false;
            }
            if (storedMatches >= totalLimit) {
                matchTruncated = true;
                stopSearch = true;
                return false;
            }
            const char* word = dict.getWord(m.word_offset);
            if (!word || word[0] == '\0') return false;
            Match match;
            match.word_offset = m.word_offset;
            match.frequency = m.frequency;
            match.end = m.end;
            match.syllable_count = m.syllable_count;
            match.word_bytes = static_cast<uint16_t>(std::strlen(word));
            match.initial_count = m.initial_count;
            match.word = word;
            match.word_chars = static_cast<uint8_t>(Utf8CharCount(word));
            match.syllables = m.syllables;
            out->push_back(std::move(match));
            ++storedMatches;
            const size_t group = static_cast<size_t>(m.end) * 17 + m.syllable_count;
            ++perEnd[m.end];
            ++perGroup[group];
            chosen[i] = 1;
            return true;
        };

        // Coverage first: keep the highest-frequency representative for every
        // reachable raw end before spending remaining quota on score/frequency.
        // The previous implementation spent the entire per-start quota on one
        // entry per (end, syllable_count) group, which could starve deeper
        // matches (and therefore whole-word and two-token phrase paths).
        for (size_t i = 0; i < local.size() && out->size() < perStartLimit; ++i) {
            if (chosen[i] || stopSearch) continue;
            const RawMatch& m = local[i];
            if (m.end == 0 || m.end > rawLength) continue;
            if (perEnd[m.end] != 0) continue;
            append(i);
        }

        // Fill the rest in frequency order while preserving per-end and
        // per-(end, syllable_count) diversity. Complete matches get the full
        // candidate quota so exact words do not lose to unrelated prefixes.
        for (size_t i = 0; i < local.size() && out->size() < perStartLimit; ++i) {
            if (chosen[i] || stopSearch) continue;
            const RawMatch& m = local[i];
            if (m.end > rawLength || m.syllable_count > 16) continue;
            const size_t group = static_cast<size_t>(m.end) * 17 + m.syllable_count;
            const uint32_t endLimit = (m.end == rawLength) ? completeEndLimit : perEndLimit;
            if (perEnd[m.end] >= endLimit ||
                (m.end != rawLength && perGroup[group] >= perGroupLimit)) {
                matchTruncated = true;
                continue;
            }
            append(i);
        }
        if (local.size() > out->size()) matchTruncated = true;
    };
    const auto pushState = [&](std::vector<HeapItem>& heap,
                               std::unordered_set<uint64_t>& visited,
                               uint32_t& localPushed,
                               uint32_t node,
                               uint32_t pos,
                               uint16_t depth,
                               uint16_t initialCount,
                               const std::array<uint16_t, kMaxSyllables>& previous,
                               uint16_t syllableId) -> bool {
        if (stopSearch) return false;
        if (localPushed >= options.max_states_per_start ||
            totalPushed >= options.max_total_states) {
            stateBudgetHit = true;
            if (totalPushed >= options.max_total_states) stopSearch = true;
            return false;
        }
        if (visited.size() >= options.max_states_per_start) {
            stateBudgetHit = true;
            return false;
        }
        const uint64_t key = (static_cast<uint64_t>(node) << 32) | pos;
        if (!visited.insert(key).second) return true;
        HeapItem item;
        item.node = node;
        item.pos = pos;
        item.depth = depth;
        item.initial_count = initialCount;
        item.bound = nodes[node].max_subtree_frequency;
        item.order = totalPushed;
        item.syllables = previous;
        if (depth > 0) item.syllables[depth - 1] = syllableId;
        heap.push_back(item);
        std::push_heap(heap.begin(), heap.end(), [](const HeapItem& left,
                                                    const HeapItem& right) {
            if (left.bound != right.bound) return left.bound < right.bound;
            return left.order > right.order;
        });
        ++localPushed;
        ++totalPushed;
        return true;
    };

    auto searchFrom = [&](uint32_t start, std::vector<Match>* out) {
        out->clear();
        if (stopSearch || nowExpired()) {
            if (nowExpired()) deadlineHit = true;
            return;
        }
        if (options.max_states_per_start == 0 || options.max_total_states == 0 ||
            options.max_raw_matches_per_start == 0 || options.max_total_matches == 0) {
            stateBudgetHit = true;
            return;
        }

        std::vector<HeapItem> heap;
        heap.reserve((std::min)(static_cast<size_t>(options.max_states_per_start) + 1,
                                static_cast<size_t>(1024)));
        std::unordered_set<uint64_t> visited;
        visited.reserve((std::min)(static_cast<size_t>(options.max_states_per_start) * 2,
                                   static_cast<size_t>(2048)));
        std::vector<RawMatch> rawMatchesLocal;
        rawMatchesLocal.reserve((std::min)(
            static_cast<size_t>(options.max_raw_matches_per_start) +
                static_cast<size_t>(options.max_complete_matches_per_start),
            static_cast<size_t>(2048)));
        const uint32_t perNodeLimit = (std::max)(1u, options.max_terms_per_node);
        const uint32_t prefixLocalLimit = (std::max)(1u, options.max_raw_matches_per_start);
        const uint32_t completeLocalLimit =
            (std::max)(1u, options.max_complete_matches_per_start);
        uint32_t prefixStored = 0;
        uint32_t completeStored = 0;
        uint32_t localPushed = 0;

        HeapItem root;
        root.node = 0;
        root.pos = start;
        root.depth = 0;
        root.initial_count = 0;
        root.bound = nodes[0].max_subtree_frequency;
        root.order = totalPushed;
        heap.push_back(root);
        visited.insert(static_cast<uint64_t>(start));
        ++localPushed;
        ++totalPushed;

        while (!heap.empty()) {
            if (nowExpired()) {
                deadlineHit = true;
                break;
            }
            if (stopSearch) break;
            std::pop_heap(heap.begin(), heap.end(), [](const HeapItem& left,
                                                        const HeapItem& right) {
                if (left.bound != right.bound) return left.bound < right.bound;
                return left.order > right.order;
            });
            const HeapItem current = heap.back();
            heap.pop_back();
            ++statesExpanded;

            const MixedIndexNode& node = nodes[current.node];
            if (current.depth > 0 && node.term_count > 0) {
                const bool complete = (current.pos == rawLength);
                const uint32_t limit = complete ? completeLocalLimit : prefixLocalLimit;
                const uint32_t stored = complete ? completeStored : prefixStored;
                const uint32_t nodeLimit = complete ? completeLocalLimit : perNodeLimit;
                const uint32_t available = stored < limit ? limit - stored : 0u;
                const uint32_t take = (std::min)(node.term_count,
                                                 (std::min)(nodeLimit, available));
                for (uint32_t i = 0; i < take; ++i) {
                    const MixedIndexTerm& term = terms[node.term_begin + i];
                    if (term.frequency <= 0) continue;
                    RawMatch match;
                    match.word_offset = term.word_offset;
                    match.frequency = term.frequency;
                    match.end = current.pos;
                    match.syllable_count = current.depth;
                    match.initial_count = static_cast<uint8_t>(current.initial_count);
                    match.syllables = current.syllables;
                    rawMatchesLocal.push_back(match);
                    if (complete) ++completeStored;
                    else ++prefixStored;
                    ++rawMatches;
                    if (current.pos > bestRawEnd && current.pos <= 0xFFFFu) {
                        bestRawEnd = static_cast<uint16_t>(current.pos);
                    }
                    if (rawMatches >= options.max_total_matches) {
                        matchTruncated = true;
                        stopSearch = true;
                        break;
                    }
                }
                if (take < node.term_count) {
                    // A per-node cap is an intentional diversity bound. Keep
                    // expanding children so deeper complete paths are not
                    // starved by a high-frequency shallow node.
                    matchTruncated = true;
                }
                if (stopSearch) break;
                if (prefixStored >= prefixLocalLimit &&
                    completeStored >= completeLocalLimit) {
                    matchTruncated = true;
                    break;
                }
            }
            if (current.pos >= rawLength ||
                current.depth >= kMixedIndexMaxSyllables) {
                continue;
            }
            const char wanted = raw[current.pos];
            const uint32_t edgeBegin = node.edge_begin;
            const uint32_t edgeEnd = edgeBegin + node.edge_count;
            uint32_t low = edgeBegin;
            uint32_t high = edgeEnd;
            while (low < high) {
                const uint32_t middle = low + (high - low) / 2;
                if (edges[middle].first_char < static_cast<uint8_t>(wanted)) {
                    low = middle + 1;
                } else {
                    high = middle;
                }
            }
            for (uint32_t ei = low;
                 ei < edgeEnd && edges[ei].first_char == static_cast<uint8_t>(wanted);
                 ++ei) {
                const MixedIndexEdge& edge = edges[ei];
                const std::string_view syllable =
                    pinyin_syllables::kSyllables[edge.syllable_id];
                const uint32_t fullEnd =
                    current.pos + static_cast<uint32_t>(syllable.size());
                const bool fullMatches =
                    fullEnd <= rawLength &&
                    !HasCrossingBoundary(input.boundaries, current.pos, fullEnd) &&
                    raw.compare(current.pos, syllable.size(),
                                syllable.data(), syllable.size()) == 0;
                if (fullMatches) {
                    if (!pushState(heap, visited, localPushed, edge.child, fullEnd,
                                   static_cast<uint16_t>(current.depth + 1),
                                   current.initial_count, current.syllables,
                                   edge.syllable_id)) {
                        break;
                    }
                }
                if (options.allow_initial && syllable.size() > 1 &&
                    !HasCrossingBoundary(input.boundaries, current.pos,
                                         current.pos + 1)) {
                    if (!pushState(heap, visited, localPushed, edge.child,
                                   current.pos + 1,
                                   static_cast<uint16_t>(current.depth + 1),
                                   static_cast<uint16_t>(current.initial_count + 1),
                                   current.syllables, edge.syllable_id)) {
                        break;
                    }
                }
            }
            if (stopSearch) break;
        }
        filterRawMatches(rawMatchesLocal, out);
    };
    std::vector<std::vector<Match>> matchesByStart(rawLength);
    std::vector<uint8_t> computed(rawLength, 0);
    auto getMatches = [&](uint32_t pos) -> const std::vector<Match>& {
        if (!computed[pos]) {
            computed[pos] = 1;
            if (!stopSearch && !nowExpired()) {
                searchFrom(pos, &matchesByStart[pos]);
            } else if (nowExpired()) {
                deadlineHit = true;
            }
        }
        return matchesByStart[pos];
    };

    std::vector<std::vector<BeamState>> dp(rawLength + 1);
    dp[0].push_back(BeamState{});
    const size_t bucketLimit = (std::max)(static_cast<size_t>(beamWidth) * 4,
                                          static_cast<size_t>(32));
    for (uint32_t pos = 0; pos < rawLength; ++pos) {
        if (dp[pos].empty()) continue;
        if (nowExpired()) {
            deadlineHit = true;
            break;
        }
        if (stopSearch) break;
        const size_t pruned = PruneBeam(dp[pos], beamWidth);
        beamPruned += pruned;
        const std::vector<Match>& matches = getMatches(pos);
        if (stopSearch || deadlineHit) break;
        if (matches.empty()) continue;

        for (const BeamState& base : dp[pos]) {
            for (const Match& match : matches) {
                if (nowExpired()) {
                    deadlineHit = true;
                    stopSearch = true;
                    break;
                }
                if (transitions >= options.max_dp_transitions) {
                    stateBudgetHit = true;
                    stopSearch = true;
                    break;
                }
                ++transitions;
                if (base.syllable_count + match.syllable_count > kMaxSyllables ||
                    base.text.size() + match.word_bytes > 512) {
                    matchTruncated = true;
                    continue;
                }
                if (match.end <= pos || match.end > rawLength) continue;
                BeamState next;
                next.text.reserve(base.text.size() + match.word_bytes);
                next.text.assign(base.text.data(), base.text.size());
                next.text.append(match.word, match.word_bytes);
                next.syllables = base.syllables;
                std::copy_n(match.syllables.begin(), match.syllable_count,
                            next.syllables.begin() + base.syllable_count);
                next.tokens = static_cast<uint8_t>(base.tokens + 1);
                next.initial_count = static_cast<uint8_t>(
                    base.initial_count + match.initial_count);
                next.syllable_count = static_cast<uint16_t>(
                    base.syllable_count + match.syllable_count);
                next.last_raw_len = static_cast<uint16_t>(match.end - pos);
                next.min_frequency = base.tokens == 0
                    ? match.frequency
                    : (std::min)(base.min_frequency, match.frequency);
                next.score = base.score + TokenScore(match.frequency, match.word_chars) -
                             0.05 * static_cast<double>(match.initial_count);
                if (match.end == rawLength && next.tokens == 1) next.score += 2.0;

                auto& bucket = dp[match.end];
                if (bucket.size() >= bucketLimit * 2) {
                    beamPruned += PruneBeam(bucket, bucketLimit);
                }
                bucket.push_back(std::move(next));
            }
            if (stopSearch || deadlineHit) break;
        }
        if (stopSearch || deadlineHit) break;
    }
    auto makeCandidate = [](const BeamState& state, uint32_t rawEnd,
                            MixedCandidateKind kind) {
        MixedCandidateData candidate;
        candidate.text = state.text;
        candidate.canonical_key = CanonicalKeyOf(state.syllables, state.syllable_count);
        candidate.canonical_syllables =
            CanonicalSyllablesOf(state.syllables, state.syllable_count);
        candidate.frequency = state.min_frequency;
        candidate.raw_begin = 0;
        candidate.raw_end = static_cast<uint16_t>(rawEnd);
        candidate.syllable_count = state.syllable_count;
        candidate.token_count = state.tokens;
        candidate.initial_count = state.initial_count;
        candidate.kind = kind;
        candidate.score = state.score;
        return candidate;
    };

    std::vector<MixedCandidateData> full;
    if (!dp[rawLength].empty()) {
        for (const BeamState& state : dp[rawLength]) {
            if (state.text.empty()) continue;
            full.push_back(makeCandidate(state, rawLength,
                state.tokens <= 1 ? MixedCandidateKind::FullDictionaryWord
                                  : MixedCandidateKind::ComposedSentence));
        }
    }
    // Dedicated two-token coverage pass. A two-word phrase must survive both
    // the intermediate bucket prune and the speech-beam prune at its first
    // word boundary. Reusing the already-filtered match lists lets us add the
    // best complete two-token pairs without widening the general DP beam.
    if (!stopSearch && !deadlineHit && !matchesByStart.empty()) {
        std::vector<std::vector<const Match*>> completePartners(rawLength + 1);
        std::vector<uint8_t> partnersComputed(rawLength + 1, 0);
        struct PairCandidate {
            const Match* first = nullptr;
            const Match* second = nullptr;
            double score = 0.0;
            int32_t frequency = 0;
            uint16_t syllable_count = 0;
            uint8_t initial_count = 0;
        };
        std::vector<PairCandidate> pairs;
        uint32_t pairCount = 0;
        const uint32_t pairLimit = (std::max)(1u, options.max_two_token_pairs);
        const uint32_t partnerLimit = (std::max)(1u, options.max_two_token_partners);
        auto matchScore = [](const Match& match) {
            return TokenScore(match.frequency, match.word_chars) -
                   0.05 * static_cast<double>(match.initial_count);
        };
        for (const Match& first : matchesByStart[0]) {
            if (pairCount >= pairLimit || stopSearch || deadlineHit) break;
            if (first.end == 0 || first.end >= rawLength) continue;
            if (first.syllable_count >= kMixedIndexMaxSyllables) continue;
            auto& partners = completePartners[first.end];
            if (!partnersComputed[first.end]) {
                partnersComputed[first.end] = 1;
                const auto& seconds = getMatches(first.end);
                if (stopSearch || deadlineHit) break;
                for (const Match& second : seconds) {
                    if (second.end == rawLength) partners.push_back(&second);
                }
                std::sort(partners.begin(), partners.end(),
                          [&](const Match* left, const Match* right) {
                    const double leftScore = matchScore(*left);
                    const double rightScore = matchScore(*right);
                    if (leftScore != rightScore) return leftScore > rightScore;
                    if (left->frequency != right->frequency) {
                        return left->frequency > right->frequency;
                    }
                    return left->word_offset < right->word_offset;
                });
            }
            const size_t take = (std::min)(partners.size(),
                                           static_cast<size_t>(partnerLimit));
            for (size_t i = 0; i < take && pairCount < pairLimit; ++i) {
                if (nowExpired()) {
                    deadlineHit = true;
                    break;
                }
                const Match& second = *partners[i];
                if (first.syllable_count + second.syllable_count >
                    kMixedIndexMaxSyllables) {
                    continue;
                }
                PairCandidate pair;
                pair.first = &first;
                pair.second = &second;
                pair.score = matchScore(first) + matchScore(second);
                pair.frequency = (std::min)(first.frequency, second.frequency);
                pair.syllable_count = static_cast<uint16_t>(
                    first.syllable_count + second.syllable_count);
                pair.initial_count = static_cast<uint8_t>(
                    first.initial_count + second.initial_count);
                pairs.push_back(pair);
                ++pairCount;
            }
        }
        std::sort(pairs.begin(), pairs.end(), [](const PairCandidate& left,
                                                  const PairCandidate& right) {
            if (left.score != right.score) return left.score > right.score;
            if (left.frequency != right.frequency) return left.frequency > right.frequency;
            if (left.first->word_offset != right.first->word_offset) {
                return left.first->word_offset < right.first->word_offset;
            }
            return left.second->word_offset < right.second->word_offset;
        });
        const size_t emitPairs = (std::min)(pairs.size(),
                                            static_cast<size_t>(maxCandidates));
        for (size_t i = 0; i < emitPairs; ++i) {
            const PairCandidate& pair = pairs[i];
            MixedCandidateData candidate;
            candidate.text.assign(pair.first->word, pair.first->word_bytes);
            candidate.text.append(pair.second->word, pair.second->word_bytes);
            std::array<uint16_t, kMixedIndexMaxSyllables> combined{};
            std::copy_n(pair.first->syllables.begin(), pair.first->syllable_count,
                        combined.begin());
            std::copy_n(pair.second->syllables.begin(), pair.second->syllable_count,
                        combined.begin() + pair.first->syllable_count);
            candidate.canonical_key = CanonicalKeyOf(combined, pair.syllable_count);
            candidate.canonical_syllables =
                CanonicalSyllablesOf(combined, pair.syllable_count);
            candidate.frequency = pair.frequency;
            candidate.raw_begin = 0;
            candidate.raw_end = static_cast<uint16_t>(rawLength);
            candidate.syllable_count = pair.syllable_count;
            candidate.token_count = 2;
            candidate.initial_count = pair.initial_count;
            candidate.kind = MixedCandidateKind::ComposedSentence;
            candidate.score = pair.score;
            full.push_back(std::move(candidate));
        }
    }
    std::sort(full.begin(), full.end(), [](const MixedCandidateData& left,
                                            const MixedCandidateData& right) {
        if (left.kind != right.kind) {
            return static_cast<uint8_t>(left.kind) < static_cast<uint8_t>(right.kind);
        }
        if (left.score != right.score) return left.score > right.score;
        if (left.token_count != right.token_count) return left.token_count < right.token_count;
        if (left.text != right.text) return left.text < right.text;
        return left.canonical_syllables < right.canonical_syllables;
    });
    {
        std::unordered_set<std::string> seen;
        std::vector<MixedCandidateData> unique;
        for (MixedCandidateData& candidate : full) {
            std::string key = candidate.text;
            key.push_back('\0');
            key.append(std::to_string(candidate.raw_end));
            if (!seen.insert(key).second) continue;
            if (unique.size() >= maxCandidates) {
                candidateTruncated = true;
                break;
            }
            unique.push_back(std::move(candidate));
        }
        full = std::move(unique);
    }

    std::vector<MixedCandidateData> prefix;
    for (uint32_t pos = 1; pos < rawLength; ++pos) {
        for (const BeamState& state : dp[pos]) {
            if (state.text.empty()) continue;
            prefix.push_back(makeCandidate(state, pos, MixedCandidateKind::Prefix));
        }
    }
    if (!matchesByStart.empty()) {
        for (const Match& match : matchesByStart[0]) {
            if (match.end == 0 || match.end >= rawLength) continue;
            MixedCandidateData candidate;
            candidate.text.assign(match.word, match.word_bytes);
            candidate.canonical_key = CanonicalKeyOf(match.syllables, match.syllable_count);
            candidate.canonical_syllables =
                CanonicalSyllablesOf(match.syllables, match.syllable_count);
            candidate.frequency = match.frequency;
            candidate.raw_begin = 0;
            candidate.raw_end = static_cast<uint16_t>(match.end);
            candidate.syllable_count = match.syllable_count;
            candidate.token_count = 1;
            candidate.initial_count = match.initial_count;
            candidate.kind = MixedCandidateKind::Prefix;
            candidate.score = TokenScore(match.frequency, match.word_chars) -
                              0.05 * static_cast<double>(match.initial_count);
            prefix.push_back(std::move(candidate));
        }
    }
    std::sort(prefix.begin(), prefix.end(), [](const MixedCandidateData& left,
                                                const MixedCandidateData& right) {
        if (left.score != right.score) return left.score > right.score;
        if (left.raw_end != right.raw_end) return left.raw_end > right.raw_end;
        if (left.token_count != right.token_count) return left.token_count < right.token_count;
        if (left.text != right.text) return left.text < right.text;
        return left.canonical_syllables < right.canonical_syllables;
    });
    {
        std::unordered_set<std::string> seen;
        std::vector<MixedCandidateData> unique;
        for (MixedCandidateData& candidate : prefix) {
            std::string key = candidate.text;
            key.push_back('\0');
            key += candidate.canonical_syllables;
            key.push_back('\0');
            key.append(std::to_string(candidate.raw_end));
            key.push_back('\0');
            key.push_back(static_cast<char>(candidate.token_count));
            if (!seen.insert(key).second) continue;
            if (unique.size() >= maxPrefixCandidates) {
                candidateTruncated = true;
                break;
            }
            unique.push_back(std::move(candidate));
        }
        prefix = std::move(unique);
    }

    if (!full.empty()) bestRawEnd = static_cast<uint16_t>(rawLength);
    for (const MixedCandidateData& candidate : prefix) {
        if (candidate.raw_end > bestRawEnd) bestRawEnd = candidate.raw_end;
    }

    uint32_t flags = 0;
    if (stateBudgetHit) flags |= IPC_MIXED_REPLY_STATE_BUDGET_HIT;
    if (deadlineHit) flags |= IPC_MIXED_REPLY_DEADLINE_HIT;
    if (beamPruned > 0) flags |= IPC_MIXED_REPLY_BEAM_PRUNED;
    if (matchTruncated) flags |= IPC_MIXED_REPLY_MATCH_TRUNCATED;
    if (candidateTruncated) flags |= IPC_MIXED_REPLY_CANDIDATE_TRUNCATED;

    reply.flags = flags;
    reply.best_raw_end = bestRawEnd;
    reply.states_expanded = statesExpanded;
    reply.beam_pruned = beamPruned;
    reply.raw_matches = rawMatches;
    reply.full_candidates = std::move(full);
    reply.prefix_candidates = std::move(prefix);
    reply.output_total = static_cast<uint32_t>(
        reply.full_candidates.size() + reply.prefix_candidates.size());
    if (deadlineHit || stateBudgetHit || beamPruned > 0 || matchTruncated ||
        candidateTruncated) {
        reply.status = MixedSearchStatus::Partial;
    } else {
        reply.status = MixedSearchStatus::Complete;
    }
    return reply;
}

void MergeRefinedReply(MixedSearchReply* first,
                       MixedSearchReply&& second,
                       const MixedSearchOptions& options) {
    if (!first) return;
    if (second.status != MixedSearchStatus::Complete &&
        second.status != MixedSearchStatus::Partial) {
        return;
    }
    const auto appendCandidates = [](std::vector<MixedCandidateData>* target,
                                     std::vector<MixedCandidateData>&& source) {
        target->reserve(target->size() + source.size());
        for (MixedCandidateData& c : source) target->push_back(std::move(c));
    };
    appendCandidates(&first->full_candidates, std::move(second.full_candidates));
    appendCandidates(&first->prefix_candidates, std::move(second.prefix_candidates));

    std::sort(first->full_candidates.begin(), first->full_candidates.end(),
              [](const MixedCandidateData& left, const MixedCandidateData& right) {
        if (left.kind != right.kind) {
            return static_cast<uint8_t>(left.kind) < static_cast<uint8_t>(right.kind);
        }
        if (left.score != right.score) return left.score > right.score;
        if (left.token_count != right.token_count) return left.token_count < right.token_count;
        if (left.text != right.text) return left.text < right.text;
        return left.canonical_syllables < right.canonical_syllables;
    });
    std::sort(first->prefix_candidates.begin(), first->prefix_candidates.end(),
              [](const MixedCandidateData& left, const MixedCandidateData& right) {
        if (left.score != right.score) return left.score > right.score;
        if (left.raw_end != right.raw_end) return left.raw_end > right.raw_end;
        if (left.token_count != right.token_count) return left.token_count < right.token_count;
        if (left.text != right.text) return left.text < right.text;
        return left.canonical_syllables < right.canonical_syllables;
    });
    auto dedupe = [](std::vector<MixedCandidateData>* list) {
        std::unordered_set<std::string> seen;
        std::vector<MixedCandidateData> unique;
        unique.reserve(list->size());
        for (MixedCandidateData& c : *list) {
            std::string key = c.text;
            key.push_back('\0');
            key.append(std::to_string(c.raw_end));
            if (!seen.insert(key).second) continue;
            unique.push_back(std::move(c));
        }
        *list = std::move(unique);
    };
    dedupe(&first->full_candidates);
    dedupe(&first->prefix_candidates);
    if (first->full_candidates.size() > options.max_candidates) {
        first->full_candidates.resize(options.max_candidates);
        first->flags |= IPC_MIXED_REPLY_CANDIDATE_TRUNCATED;
    }
    if (first->prefix_candidates.size() > options.max_prefix_candidates) {
        first->prefix_candidates.resize(options.max_prefix_candidates);
        first->flags |= IPC_MIXED_REPLY_CANDIDATE_TRUNCATED;
    }
    first->states_expanded += second.states_expanded;
    first->beam_pruned += second.beam_pruned;
    first->raw_matches += second.raw_matches;
    first->flags |= second.flags;
    first->best_raw_end = (std::max)(first->best_raw_end, second.best_raw_end);
    first->output_total = static_cast<uint32_t>(
        first->full_candidates.size() + first->prefix_candidates.size());
    first->status = (first->flags == 0) ? MixedSearchStatus::Complete
                                        : MixedSearchStatus::Partial;
}

} // namespace
MixedSearchReply MixedMatcher::search(const MixedInput& input,
                                       const MixedSearchOptions& options) const {
    const auto overallStart = Clock::now();
    MixedSearchReply reply;
    auto finish = [&]() {
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            Clock::now() - overallStart).count();
        reply.search_elapsed_us = elapsed > 0 ? static_cast<uint64_t>(elapsed) : 0u;
        return reply;
    };

    if (!m_ready || !m_index || !m_dict) {
        reply.status = MixedSearchStatus::Unsupported;
        reply.error = "mixed index is unavailable";
        return finish();
    }
    if (!ValidMixedInput(input)) {
        reply.status = MixedSearchStatus::InvalidInput;
        reply.flags = IPC_MIXED_REPLY_INVALID_INPUT;
        reply.error = "invalid mixed input";
        return finish();
    }
    if (input.raw.size() > options.max_raw_query_bytes) {
        reply.status = MixedSearchStatus::Deferred;
        reply.flags = IPC_MIXED_REPLY_DEFERRED;
        return finish();
    }

    MixedSearchOptions effective = options;
    if (options.adaptive_long_profile &&
        input.raw.size() > options.adaptive_long_threshold_bytes) {
        effective.beam_width = (std::min)(effective.beam_width, 24u);
        effective.max_states_per_start =
            (std::min)(effective.max_states_per_start, 512u);
        effective.max_total_states =
            (std::min)(effective.max_total_states, 16384u);
        effective.max_terms_per_node =
            (std::min)(effective.max_terms_per_node, 16u);
        effective.max_complete_matches_per_start =
            (std::min)(effective.max_complete_matches_per_start, 256u);
        effective.max_two_token_partners =
            (std::min)(effective.max_two_token_partners, 64u);
        effective.max_two_token_pairs =
            (std::min)(effective.max_two_token_pairs, 4096u);
        effective.max_matches_per_start =
            (std::min)(effective.max_matches_per_start, 192u);
        effective.max_matches_per_end =
            (std::min)(effective.max_matches_per_end, 48u);
        effective.max_matches_per_end_syllable =
            (std::min)(effective.max_matches_per_end_syllable, 32u);
        effective.max_raw_matches_per_start =
            (std::min)(effective.max_raw_matches_per_start, 2048u);
        effective.max_total_matches =
            (std::min)(effective.max_total_matches, 16384u);
        effective.max_dp_transitions =
            (std::min)(effective.max_dp_transitions, 65536u);
    }
    const MixedSearchOptions& activeOptions = effective;

    if (activeOptions.prefer_full_path && activeOptions.allow_initial &&
        input.raw.size() <= activeOptions.refine_max_raw_bytes) {
        MixedSearchOptions fullOnly = activeOptions;
        fullOnly.allow_initial = false;
        fullOnly.enable_refinement = false;
        const uint64_t fullBudgetUs = (std::min)(
            activeOptions.deadline_us ? activeOptions.deadline_us
                                      : activeOptions.hard_deadline_us,
            activeOptions.full_only_deadline_us);
        const auto fullDeadline = overallStart + std::chrono::microseconds(fullBudgetUs);
        MixedSearchReply fullReply =
            SearchOnce(*m_index, *m_dict, input, fullOnly, fullDeadline);
        if (fullReply.status == MixedSearchStatus::Complete &&
            !fullReply.full_candidates.empty()) {
            reply = std::move(fullReply);
            reply.error.clear();
            return finish();
        }
    }

    uint64_t primaryBudgetUs = activeOptions.deadline_us
        ? activeOptions.deadline_us : activeOptions.hard_deadline_us;
    if (activeOptions.long_query_threshold_bytes > 0 &&
        input.raw.size() > activeOptions.long_query_threshold_bytes &&
        activeOptions.long_query_deadline_us > 0) {
        primaryBudgetUs = (std::min)(primaryBudgetUs,
                                     activeOptions.long_query_deadline_us);
    }
    const auto primaryDeadline = overallStart +
        std::chrono::microseconds(primaryBudgetUs);
    reply = SearchOnce(*m_index, *m_dict, input, activeOptions, primaryDeadline);

    if (activeOptions.enable_refinement &&
        reply.status == MixedSearchStatus::Partial &&
        input.raw.size() <= activeOptions.refine_max_raw_bytes &&
        (reply.flags & IPC_MIXED_REPLY_DEADLINE_HIT) == 0 &&
        activeOptions.hard_deadline_us > 0) {
        const auto hardDeadline = overallStart +
            std::chrono::microseconds(activeOptions.hard_deadline_us);
        if (Clock::now() < hardDeadline) {
            MixedSearchOptions refined = activeOptions;
            refined.beam_width = activeOptions.refine_beam_width;
            refined.max_states_per_start = activeOptions.refine_max_states_per_start;
            refined.max_total_states = activeOptions.refine_max_total_states;
            refined.max_matches_per_start = activeOptions.refine_max_matches_per_start;
            refined.max_total_matches = activeOptions.refine_max_total_matches;
            refined.max_dp_transitions = activeOptions.refine_max_dp_transitions;
            MixedSearchReply second =
                SearchOnce(*m_index, *m_dict, input, refined, hardDeadline);
            // Keep the union instead of replacing the primary reply. A wider
            // second pass can be Partial with the same candidate count or the
            // same best raw end yet still contain the target that the primary
            // pass missed; replacing/acceptance heuristics previously dropped
            // those improvements silently.
            MergeRefinedReply(&reply, std::move(second), activeOptions);
        }
    }

    reply.error.clear();
    return finish();
}

} // namespace pinyin_mixed
