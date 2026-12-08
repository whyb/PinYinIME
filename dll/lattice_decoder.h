// dll/lattice_decoder.h — Lexical lattice decoding over a syllable graph
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "candidate_meta.h"
#include "syllable_graph.h"

struct LexiconEntry {
    std::string word;
    std::int64_t system_frequency = 0;
    std::int64_t user_frequency = 0;
};

using ExactLexiconLookup =
    std::function<std::vector<LexiconEntry>(const std::string& key)>;

struct LatticeResult {
    std::vector<CandidateMeta> full_sentence;
    std::vector<CandidateMeta> prefixes;
};

class LatticeDecoder {
public:
    static LatticeResult Decode(
        const SyllableGraph& graph,
        std::size_t max_full_candidates,
        std::size_t max_prefixes_per_boundary,
        const ExactLexiconLookup& lookup);
};

