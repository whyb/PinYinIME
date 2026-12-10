// dll/incremental_decoder.h — Stateful incremental lattice decoding
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "candidate_meta.h"
#include "lattice_decoder.h"

struct IncrementalDecoderOptions {
    std::size_t beam_width = 24;
    std::size_t max_full_candidates = 24;
    std::size_t max_prefixes_per_boundary = 64;
    std::size_t max_word_bytes = 64;
    std::size_t history_limit = 256;
    std::size_t history_byte_limit = 8 * 1024 * 1024;
};

struct IncrementalDecoderStats {
    std::uint64_t full_rebuilds = 0;
    std::uint64_t incremental_extends = 0;
    std::uint64_t root_replays = 0;
    std::uint64_t history_restores = 0;
    std::uint64_t history_misses = 0;
    std::uint64_t edges_generated = 0;
    std::uint64_t states_expanded = 0;
    std::uint64_t states_pruned = 0;
    std::uint64_t lexicon_cache_hits = 0;
    std::uint64_t lexicon_cache_misses = 0;
    std::uint64_t lexicon_cache_entries = 0;
};

class IncrementalDecoder {
public:
    explicit IncrementalDecoder(IncrementalDecoderOptions options = {});

    LatticeResult decode(
        const std::string& canonical_key,
        std::size_t raw_length,
        const std::set<std::size_t>& explicit_boundaries,
        bool raw_canonical_aligned,
        std::uint64_t version,
        const ExactLexiconLookup& lookup);

    void reset();
    void invalidate() { reset(); }

    const IncrementalDecoderStats& stats() const { return m_stats; }
    bool hasCurrentView() const { return m_current != nullptr; }

private:
    struct TextNode {
        std::shared_ptr<const TextNode> parent;
        std::string token;
        std::uint64_t hash = 0;
    };

    struct State {
        std::shared_ptr<const TextNode> text_ref;
        std::uint64_t text_hash = 0;
        std::int64_t system_frequency = 0;
        std::int64_t user_frequency = 0;
        double system_frequency_score = 0.0;
        double user_frequency_score = 0.0;
        double path_score = 0.0;
        int token_count = 0;
        int syllable_count = 0;
    };

    struct Edge {
        std::size_t begin = 0;
        std::size_t end = 0;
        int syllable_count = 0;
        LexiconEntry entry;
    };

    struct BoundaryFrame {
        std::vector<State> beam;
        std::vector<CandidateMeta> prefixes;
    };

    struct SessionView {
        std::string key;
        std::size_t raw_length = 0;
        std::set<std::size_t> boundaries;
        bool raw_aligned = false;
        std::uint64_t version = 0;
        std::vector<std::shared_ptr<const BoundaryFrame>> frontiers;
        LatticeResult result;
    };

    using ViewPtr = std::shared_ptr<const SessionView>;

    static bool sameView(const SessionView& view,
                         const std::string& key,
                         std::size_t raw_length,
                         const std::set<std::size_t>& boundaries,
                         bool raw_aligned,
                         std::uint64_t version);

    static bool isAppendCompatible(const SessionView& view,
                                   const std::string& key,
                                   std::size_t raw_length,
                                   const std::set<std::size_t>& boundaries,
                                   bool raw_aligned,
                                   std::uint64_t version);

    void pushHistory(const ViewPtr& view);
    static std::size_t estimateViewBytes(const SessionView& view);

    ViewPtr buildFull(const std::string& key,
                      std::size_t raw_length,
                      const std::set<std::size_t>& boundaries,
                      bool raw_aligned,
                      std::uint64_t version,
                      const ExactLexiconLookup& lookup);

    ViewPtr buildFrom(const SessionView& previous,
                      const std::string& key,
                      std::size_t raw_length,
                      const std::set<std::size_t>& boundaries,
                      bool raw_aligned,
                      std::uint64_t version,
                      const ExactLexiconLookup& lookup,
                      std::size_t requested_start);

    void enumerateEdges(const std::string& key,
                        std::size_t start,
                        const std::set<std::size_t>& boundaries,
                        const ExactLexiconLookup& lookup,
                        std::vector<std::vector<Edge>>& edges_at_start);

    std::shared_ptr<BoundaryFrame> makeFrame(std::vector<State>& states,
                                             std::size_t position,
                                             std::size_t key_length,
                                             std::size_t raw_length,
                                             bool raw_aligned);

    const std::vector<LexiconEntry>& lookupLexicon(
        const std::string& key,
        const ExactLexiconLookup& lookup);

    static std::shared_ptr<const TextNode> appendText(
        const std::shared_ptr<const TextNode>& parent,
        const std::string& token);

    static std::string materializeText(const State& state);

    static void pruneStates(std::vector<State>& states, std::size_t beam_width);

    static CandidateMeta makeCandidate(CandidateType type,
                                       const State& state,
                                       std::size_t raw_position,
                                       std::size_t syllable_position,
                                       bool raw_valid,
                                       std::size_t raw_length);

    static LatticeResult collectResult(
        const std::vector<std::shared_ptr<const BoundaryFrame>>& frontiers,
        std::size_t key_length,
        std::size_t raw_length,
        bool raw_aligned,
        std::size_t max_full);

    static std::size_t findSafeStart(const SessionView& view,
                                     std::size_t requested_start);

    struct LexiconCacheEntry {
        std::vector<LexiconEntry> entries;
        std::uint64_t tick = 0;
    };

    IncrementalDecoderOptions m_options;
    IncrementalDecoderStats m_stats;
    ViewPtr m_current;
    std::deque<ViewPtr> m_history;
    std::size_t m_historyBytes = 0;
    std::unordered_map<std::string, LexiconCacheEntry> m_lexiconCache;
    std::uint64_t m_cacheTick = 0;
};
