// shared/pinyin_typo_map.h - Whyb pinyin typo expansion with bounded DP
#pragma once

#include "pinyin_syllables.h"
#include "whyb_tsv.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pinyin_typo {

struct Expansion {
    std::string key;
    std::string canonical_syllables;
    std::size_t syllable_count = 0;
    bool complete = false;
};

class PinyinTypoMap {
public:
    bool loadFromFile(const std::string& path, std::string* error = nullptr);
    void clear();
    bool empty() const;
    std::size_t ruleCount() const;
    std::size_t wrongKeyCount() const;
    std::vector<Expansion> expand(
        std::string_view key,
        std::size_t max_variants = 32) const;

private:
    using RuleMap = std::map<std::string, std::vector<std::string>>;

    RuleMap rules_;
    std::vector<std::size_t> wrong_lengths_;
    std::size_t rule_count_ = 0;
};

namespace detail {

constexpr std::size_t kMaxVariantLimit = 512;
constexpr std::size_t kMinStateLimit = 64;
constexpr std::size_t kMaxStateLimit = 512;

struct StateInfo {
    std::size_t syllable_count = 0;
    std::string canonical_syllables;
};

using StateMap = std::map<std::string, StateInfo>;

inline void SetError(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

inline bool IsAsciiLetters(std::string_view value) {
    if (value.empty()) {
        return false;
    }
    for (const unsigned char ch : value) {
        const bool upper = ch >= 'A' && ch <= 'Z';
        const bool lower = ch >= 'a' && ch <= 'z';
        if (!upper && !lower) {
            return false;
        }
    }
    return true;
}

inline std::string NormalizeCanonical(std::string value) {
    if (value == "lue") {
        return "lve";
    }
    if (value == "nue") {
        return "nve";
    }
    return value;
}

inline std::string AppendCanonical(
    std::string_view canonical,
    std::string_view syllable) {
    if (canonical.empty()) {
        return std::string(syllable);
    }
    std::string result;
    result.reserve(canonical.size() + 1 + syllable.size());
    result.append(canonical.data(), canonical.size());
    result.push_back('+');
    result.append(syllable.data(), syllable.size());
    return result;
}

inline bool HasCompleteLegalSegmentation(std::string_view text) {
    if (text.empty()) {
        return true;
    }
    std::vector<unsigned char> reachable(text.size() + 1, 0);
    reachable[0] = 1;
    for (std::size_t position = 0; position < text.size(); ++position) {
        if (!reachable[position]) {
            continue;
        }
        const std::size_t maxLength = std::min(
            pinyin_syllables::kMaxSyllableLength,
            text.size() - position);
        for (std::size_t length = 1; length <= maxLength; ++length) {
            if (pinyin_syllables::IsSyllable(
                    text.substr(position, length))) {
                reachable[position + length] = 1;
            }
        }
    }
    return reachable[text.size()] != 0;
}

inline bool BetterState(
    std::size_t syllableCount,
    std::string_view canonical,
    const StateInfo& existing) {
    if (syllableCount != existing.syllable_count) {
        return syllableCount < existing.syllable_count;
    }
    return canonical < existing.canonical_syllables;
}

inline void InsertState(
    StateMap& states,
    std::string key,
    std::string canonical,
    std::size_t syllableCount,
    std::size_t stateLimit) {
    const auto existing = states.find(key);
    if (existing != states.end()) {
        if (BetterState(
                syllableCount, canonical, existing->second)) {
            existing->second = StateInfo{
                syllableCount, std::move(canonical)};
        }
        return;
    }

    if (stateLimit == 0) {
        return;
    }
    if (states.size() >= stateLimit) {
        auto last = std::prev(states.end());
        if (!(key < last->first)) {
            return;
        }
        states.erase(last);
    }
    states.emplace(
        std::move(key),
        StateInfo{syllableCount, std::move(canonical)});
}

inline bool BetterExpansion(
    const Expansion& candidate,
    const Expansion& existing) {
    if (candidate.complete != existing.complete) {
        return candidate.complete;
    }
    if (candidate.syllable_count != existing.syllable_count) {
        return candidate.syllable_count < existing.syllable_count;
    }
    return candidate.canonical_syllables <
           existing.canonical_syllables;
}

inline void InsertExpansion(
    std::map<std::string, Expansion>& expansions,
    Expansion candidate,
    std::size_t resultLimit) {
    const auto existing = expansions.find(candidate.key);
    if (existing != expansions.end()) {
        if (BetterExpansion(candidate, existing->second)) {
            existing->second = std::move(candidate);
        }
        return;
    }

    if (resultLimit == 0) {
        return;
    }
    if (expansions.size() >= resultLimit) {
        auto last = std::prev(expansions.end());
        if (!(candidate.key < last->first)) {
            return;
        }
        expansions.erase(last);
    }
    const std::string key = candidate.key;
    expansions.emplace(key, std::move(candidate));
}

}  // namespace detail

inline bool PinyinTypoMap::loadFromFile(
    const std::string& path,
    std::string* error) {
    if (error != nullptr) {
        error->clear();
    }

    std::vector<whyb_tsv::Row> rows;
    if (!whyb_tsv::ParseTwoColumnFile(
            path, "correct\twrong", rows, error)) {
        return false;
    }

    RuleMap parsedRules;
    for (const whyb_tsv::Row& row : rows) {
        if (!detail::IsAsciiLetters(row.first)) {
            detail::SetError(
                error,
                "line " + std::to_string(row.line_number) +
                    ": correct column must contain only ASCII letters");
            return false;
        }
        if (!detail::IsAsciiLetters(row.second)) {
            detail::SetError(
                error,
                "line " + std::to_string(row.line_number) +
                    ": wrong column must contain only ASCII letters");
            return false;
        }

        std::string correct = detail::NormalizeCanonical(
            whyb_tsv::asciiLower(row.first));
        std::string wrong = whyb_tsv::asciiLower(row.second);
        parsedRules[wrong].push_back(std::move(correct));
    }

    std::vector<std::size_t> lengths;
    lengths.reserve(parsedRules.size());
    std::size_t ruleCount = 0;
    for (auto& entry : parsedRules) {
        std::vector<std::string>& corrects = entry.second;
        std::sort(corrects.begin(), corrects.end());
        corrects.erase(
            std::unique(corrects.begin(), corrects.end()),
            corrects.end());
        ruleCount += corrects.size();
        lengths.push_back(entry.first.size());
    }
    std::sort(lengths.begin(), lengths.end());
    lengths.erase(std::unique(lengths.begin(), lengths.end()), lengths.end());

    rules_.swap(parsedRules);
    wrong_lengths_.swap(lengths);
    rule_count_ = ruleCount;
    return true;
}

inline void PinyinTypoMap::clear() {
    rules_.clear();
    wrong_lengths_.clear();
    rule_count_ = 0;
}

inline bool PinyinTypoMap::empty() const {
    return rules_.empty();
}

inline std::size_t PinyinTypoMap::ruleCount() const {
    return rule_count_;
}

inline std::size_t PinyinTypoMap::wrongKeyCount() const {
    return rules_.size();
}

inline std::vector<Expansion> PinyinTypoMap::expand(
    std::string_view key,
    std::size_t max_variants) const {
    if (empty() || key.empty() || max_variants == 0) {
        return {};
    }

    std::string input;
    input.reserve(key.size());
    for (const unsigned char ch : key) {
        const bool upper = ch >= 'A' && ch <= 'Z';
        const bool lower = ch >= 'a' && ch <= 'z';
        if (!upper && !lower) {
            return {};
        }
        input.push_back(whyb_tsv::asciiLower(static_cast<char>(ch)));
    }

    const std::size_t outputLimit =
        std::min(max_variants, detail::kMaxVariantLimit);
    const std::size_t stateLimit = std::max(
        detail::kMinStateLimit,
        std::min(detail::kMaxStateLimit, outputLimit * 4));

    const std::vector<pinyin_syllables::SyllableSegment> naturalSegments =
        pinyin_syllables::Segment(input);
    bool naturalComplete = !naturalSegments.empty();
    for (const pinyin_syllables::SyllableSegment& segment : naturalSegments) {
        if (!segment.complete) {
            naturalComplete = false;
            break;
        }
    }

    std::vector<std::array<detail::StateMap, 2>> dp(input.size() + 1);
    dp[0][0].emplace(std::string(), detail::StateInfo{0, std::string()});

    std::map<std::string, Expansion> expansions;

    for (std::size_t position = 0; position < input.size(); ++position) {
        const std::string_view remaining(
            input.data() + position, input.size() - position);

        if (!naturalComplete &&
            pinyin_syllables::IsSyllablePrefix(remaining) &&
            !detail::HasCompleteLegalSegmentation(remaining)) {
            for (const auto& state : dp[position][1]) {
                std::string expandedKey = state.first;
                expandedKey.append(remaining.data(), remaining.size());
                if (expandedKey == input) {
                    continue;
                }
                std::string canonical = detail::AppendCanonical(
                    state.second.canonical_syllables, remaining);
                detail::InsertExpansion(
                    expansions,
                    Expansion{
                        std::move(expandedKey),
                        std::move(canonical),
                        state.second.syllable_count + 1,
                        false},
                    stateLimit);
            }
        }

        const std::size_t maxLegalLength = std::min(
            pinyin_syllables::kMaxSyllableLength,
            remaining.size());
        for (std::size_t length = 1;
             length <= maxLegalLength;
             ++length) {
            const std::string_view syllable =
                remaining.substr(0, length);
            if (!pinyin_syllables::IsSyllable(syllable)) {
                continue;
            }
            for (std::size_t usedTypo = 0; usedTypo < 2; ++usedTypo) {
                for (const auto& state : dp[position][usedTypo]) {
                    std::string nextKey = state.first;
                    nextKey.append(syllable.data(), syllable.size());
                    std::string canonical = detail::AppendCanonical(
                        state.second.canonical_syllables, syllable);
                    detail::InsertState(
                        dp[position + length][usedTypo],
                        std::move(nextKey),
                        std::move(canonical),
                        state.second.syllable_count + 1,
                        stateLimit);
                }
            }
        }

        for (const std::size_t length : wrong_lengths_) {
            if (length > remaining.size()) {
                break;
            }
            const std::string wrong(remaining.substr(0, length));
            const auto rule = rules_.find(wrong);
            if (rule == rules_.end()) {
                continue;
            }
            for (std::size_t usedTypo = 0; usedTypo < 2; ++usedTypo) {
                for (const auto& state : dp[position][usedTypo]) {
                    for (const std::string& correct : rule->second) {
                        std::string nextKey = state.first;
                        nextKey.append(correct);
                        std::string canonical = detail::AppendCanonical(
                            state.second.canonical_syllables, correct);
                        detail::InsertState(
                            dp[position + length][1],
                            std::move(nextKey),
                            std::move(canonical),
                            state.second.syllable_count + 1,
                            stateLimit);
                    }
                }
            }
        }
    }

    for (const auto& state : dp[input.size()][1]) {
        if (state.first == input) {
            continue;
        }
        detail::InsertExpansion(
            expansions,
            Expansion{
                state.first,
                state.second.canonical_syllables,
                state.second.syllable_count,
                true},
            stateLimit);
    }

    const bool hasComplete = std::any_of(
        expansions.begin(), expansions.end(),
        [](const auto& entry) { return entry.second.complete; });
    std::vector<Expansion> result;
    result.reserve(std::min(outputLimit, expansions.size()));
    for (const auto& entry : expansions) {
        // When the same raw input has at least one fully decoded correction,
        // incomplete alternate parses are usually accidental prefix collisions
        // (for example mng+tian also yields several *tiann fragments). Keep
        // incomplete tails only when no complete correction exists.
        if (hasComplete && !entry.second.complete) {
            continue;
        }
        if (result.size() >= outputLimit) {
            break;
        }
        result.push_back(entry.second);
    }
    return result;
}

}  // namespace pinyin_typo

