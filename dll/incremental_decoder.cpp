// dll/incremental_decoder.cpp — Stateful incremental lattice decoding
#include "incremental_decoder.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <unordered_set>
#include <utility>

#include "../shared/pinyin_syllables.h"

namespace {

constexpr double kAdditionalTokenPenalty = 1.0;
constexpr std::size_t kMaxLexiconCacheEntries = 8192;

std::size_t Utf8CharCount(const std::string& text) {
    std::size_t count = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xC0u) != 0x80u) ++count;
    }
    return count;
}

bool CrossesExplicitBoundary(std::size_t begin, std::size_t end,
                             const std::set<std::size_t>& boundaries) {
    const auto it = boundaries.upper_bound(begin);
    return it != boundaries.end() && *it < end;
}

std::vector<std::size_t> FindUsableEnds(
    const std::string& key,
    const std::set<std::size_t>& boundaries) {
    if (key.empty()) return {};

    std::vector<bool> reachable(key.size() + 1, false);
    reachable[0] = true;
    for (std::size_t pos = 0; pos < key.size(); ++pos) {
        if (!reachable[pos]) continue;
        const std::size_t max_length =
            (std::min)(pinyin_syllables::kMaxSyllableLength,
                       key.size() - pos);
        for (std::size_t length = 1; length <= max_length; ++length) {
            const std::size_t end = pos + length;
            if (CrossesExplicitBoundary(pos, end, boundaries)) continue;
            if (!pinyin_syllables::IsSyllable(key.substr(pos, length))) {
                continue;
            }
            reachable[end] = true;
        }
    }

    if (reachable[key.size()]) return {key.size()};
    if (pinyin_syllables::IsSyllablePrefix(key)) return {};

    std::vector<std::size_t> ends;
    for (std::size_t pos = 1; pos < key.size(); ++pos) {
        if (reachable[pos] &&
            pinyin_syllables::IsSyllablePrefix(key.substr(pos))) {
            ends.push_back(pos);
        }
    }
    return ends;
}

std::string CandidateKey(const CandidateMeta& candidate) {
    return std::to_string(static_cast<int>(candidate.type)) + "|" +
           std::to_string(candidate.consumed_raw.begin) + "|" +
           std::to_string(candidate.consumed_raw.end) + "|" +
           std::to_string(candidate.consumed_syllable.begin) + "|" +
           std::to_string(candidate.consumed_syllable.end) + "|" +
           candidate.text;
}

void AddOrReplaceBest(std::unordered_map<std::string, CandidateMeta>& target,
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

bool CandidateLess(const CandidateMeta& left, const CandidateMeta& right) {
    if (left.score.token_count != right.score.token_count)
        return left.score.token_count < right.score.token_count;
    if (left.score.total_score != right.score.total_score)
        return left.score.total_score > right.score.total_score;
    if (left.score.user_frequency != right.score.user_frequency)
        return left.score.user_frequency > right.score.user_frequency;
    return left.text < right.text;
}

} // namespace

IncrementalDecoder::IncrementalDecoder(IncrementalDecoderOptions options)
    : m_options(std::move(options)) {
    if (m_options.beam_width == 0) m_options.beam_width = 1;
    if (m_options.max_word_bytes == 0) m_options.max_word_bytes = 1;
    if (m_options.history_limit == 0) m_options.history_limit = 1;
    if (m_options.history_byte_limit == 0) {
        m_options.history_byte_limit = 1;
    }
}

void IncrementalDecoder::reset() {
    m_current.reset();
    m_history.clear();
    m_historyBytes = 0;
    m_lexiconCache.clear();
    m_cacheTick = 0;
    m_stats.lexicon_cache_entries = 0;
}

const std::vector<LexiconEntry>& IncrementalDecoder::lookupLexicon(
    const std::string& key, const ExactLexiconLookup& lookup) {
    auto it = m_lexiconCache.find(key);
    if (it != m_lexiconCache.end()) {
        it->second.tick = ++m_cacheTick;
        ++m_stats.lexicon_cache_hits;
        return it->second.entries;
    }

    ++m_stats.lexicon_cache_misses;
    auto entries = lookup ? lookup(key) : std::vector<LexiconEntry>{};
    if (m_lexiconCache.size() >= kMaxLexiconCacheEntries) {
        auto oldest = m_lexiconCache.begin();
        for (auto current = m_lexiconCache.begin(); current != m_lexiconCache.end(); ++current) {
            if (current->second.tick < oldest->second.tick) oldest = current;
        }
        m_lexiconCache.erase(oldest);
    }
    auto result = m_lexiconCache.emplace(key, LexiconCacheEntry{
        std::move(entries), ++m_cacheTick}).first;
    m_stats.lexicon_cache_entries = m_lexiconCache.size();
    return result->second.entries;
}

bool IncrementalDecoder::sameView(const SessionView& view,
                                  const std::string& key,
                                  std::size_t raw_length,
                                  const std::set<std::size_t>& boundaries,
                                  bool raw_aligned,
                                  std::uint64_t version) {
    return view.key == key && view.raw_length == raw_length &&
           view.boundaries == boundaries && view.raw_aligned == raw_aligned &&
           view.version == version;
}

bool IncrementalDecoder::isAppendCompatible(const SessionView& view,
                                            const std::string& key,
                                            std::size_t raw_length,
                                            const std::set<std::size_t>& boundaries,
                                            bool raw_aligned,
                                            std::uint64_t version) {
    return view.version == version && view.raw_aligned == raw_aligned &&
           view.boundaries == boundaries && raw_length >= view.raw_length &&
           key.size() >= view.key.size() &&
           key.compare(0, view.key.size(), view.key) == 0;
}

std::size_t IncrementalDecoder::estimateViewBytes(const SessionView& view) {
    std::size_t bytes = sizeof(SessionView);
    bytes += view.frontiers.capacity() * sizeof(std::shared_ptr<const BoundaryFrame>);
    auto candidateBytes = [](const std::vector<CandidateMeta>& candidates) {
        std::size_t total = candidates.capacity() * sizeof(CandidateMeta);
        for (const auto& candidate : candidates) total += candidate.text.capacity();
        return total;
    };
    bytes += candidateBytes(view.result.full_sentence);
    bytes += candidateBytes(view.result.prefixes);
    return bytes;
}

void IncrementalDecoder::pushHistory(const ViewPtr& view) {
    if (!view) return;
    if (!m_history.empty() && m_history.back() == view) return;
    m_history.push_back(view);
    m_historyBytes += estimateViewBytes(*view);
    while (!m_history.empty() &&
           (m_history.size() > m_options.history_limit ||
            m_historyBytes > m_options.history_byte_limit)) {
        m_historyBytes -= estimateViewBytes(*m_history.front());
        m_history.pop_front();
    }
}

LatticeResult IncrementalDecoder::decode(
    const std::string& canonical_key,
    std::size_t raw_length,
    const std::set<std::size_t>& explicit_boundaries,
    bool raw_canonical_aligned,
    std::uint64_t version,
    const ExactLexiconLookup& lookup) {
    if (m_current && sameView(*m_current, canonical_key, raw_length,
                              explicit_boundaries, raw_canonical_aligned,
                              version)) {
        return m_current->result;
    }

    if (m_current && m_current->version != version) reset();

    if (!m_current) {
        ++m_stats.full_rebuilds;
        SessionView empty;
        ViewPtr view = buildFrom(empty, canonical_key, raw_length,
                                 explicit_boundaries, raw_canonical_aligned,
                                 version, lookup, 0);
        m_current = view;
        pushHistory(view);
        return view->result;
    }

    if (isAppendCompatible(*m_current, canonical_key, raw_length,
                           explicit_boundaries, raw_canonical_aligned, version)) {
        const std::size_t requested_start =
            m_current->key.size() > m_options.max_word_bytes
                ? m_current->key.size() - m_options.max_word_bytes
                : 0;
        ++m_stats.incremental_extends;
        ViewPtr view = buildFrom(*m_current, canonical_key, raw_length,
                                 explicit_boundaries, raw_canonical_aligned,
                                 version, lookup, requested_start);
        m_current = view;
        pushHistory(view);
        return view->result;
    }

    for (auto it = m_history.rbegin(); it != m_history.rend(); ++it) {
        if (sameView(**it, canonical_key, raw_length, explicit_boundaries,
                    raw_canonical_aligned, version)) {
            m_current = *it;
            ++m_stats.history_restores;
            return m_current->result;
        }
    }

    if (m_current->version == version &&
        m_current->raw_aligned == raw_canonical_aligned &&
        m_current->boundaries == explicit_boundaries &&
        raw_length <= m_current->raw_length &&
        m_current->key.size() >= canonical_key.size() &&
        m_current->key.compare(0, canonical_key.size(), canonical_key) == 0) {
        auto view = std::make_shared<SessionView>(*m_current);
        view->key = canonical_key;
        view->raw_length = raw_length;
        view->frontiers.resize(canonical_key.size() + 1);
        view->result = collectResult(
            view->frontiers, canonical_key.size(), raw_length,
            raw_canonical_aligned && raw_length == canonical_key.size(),
            m_options.max_full_candidates);
        m_current = view;
        pushHistory(view);
        ++m_stats.history_restores;
        return view->result;
    }

    ++m_stats.history_misses;
    ++m_stats.full_rebuilds;
    ViewPtr view = buildFull(canonical_key, raw_length, explicit_boundaries,
                             raw_canonical_aligned, version, lookup);
    m_current = view;
    pushHistory(view);
    return view->result;
}

IncrementalDecoder::ViewPtr IncrementalDecoder::buildFull(
    const std::string& key, std::size_t raw_length,
    const std::set<std::size_t>& boundaries, bool raw_aligned,
    std::uint64_t version, const ExactLexiconLookup& lookup) {
    SessionView empty;
    return buildFrom(empty, key, raw_length, boundaries, raw_aligned,
                     version, lookup, 0);
}

std::size_t IncrementalDecoder::findSafeStart(const SessionView& view,
                                              std::size_t requested_start) {
    if (view.frontiers.empty()) return 0;
    std::size_t pos = (std::min)(requested_start, view.frontiers.size() - 1);
    while (pos > 0) {
        if (view.frontiers[pos] && !view.frontiers[pos]->beam.empty())
            return pos;
        --pos;
    }
    return 0;
}

IncrementalDecoder::ViewPtr IncrementalDecoder::buildFrom(
    const SessionView& previous, const std::string& key,
    std::size_t raw_length, const std::set<std::size_t>& boundaries,
    bool raw_aligned, std::uint64_t version,
    const ExactLexiconLookup& lookup, std::size_t requested_start) {
    auto view = std::make_shared<SessionView>();
    view->key = key;
    view->raw_length = raw_length;
    view->boundaries = boundaries;
    view->raw_aligned = raw_aligned;
    view->version = version;
    const bool raw_spans_valid = raw_aligned && raw_length == key.size();
    view->frontiers.resize(key.size() + 1);

    std::size_t start = requested_start;
    std::shared_ptr<const BoundaryFrame> base_frame;
    if (start > 0 && !previous.frontiers.empty()) {
        start = findSafeStart(previous, start);
        if (start < previous.frontiers.size())
            base_frame = previous.frontiers[start];
    }
    if (start == 0 || !base_frame || base_frame->beam.empty()) {
        start = 0;
        base_frame.reset();
    }

    if (start > 0) {
        const std::size_t copy_count =
            (std::min)(start, previous.frontiers.size());
        for (std::size_t i = 0; i < copy_count; ++i)
            view->frontiers[i] = previous.frontiers[i];
    }

    // Incremental compositions frequently end in an unfinished syllable.
    // Keep every reachable complete-prefix boundary because an ambiguous tail
    // can support multiple useful paths, e.g. wo+wei+len and wo+wei+le+n.
    const std::vector<std::size_t> usable_ends =
        FindUsableEnds(key, boundaries);
    const std::size_t usable_end =
        usable_ends.empty() ? 0 : usable_ends.back();
    std::vector<bool> canReachUsableEnd(key.size() + 1, false);
    for (std::size_t end : usable_ends) canReachUsableEnd[end] = true;
    for (std::size_t pos = usable_end; pos-- > start;) {
        const std::size_t max_length =
            (std::min)(pinyin_syllables::kMaxSyllableLength,
                       key.size() - pos);
        for (std::size_t length = 1; length <= max_length; ++length) {
            const std::size_t end = pos + length;
            if (end > usable_end || !canReachUsableEnd[end]) continue;
            if (CrossesExplicitBoundary(pos, end, boundaries)) continue;
            if (pinyin_syllables::IsSyllable(key.substr(pos, length))) {
                canReachUsableEnd[pos] = true;
                break;
            }
        }
    }

    std::vector<std::vector<State>> pending(key.size() + 1);
    if (start == 0) {
        ++m_stats.root_replays;
        pending[0].push_back(State{});
    } else {
        pending[start] = base_frame->beam;
    }

    const std::size_t old_end = previous.key.size();
    std::size_t edge_scan_start =
        key.size() > m_options.max_word_bytes
            ? key.size() - m_options.max_word_bytes : 0;
    edge_scan_start = (std::min)(edge_scan_start, start);

    auto extendState = [&](const State& base, const Edge& edge) {
        if (edge.end > usable_end || !canReachUsableEnd[edge.end]) {
            return false;
        }
        State next = base;
        next.text_ref = appendText(base.text_ref, edge.entry.word);
        next.text_hash = next.text_ref ? next.text_ref->hash : 0;
        next.system_frequency += edge.entry.system_frequency;
        next.user_frequency += edge.entry.user_frequency;
        const double systemScore = std::log1p(
            static_cast<double>(edge.entry.system_frequency));
        const double userScore = std::log1p(
            static_cast<double>(edge.entry.user_frequency));
        next.system_frequency_score += systemScore;
        next.user_frequency_score += userScore;
        next.path_score += systemScore + userScore;
        if (next.token_count > 0) next.path_score -= kAdditionalTokenPenalty;
        ++next.token_count;
        next.syllable_count += edge.syllable_count;
        pending[edge.end].push_back(std::move(next));
        ++m_stats.states_expanded;
        return true;
    };

    std::vector<std::vector<Edge>> edges_at_start(key.size() + 1);
    for (std::size_t pos = edge_scan_start; pos < key.size(); ++pos)
        enumerateEdges(key, pos, boundaries, lookup, edges_at_start);

    // Edges that begin in the stable prefix can still end in the newly typed
    // suffix (e.g. 商务投影 + ji -> 商务投影机). Extend them from the existing
    // frontier without replaying every stable boundary.
    for (std::size_t pos = edge_scan_start; pos < start; ++pos) {
        if (pos >= previous.frontiers.size() || !previous.frontiers[pos] ||
            previous.frontiers[pos]->beam.empty()) {
            continue;
        }
        for (const Edge& edge : edges_at_start[pos]) {
            if (edge.end <= old_end) continue;
            for (const State& base : previous.frontiers[pos]->beam)
                extendState(base, edge);
        }
    }

    for (std::size_t pos = start; pos < key.size(); ++pos) {
        auto frame = makeFrame(pending[pos], pos, key.size(), raw_length,
                               raw_spans_valid);
        view->frontiers[pos] = frame;
        for (const Edge& edge : edges_at_start[pos]) {
            if (frame->beam.empty()) continue;
            for (const State& base : frame->beam)
                extendState(base, edge);
        }
    }

    view->frontiers[key.size()] = makeFrame(
        pending[key.size()], key.size(), key.size(), raw_length, raw_spans_valid);
    view->result = collectResult(view->frontiers, key.size(), raw_length,
                                 raw_spans_valid, m_options.max_full_candidates);
    return view;
}

void IncrementalDecoder::enumerateEdges(
    const std::string& key, std::size_t start,
    const std::set<std::size_t>& boundaries,
    const ExactLexiconLookup& lookup,
    std::vector<std::vector<Edge>>& edges_at_start) {
    if (start >= key.size() || !lookup) return;

    std::unordered_set<std::string> seen_edges;
    std::function<void(std::size_t, int)> walk =
        [&](std::size_t pos, int syllable_count) {
        if (pos > start) {
            const std::size_t key_length = pos - start;
            if (key_length > m_options.max_word_bytes) return;
            const std::string lookup_key = key.substr(start, key_length);
            const std::vector<LexiconEntry>& entries =
                lookupLexicon(lookup_key, lookup);
            for (const LexiconEntry& entry : entries) {
                if (entry.word.empty() ||
                    Utf8CharCount(entry.word) !=
                        static_cast<std::size_t>(syllable_count))
                    continue;
                const std::string edge_key =
                    std::to_string(start) + "|" + std::to_string(pos) + "|" +
                    std::to_string(syllable_count) + "|" + entry.word;
                if (!seen_edges.insert(edge_key).second) continue;
                Edge edge;
                edge.begin = start;
                edge.end = pos;
                edge.syllable_count = syllable_count;
                edge.entry = entry;
                edges_at_start[start].push_back(std::move(edge));
                ++m_stats.edges_generated;
            }
        }
        if (pos >= key.size()) return;
        const std::size_t max_length =
            (std::min)(pinyin_syllables::kMaxSyllableLength,
                       key.size() - pos);
        for (std::size_t length = 1; length <= max_length; ++length) {
            const std::size_t end = pos + length;
            if (CrossesExplicitBoundary(pos, end, boundaries)) continue;
            if (!pinyin_syllables::IsSyllable(key.substr(pos, length)))
                continue;
            walk(end, syllable_count + 1);
        }
    };
    walk(start, 0);
}

std::shared_ptr<IncrementalDecoder::BoundaryFrame>
IncrementalDecoder::makeFrame(std::vector<State>& states,
                              std::size_t position,
                              std::size_t key_length,
                              std::size_t raw_length,
                              bool raw_aligned) {
    auto frame = std::make_shared<BoundaryFrame>();
    pruneStates(states, m_options.beam_width);
    frame->beam = std::move(states);

    if (position > 0 && position < key_length) {
        std::unordered_map<std::string, CandidateMeta> prefixes;
        for (const State& state : frame->beam) {
            AddOrReplaceBest(prefixes, makeCandidate(
                CandidateType::Prefix, state, position,
                static_cast<std::size_t>(state.syllable_count),
                raw_aligned, raw_length));
        }
        frame->prefixes.reserve(prefixes.size());
        for (auto& kv : prefixes)
            frame->prefixes.push_back(std::move(kv.second));
        std::sort(frame->prefixes.begin(), frame->prefixes.end(), CandidateLess);
        if (frame->prefixes.size() > m_options.max_prefixes_per_boundary)
            frame->prefixes.resize(m_options.max_prefixes_per_boundary);
    }
    return frame;
}

void IncrementalDecoder::pruneStates(std::vector<State>& states,
                                     std::size_t beam_width) {
    if (states.empty()) return;
    std::sort(states.begin(), states.end(),
        [](const State& left, const State& right) {
            if (left.token_count != right.token_count)
                return left.token_count < right.token_count;
            if (left.path_score != right.path_score)
                return left.path_score > right.path_score;
            return left.text_hash < right.text_hash;
        });
    std::vector<State> unique;
    unique.reserve((std::min)(beam_width, states.size()));
    std::unordered_set<std::uint64_t> seen_text;
    for (State& state : states) {
        if (!seen_text.insert(state.text_hash).second) continue;
        unique.push_back(std::move(state));
        if (unique.size() == beam_width) break;
    }
    states = std::move(unique);
}

std::shared_ptr<const IncrementalDecoder::TextNode>
IncrementalDecoder::appendText(const std::shared_ptr<const TextNode>& parent,
                                const std::string& token) {
    auto node = std::make_shared<TextNode>();
    node->parent = parent;
    node->token = token;
    std::uint64_t hash = parent ? parent->hash : 1469598103934665603ull;
    for (unsigned char ch : token) {
        hash ^= ch;
        hash *= 1099511628211ull;
    }
    node->hash = hash;
    return node;
}

std::string IncrementalDecoder::materializeText(const State& state) {
    std::vector<const TextNode*> nodes;
    for (const TextNode* node = state.text_ref.get(); node; node = node->parent.get()) {
        nodes.push_back(node);
    }
    std::string text;
    std::size_t total = 0;
    for (const TextNode* node : nodes) total += node->token.size();
    text.reserve(total);
    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
        text += (*it)->token;
    }
    return text;
}

CandidateMeta IncrementalDecoder::makeCandidate(
    CandidateType type, const State& state, std::size_t raw_position,
    std::size_t syllable_position, bool raw_valid, std::size_t raw_length) {
    CandidateMeta candidate;
    candidate.text = materializeText(state);
    candidate.type = type;
    candidate.consumed_raw.begin = 0;
    if (type == CandidateType::FullSentence) {
        // A full-sentence candidate consumes the entire raw composition even
        // when double-pinyin raw and canonical lengths differ. Prefix spans
        // remain alignment-dependent because their raw boundary is ambiguous.
        candidate.consumed_raw.end = raw_length;
        candidate.consumed_raw.valid = raw_length > 0;
    } else {
        candidate.consumed_raw.end = raw_valid ? raw_position : 0;
        candidate.consumed_raw.valid = raw_valid;
    }
    candidate.consumed_syllable.begin = 0;
    candidate.consumed_syllable.end = syllable_position;
    candidate.consumed_syllable.valid = true;
    candidate.score.system_frequency = state.system_frequency;
    candidate.score.user_frequency = state.user_frequency;
    candidate.score.system_frequency_score = state.system_frequency_score;
    candidate.score.user_frequency_score = state.user_frequency_score;
    candidate.score.path_score = state.path_score;
    candidate.score.total_score = state.path_score;
    candidate.score.token_count = state.token_count;
    candidate.stable_id = MakeStableCandidateId(
        candidate.type, candidate.text, candidate.consumed_raw,
        candidate.consumed_syllable);
    return candidate;
}

LatticeResult IncrementalDecoder::collectResult(
    const std::vector<std::shared_ptr<const BoundaryFrame>>& frontiers,
    std::size_t key_length, std::size_t raw_length, bool raw_aligned,
    std::size_t max_full) {
    std::unordered_map<std::string, CandidateMeta> full;
    std::unordered_map<std::string, CandidateMeta> prefixes;

    for (std::size_t pos = 0; pos < frontiers.size(); ++pos) {
        const auto& frame = frontiers[pos];
        if (!frame) continue;
        if (pos == key_length) {
            for (const State& state : frame->beam) {
                AddOrReplaceBest(full, makeCandidate(
                    CandidateType::FullSentence, state, raw_length,
                    static_cast<std::size_t>(state.syllable_count),
                    raw_aligned, raw_length));
            }
        } else {
            for (const CandidateMeta& candidate : frame->prefixes)
                AddOrReplaceBest(prefixes, candidate);
        }
    }

    LatticeResult result;
    result.full_sentence.reserve((std::min)(max_full, full.size()));
    for (auto& kv : full) result.full_sentence.push_back(std::move(kv.second));
    std::sort(result.full_sentence.begin(), result.full_sentence.end(),
              CandidateLess);
    if (result.full_sentence.size() > max_full)
        result.full_sentence.resize(max_full);

    result.prefixes.reserve(prefixes.size());
    for (auto& kv : prefixes) result.prefixes.push_back(std::move(kv.second));
    std::sort(result.prefixes.begin(), result.prefixes.end(), CandidateLess);
    return result;
}
