// dll/syllable_graph.h — Full-pinyin syllable graph with all valid paths
#pragma once

#include <cstddef>
#include <set>
#include <string>
#include <vector>

struct SyllableNode {
    std::string text;
    std::size_t canonical_begin = 0;
    std::size_t canonical_end = 0;
    std::size_t raw_begin = 0;
    std::size_t raw_end = 0;
    bool raw_span_valid = false;
};

struct SyllablePath {
    std::string canonical_key;
    std::vector<SyllableNode> syllables;
};

class SyllableGraph {
public:
    static SyllableGraph Build(
        const std::string& canonical_key,
        std::size_t raw_length,
        const std::set<std::size_t>& explicit_boundaries,
        bool raw_canonical_aligned);

    const std::string& canonicalKey() const { return m_canonical_key; }
    const std::vector<SyllablePath>& paths() const { return m_paths; }
    bool empty() const { return m_paths.empty(); }

private:
    std::string m_canonical_key;
    std::vector<SyllablePath> m_paths;
};

