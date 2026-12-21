// dll/learned_mixed_recall.h — bounded canonical-key matching for learned mixed words.
//
// The Service sidecar contains only system dictionary terms and truncates its
// system search results before returning them to the DLL.  A user-learned word
// is stored in user.dict under its canonical full-pinyin key, so the DLL can
// recall it locally after receiving a usable mixed reply.  This matcher uses
// the same per-syllable rule as mode 3: a syllable may be written as its full
// pinyin or as its first letter (zh/ch/sh naturally start with z/c/s).
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <unordered_map>
#include <utility>

#include "../shared/mixed_input.h"
#include "../shared/pinyin_syllables.h"

namespace pinyin_learned_recall {

inline constexpr std::size_t kMaxCanonicalKeyBytes = 128;
inline constexpr std::size_t kMaxRawInputBytes = 128;
inline constexpr std::size_t kMaxSyllables = 16;
inline constexpr std::size_t kSearchBudget = 4096;

struct LearnedMixedMatch {
    bool valid = false;
    bool complete_raw = false;
    std::size_t raw_end = 0;
    std::size_t syllable_count = 0;
    int initial_count = 0;
    std::string canonical_syllables;
};

inline bool HasBoundaryInside(const std::vector<uint32_t>& boundaries,
                              std::size_t start,
                              std::size_t end) {
    for (uint32_t boundary : boundaries) {
        const std::size_t offset = static_cast<std::size_t>(boundary);
        if (offset > start && offset < end) return true;
    }
    return false;
}

inline bool BetterMatch(const LearnedMixedMatch& candidate,
                        const LearnedMixedMatch& best) {
    if (!best.valid) return true;
    if (candidate.complete_raw != best.complete_raw) {
        return candidate.complete_raw;
    }
    if (candidate.raw_end != best.raw_end) {
        return candidate.raw_end > best.raw_end;
    }
    if (candidate.syllable_count != best.syllable_count) {
        return candidate.syllable_count < best.syllable_count;
    }
    if (candidate.initial_count != best.initial_count) {
        return candidate.initial_count < best.initial_count;
    }
    return candidate.canonical_syllables < best.canonical_syllables;
}

inline bool MatchLearnedMixedKey(std::string_view canonical_key,
                                 const MixedInput& input,
                                 LearnedMixedMatch* out) {
    if (!out) return false;
    *out = LearnedMixedMatch{};
    if (canonical_key.empty() || input.raw.empty() ||
        canonical_key.size() > kMaxCanonicalKeyBytes ||
        input.raw.size() > kMaxRawInputBytes) {
        return false;
    }
    for (unsigned char ch : canonical_key) {
        if (ch < 'a' || ch > 'z') return false;
    }
    // Every mixed syllable consumes at least one raw character and starts with
    // the same letter as the canonical syllable.
    if (canonical_key[0] != input.raw[0]) {
        return false;
    }

    LearnedMixedMatch best;
    std::vector<std::string_view> path;
    path.reserve(kMaxSyllables);
    std::size_t budget = kSearchBudget;

    const auto finish = [&](std::size_t raw_pos, int initial_count) {
        if (path.empty() || raw_pos == 0) return;
        LearnedMixedMatch candidate;
        candidate.valid = true;
        candidate.complete_raw = (raw_pos == input.raw.size());
        candidate.raw_end = raw_pos;
        candidate.syllable_count = path.size();
        candidate.initial_count = initial_count;
        candidate.canonical_syllables.reserve(canonical_key.size() + path.size());
        for (std::size_t i = 0; i < path.size(); ++i) {
            if (i > 0) candidate.canonical_syllables.push_back('+');
            candidate.canonical_syllables.append(path[i]);
        }
        if (BetterMatch(candidate, best)) best = std::move(candidate);
    };

    const auto dfs = [&](auto&& self, std::size_t key_pos, std::size_t raw_pos,
                         int initial_count) -> void {
        if (budget == 0) return;
        --budget;
        if (key_pos == canonical_key.size()) {
            finish(raw_pos, initial_count);
            return;
        }
        if (path.size() >= kMaxSyllables || raw_pos >= input.raw.size()) {
            return;
        }
        const std::size_t remaining = canonical_key.size() - key_pos;
        const std::size_t max_length =
            (std::min)(remaining, pinyin_syllables::kMaxSyllableLength);
        for (std::size_t length = 1; length <= max_length; ++length) {
            const std::string_view syllable =
                canonical_key.substr(key_pos, length);
            if (!pinyin_syllables::IsSyllable(syllable)) continue;

            if (raw_pos + length <= input.raw.size() &&
                !HasBoundaryInside(input.boundaries, raw_pos, raw_pos + length) &&
                std::string_view(input.raw).substr(raw_pos, length) == syllable) {
                path.push_back(syllable);
                self(self, key_pos + length, raw_pos + length, initial_count);
                path.pop_back();
            }
            if (length > 1 && raw_pos < input.raw.size() &&
                input.raw[raw_pos] == syllable[0] &&
                !HasBoundaryInside(input.boundaries, raw_pos, raw_pos + 1)) {
                path.push_back(syllable);
                self(self, key_pos + length, raw_pos + 1, initial_count + 1);
                path.pop_back();
            }
            if (budget == 0) return;
        }
    };

    dfs(dfs, 0, 0, 0);
    if (!best.valid) return false;
    *out = std::move(best);
    return true;
}

inline std::size_t Utf8CharCount(std::string_view text) {
    std::size_t count = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xC0u) != 0x80u) ++count;
    }
    return count;
}


struct LearnedMixedEntry {
    std::string word;
    std::string canonical_key;
    std::string canonical_syllables;
    int user_frequency = 0;
    std::size_t raw_end = 0;
    std::size_t syllable_count = 0;
    int initial_count = 0;
    bool complete_raw = false;
};

// A small trie over canonical syllables.  It is rebuilt only when the user
// dictionary epoch changes, so a query with thousands of learned entries does
// not run a recursive segmentation trial for every entry.
class LearnedMixedRecallIndex {
public:
    void Build(const std::unordered_map<std::string,
                                       std::vector<std::pair<std::string, int>>>& userDict) {
        nodes_.clear();
        const std::size_t reserveNodes = userDict.size() > 20000
            ? static_cast<std::size_t>(131073)
            : userDict.size() * 6 + 1;
        nodes_.reserve(reserveNodes);
        nodes_.emplace_back();
        for (const auto& keyEntries : userDict) {
            if (keyEntries.first.empty() || keyEntries.second.empty()) continue;
            const std::string_view key = keyEntries.first;
            if (key.size() > kMaxCanonicalKeyBytes) continue;
            bool letters = true;
            for (unsigned char ch : key) {
                if (ch < 'a' || ch > 'z') {
                    letters = false;
                    break;
                }
            }
            if (!letters) continue;

            uint32_t node = 0;
            for (unsigned char ch : key) {
                const std::size_t edge = ch - 'a';
                uint32_t next = nodes_[node].next[edge];
                if (next == kNoNode) {
                    if (nodes_.size() >= kNoNode) {
                        nodes_.clear();
                        nodes_.emplace_back();
                        return;
                    }
                    next = static_cast<uint32_t>(nodes_.size());
                    nodes_.emplace_back();
                    nodes_[node].next[edge] = next;
                }
                node = next;
            }
            Terminal terminal;
            terminal.canonical_key = keyEntries.first;
            for (const auto& item : keyEntries.second) {
                if (item.first.empty() || item.second <= 0) continue;
                terminal.entries.push_back({item.first, item.second});
            }
            if (!terminal.entries.empty()) {
                nodes_[node].terminals.push_back(std::move(terminal));
            }
        }
    }

    bool empty() const { return nodes_.size() <= 1; }

    void Match(const MixedInput& input,
               std::vector<LearnedMixedEntry>* out) const {
        if (!out || input.raw.empty() || nodes_.size() <= 1 ||
            input.raw.size() > kMaxRawInputBytes) {
            return;
        }
        std::size_t steps = kMaxQuerySteps;
        std::vector<std::string_view> path;
        path.reserve(kMaxSyllables);
        Traverse(0, input, 0, 0, 0, &path, out, &steps);
    }

private:
    static constexpr uint32_t kNoNode = UINT32_MAX;
    static constexpr std::size_t kMaxQueryResults = 512;
    static constexpr std::size_t kMaxQuerySteps = 8192;

    struct Entry {
        std::string word;
        int user_frequency = 0;
    };
    struct Terminal {
        std::string canonical_key;
        std::vector<Entry> entries;
    };
    struct Node {
        std::array<uint32_t, 26> next;
        std::vector<Terminal> terminals;
        Node() { next.fill(kNoNode); }
    };

    static const std::array<std::vector<std::string_view>, 26>& SyllablesByFirst() {
        static const auto table = [] {
            std::array<std::vector<std::string_view>, 26> result;
            for (std::string_view syllable : pinyin_syllables::kSyllables) {
                if (syllable.empty() || syllable[0] < 'a' || syllable[0] > 'z') {
                    continue;
                }
                result[static_cast<std::size_t>(syllable[0] - 'a')].push_back(syllable);
            }
            return result;
        }();
        return table;
    }

    static uint32_t FollowSyllable(const std::vector<Node>& nodes,
                                   uint32_t node,
                                   std::string_view syllable) {
        for (unsigned char ch : syllable) {
            if (node == kNoNode || ch < 'a' || ch > 'z') return kNoNode;
            node = nodes[node].next[ch - 'a'];
        }
        return node;
    }

    void Traverse(uint32_t node,
                  const MixedInput& input,
                  std::size_t rawPos,
                  int initialCount,
                  std::size_t syllableCount,
                  std::vector<std::string_view>* path,
                  std::vector<LearnedMixedEntry>* out,
                  std::size_t* steps) const {
        if (!out || !path || !steps || *steps == 0 ||
            out->size() >= kMaxQueryResults) {
            return;
        }
        --(*steps);
        const Node& current = nodes_[node];
        if (syllableCount > 0 && !current.terminals.empty()) {
            std::string canonicalSyllables;
            canonicalSyllables.reserve(path->size() * 5);
            for (std::size_t i = 0; i < path->size(); ++i) {
                if (i > 0) canonicalSyllables.push_back('+');
                canonicalSyllables.append((*path)[i]);
            }
            for (const Terminal& terminal : current.terminals) {
                for (const Entry& entry : terminal.entries) {
                    if (out->size() >= kMaxQueryResults) return;
                    LearnedMixedEntry matched;
                    matched.word = entry.word;
                    matched.canonical_key = terminal.canonical_key;
                    matched.canonical_syllables = canonicalSyllables;
                    matched.user_frequency = entry.user_frequency;
                    matched.raw_end = rawPos;
                    matched.syllable_count = syllableCount;
                    matched.initial_count = initialCount;
                    matched.complete_raw = (rawPos == input.raw.size());
                    out->push_back(std::move(matched));
                }
            }
        }
        if (rawPos >= input.raw.size() || syllableCount >= kMaxSyllables) return;
        const unsigned char wanted =
            static_cast<unsigned char>(input.raw[rawPos]);
        if (wanted < 'a' || wanted > 'z') return;
        const auto& candidates = SyllablesByFirst()[wanted - 'a'];
        for (std::string_view syllable : candidates) {
            const uint32_t nextNode = FollowSyllable(nodes_, node, syllable);
            if (nextNode == kNoNode) continue;

            if (rawPos + syllable.size() <= input.raw.size() &&
                !HasBoundaryInside(input.boundaries, rawPos,
                                   rawPos + syllable.size()) &&
                std::string_view(input.raw).substr(rawPos, syllable.size()) ==
                    syllable) {
                path->push_back(syllable);
                Traverse(nextNode, input, rawPos + syllable.size(),
                         initialCount, syllableCount + 1, path, out, steps);
                path->pop_back();
            }
            if (syllable.size() > 1 &&
                !HasBoundaryInside(input.boundaries, rawPos, rawPos + 1)) {
                path->push_back(syllable);
                Traverse(nextNode, input, rawPos + 1, initialCount + 1,
                         syllableCount + 1, path, out, steps);
                path->pop_back();
            }
            if (*steps == 0 || out->size() >= kMaxQueryResults) return;
        }
    }

    std::vector<Node> nodes_;
};

}  // namespace pinyin_learned_recall
