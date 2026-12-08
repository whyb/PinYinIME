// dll/syllable_graph.cpp — Enumerates all valid full-pinyin syllable paths
#include "syllable_graph.h"

#include <algorithm>
#include <functional>

#include "../shared/pinyin_syllables.h"

namespace {

constexpr std::size_t kMaxSyllablePaths = 256;

bool CrossesExplicitBoundary(
    std::size_t begin,
    std::size_t end,
    const std::set<std::size_t>& explicit_boundaries) {
    const auto it = explicit_boundaries.upper_bound(begin);
    return it != explicit_boundaries.end() && *it < end;
}

} // namespace

SyllableGraph SyllableGraph::Build(
    const std::string& canonical_key,
    std::size_t raw_length,
    const std::set<std::size_t>& explicit_boundaries,
    bool raw_canonical_aligned) {
    SyllableGraph graph;
    graph.m_canonical_key = canonical_key;
    if (canonical_key.empty()) {
        return graph;
    }

    SyllablePath current;
    current.canonical_key = canonical_key;

    std::function<void(std::size_t)> visit = [&](std::size_t position) {
        if (graph.m_paths.size() >= kMaxSyllablePaths) {
            return;
        }
        if (position == canonical_key.size()) {
            graph.m_paths.push_back(current);
            return;
        }

        const std::size_t remaining = canonical_key.size() - position;
        const std::size_t max_length =
            std::min(pinyin_syllables::kMaxSyllableLength, remaining);

        // Longest-first gives deterministic display preference while still
        // retaining shorter paths such as xi + an after xian.
        for (std::size_t length = max_length; length > 0; --length) {
            const std::size_t end = position + length;
            if (CrossesExplicitBoundary(position, end, explicit_boundaries)) {
                continue;
            }
            const std::string syllable = canonical_key.substr(position, length);
            if (!pinyin_syllables::IsSyllable(syllable)) {
                continue;
            }

            SyllableNode node;
            node.text = syllable;
            node.canonical_begin = position;
            node.canonical_end = end;
            if (raw_canonical_aligned && raw_length == canonical_key.size()) {
                node.raw_begin = position;
                node.raw_end = end;
                node.raw_span_valid = true;
            }
            current.syllables.push_back(std::move(node));
            visit(end);
            current.syllables.pop_back();
            if (graph.m_paths.size() >= kMaxSyllablePaths) {
                return;
            }
        }
    };

    visit(0);
    return graph;
}

