#pragma once

// This header can be included after <windows.h>. Keep std::min/std::max
// usable regardless of whether NOMINMAX was defined by the including TU.
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "double_pinyin_tables_generated.h"

enum class InputMode : uint8_t {
    FullPinyin,
    DoublePinyin,
};

enum class DoublePinyinScheme : uint8_t {
    Natural = 0,
    Flypy,
    Mspy,
    Sogou,
    Abc,
    Jiajia,
    Ziguang,
    Count,
};

constexpr size_t kDoublePinyinSchemeCount = 7;

struct DoublePinyinSchemeInfo {
    const char* id;
    const wchar_t* displayName;
    bool usesSemicolon;
};

inline constexpr DoublePinyinSchemeInfo kDoublePinyinSchemes[7] = {
    {"double_pinyin", L"自然码双拼", false},
    {"double_pinyin_flypy", L"小鹤双拼", false},
    {"double_pinyin_mspy", L"微软双拼", true},
    {"double_pinyin_sogou", L"搜狗双拼", true},
    {"double_pinyin_abc", L"智能 ABC 双拼", false},
    {"double_pinyin_jiajia", L"拼音加加双拼", false},
    {"double_pinyin_ziguang", L"紫光双拼", true},
};

inline std::string inputModeToConfig(InputMode mode) {
    return mode == InputMode::DoublePinyin ? "double_pinyin" : "full_pinyin";
}

inline InputMode inputModeFromConfig(const std::string& value) {
    std::string normalized;
    normalized.reserve(value.size());
    for (char ch : value) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
        if (ch == '-' || ch == ' ') {
            ch = '_';
        }
        normalized.push_back(ch);
    }
    if (normalized == "double_pinyin" || normalized == "doublepinyin" || normalized == "double") {
        return InputMode::DoublePinyin;
    }
    return InputMode::FullPinyin;
}

inline std::string doublePinyinSchemeToConfig(DoublePinyinScheme scheme) {
    const size_t index = static_cast<size_t>(scheme);
    return index < kDoublePinyinSchemeCount ? kDoublePinyinSchemes[index].id : "double_pinyin";
}

inline DoublePinyinScheme doublePinyinSchemeFromConfig(const std::string& value) {
    std::string normalized;
    normalized.reserve(value.size());
    for (char ch : value) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
        if (ch == '-' || ch == ' ') {
            ch = '_';
        }
        normalized.push_back(ch);
    }
    for (size_t i = 0; i < kDoublePinyinSchemeCount; ++i) {
        if (normalized == kDoublePinyinSchemes[i].id) {
            return static_cast<DoublePinyinScheme>(i);
        }
    }
    return DoublePinyinScheme::Natural;
}

inline const wchar_t* doublePinyinSchemeDisplayName(DoublePinyinScheme scheme) {
    const size_t index = static_cast<size_t>(scheme);
    return index < kDoublePinyinSchemeCount ? kDoublePinyinSchemes[index].displayName : L"";
}

namespace DoublePinyin {

namespace detail {

inline const double_pinyin_generated::SchemeTable& TableFor(DoublePinyinScheme scheme) {
    static const double_pinyin_generated::SchemeTable kEmpty{nullptr, 0};
    const size_t index = static_cast<size_t>(scheme);
    return index < kDoublePinyinSchemeCount
        ? double_pinyin_generated::kSchemeTables[index]
        : kEmpty;
}

inline char AsciiLower(char ch) {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
}

inline bool StartsWith(std::string_view value, std::string_view prefix) {
    return value.size() >= prefix.size() && value.substr(0, prefix.size()) == prefix;
}

inline std::pair<const double_pinyin_generated::Entry*, const double_pinyin_generated::Entry*>
ExactRange(const double_pinyin_generated::SchemeTable& table, std::string_view code) {
    const auto* begin = table.entries;
    const auto* end = table.entries + table.count;
    const auto* first = std::lower_bound(
        begin,
        end,
        code,
        [](const double_pinyin_generated::Entry& entry, std::string_view value) {
            return std::string_view(entry.code) < value;
        });
    const auto* last = first;
    while (last != end && std::string_view(last->code) == code) {
        ++last;
    }
    return {first, last};
}

inline std::pair<const double_pinyin_generated::Entry*, const double_pinyin_generated::Entry*>
PrefixRange(const double_pinyin_generated::SchemeTable& table, std::string_view prefix) {
    const auto* begin = table.entries;
    const auto* end = table.entries + table.count;
    const auto* first = std::lower_bound(
        begin,
        end,
        prefix,
        [](const double_pinyin_generated::Entry& entry, std::string_view value) {
            return std::string_view(entry.code) < value;
        });
    const auto* last = first;
    while (last != end && StartsWith(last->code, prefix)) {
        ++last;
    }
    return {first, last};
}

inline bool HasExactCode(const double_pinyin_generated::SchemeTable& table, std::string_view code) {
    const auto range = ExactRange(table, code);
    return range.first != range.second;
}

inline size_t MaxCodeLength(const double_pinyin_generated::SchemeTable& table) {
    size_t result = 0;
    for (size_t i = 0; i < table.count; ++i) {
        result = std::max(result, std::string_view(table.entries[i].code).size());
    }
    return result;
}

inline std::string CommonSyllablePrefix(
    const double_pinyin_generated::SchemeTable& table,
    std::string_view codePrefix) {
    const auto range = PrefixRange(table, codePrefix);
    if (range.first == range.second) {
        return {};
    }

    std::string prefix = range.first->syllable;
    for (const auto* entry = range.first + 1; entry != range.second; ++entry) {
        std::string_view syllable(entry->syllable);
        size_t length = 0;
        while (length < prefix.size() && length < syllable.size() &&
               prefix[length] == syllable[length]) {
            ++length;
        }
        prefix.resize(length);
        if (prefix.empty()) {
            break;
        }
    }
    return prefix;
}

inline std::string PartialPrefix(
    const double_pinyin_generated::SchemeTable& table,
    const std::string& input) {
    std::string decoded = CommonSyllablePrefix(table, input);
    return decoded.empty() ? input : decoded;
}

struct SegmentPath {
    std::string pinyin;
    int fallbackCount = 0;
    int fallbackPenalty = 0;
    int syllableCount = 0;
};

inline bool PathLess(const SegmentPath& left, const SegmentPath& right) {
    if (left.fallbackCount != right.fallbackCount) {
        return left.fallbackCount < right.fallbackCount;
    }
    if (left.fallbackPenalty != right.fallbackPenalty) {
        return left.fallbackPenalty < right.fallbackPenalty;
    }
    if (left.syllableCount != right.syllableCount) {
        return left.syllableCount < right.syllableCount;
    }
    return left.pinyin < right.pinyin;
}

inline void NormalizePaths(std::vector<SegmentPath>& paths, size_t limit) {
    std::sort(paths.begin(), paths.end(), PathLess);
    std::vector<SegmentPath> unique;
    unique.reserve(std::min(paths.size(), limit));
    for (const SegmentPath& path : paths) {
        if (!unique.empty() && unique.back().pinyin == path.pinyin) {
            continue;
        }
        unique.push_back(path);
        if (unique.size() == limit) {
            break;
        }
    }
    paths.swap(unique);
}

inline std::vector<std::string> DecodeSegment(
    const std::string& input,
    DoublePinyinScheme scheme,
    size_t maxResults) {
    if (input.empty()) {
        return {std::string()};
    }

    const auto& table = TableFor(scheme);
    if (table.entries == nullptr || table.count == 0) {
        return {input};
    }

    const size_t inputLength = input.size();
    const size_t codeLength = MaxCodeLength(table);
    const size_t pathLimit = std::max<size_t>(64, maxResults * 8);
    std::vector<std::vector<SegmentPath>> states(inputLength + 1);
    states[0].push_back(SegmentPath{});

    for (size_t position = 0; position < inputLength; ++position) {
        NormalizePaths(states[position], pathLimit);
        if (states[position].empty()) {
            continue;
        }

        const size_t remaining = inputLength - position;
        const size_t maxLength = std::min(codeLength, remaining);
        for (const SegmentPath& path : states[position]) {
            for (size_t length = maxLength; length > 0; --length) {
                const std::string code = input.substr(position, length);
                const auto range = ExactRange(table, code);
                for (const auto* entry = range.first; entry != range.second; ++entry) {
                    SegmentPath next = path;
                    next.pinyin += entry->syllable;
                    ++next.syllableCount;
                    states[position + length].push_back(std::move(next));
                }
            }

            SegmentPath fallback = path;
            if (remaining == 1) {
                fallback.pinyin += PartialPrefix(table, input.substr(position));
            } else {
                fallback.pinyin.push_back(input[position]);
            }
            ++fallback.fallbackCount;
            fallback.fallbackPenalty += static_cast<int>(inputLength - position);
            states[position + 1].push_back(std::move(fallback));
        }
    }

    NormalizePaths(states[inputLength], pathLimit);
    if (states[inputLength].empty()) {
        return {input};
    }

    const int bestFallback = states[inputLength].front().fallbackCount;
    std::vector<std::string> results;
    results.reserve(std::min(maxResults, states[inputLength].size()));
    for (const SegmentPath& path : states[inputLength]) {
        if (path.fallbackCount != bestFallback) {
            break;
        }
        if (std::find(results.begin(), results.end(), path.pinyin) == results.end()) {
            results.push_back(path.pinyin);
            if (results.size() == maxResults) {
                break;
            }
        }
    }
    return results;
}

inline std::vector<std::string> SplitSegments(const std::string& raw) {
    std::vector<std::string> segments;
    std::string current;
    for (char ch : raw) {
        ch = AsciiLower(ch);
        if (ch == '\'') {
            segments.push_back(current);
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    segments.push_back(current);
    return segments;
}

struct StrictSegmentPath {
    std::string pinyin;
    int partialPenalty = 0;
    int syllableCount = 0;
};

inline bool StrictPathLess(const StrictSegmentPath& left, const StrictSegmentPath& right) {
    if (left.partialPenalty != right.partialPenalty) {
        return left.partialPenalty < right.partialPenalty;
    }
    if (left.syllableCount != right.syllableCount) {
        return left.syllableCount < right.syllableCount;
    }
    return left.pinyin < right.pinyin;
}

inline void NormalizeStrictPaths(std::vector<StrictSegmentPath>& paths, size_t limit) {
    std::sort(paths.begin(), paths.end(), StrictPathLess);
    std::vector<StrictSegmentPath> unique;
    unique.reserve(std::min(paths.size(), limit));
    for (const StrictSegmentPath& path : paths) {
        if (!unique.empty() && unique.back().pinyin == path.pinyin) {
            continue;
        }
        unique.push_back(path);
        if (unique.size() == limit) {
            break;
        }
    }
    paths.swap(unique);
}

inline bool DecodeSegmentStrict(
    const std::string& input,
    DoublePinyinScheme scheme,
    std::string& out) {
    out.clear();
    if (input.empty()) {
        return true;
    }

    const auto& table = TableFor(scheme);
    if (table.entries == nullptr || table.count == 0) {
        return false;
    }

    const size_t inputLength = input.size();
    const size_t codeLength = MaxCodeLength(table);
    constexpr size_t kPathLimit = 64;
    std::vector<std::vector<StrictSegmentPath>> states(inputLength + 1);
    states[0].push_back(StrictSegmentPath{});

    for (size_t position = 0; position < inputLength; ++position) {
        NormalizeStrictPaths(states[position], kPathLimit);
        if (states[position].empty()) {
            continue;
        }

        const size_t remaining = inputLength - position;
        const size_t maxLength = std::min(codeLength, remaining);
        for (const StrictSegmentPath& path : states[position]) {
            for (size_t length = maxLength; length > 0; --length) {
                const std::string code = input.substr(position, length);
                const auto range = ExactRange(table, code);
                for (const auto* entry = range.first; entry != range.second; ++entry) {
                    StrictSegmentPath next = path;
                    next.pinyin += entry->syllable;
                    ++next.syllableCount;
                    states[position + length].push_back(std::move(next));
                }
            }

            // A final unfinished code is valid only when it is a real prefix
            // in this scheme's table. There is deliberately no arbitrary
            // character-by-character fallback here.
            const std::string_view tail(input.data() + position, remaining);
            const auto prefixRange = PrefixRange(table, tail);
            if (prefixRange.first != prefixRange.second) {
                const std::string decodedTail = CommonSyllablePrefix(table, tail);
                if (!decodedTail.empty()) {
                    StrictSegmentPath next = path;
                    next.pinyin += decodedTail;
                    ++next.syllableCount;
                    next.partialPenalty += static_cast<int>(remaining);
                    states[inputLength].push_back(std::move(next));
                }
            }
        }
    }

    NormalizeStrictPaths(states[inputLength], kPathLimit);
    if (states[inputLength].empty() || states[inputLength].front().pinyin.empty()) {
        return false;
    }
    out = std::move(states[inputLength].front().pinyin);
    return true;
}

}  // namespace detail

inline bool UsesSemicolon(DoublePinyinScheme scheme) {
    const size_t index = static_cast<size_t>(scheme);
    return index < kDoublePinyinSchemeCount && kDoublePinyinSchemes[index].usesSemicolon;
}

inline std::string NormalizeFullPinyin(const std::string& raw) {
    std::string result;
    result.reserve(raw.size());
    for (char ch : raw) {
        if (ch == '\'') {
            continue;
        }
        result.push_back(detail::AsciiLower(ch));
    }
    return result;
}

inline std::vector<std::string> DecodeVariants(
    const std::string& raw,
    DoublePinyinScheme scheme,
    size_t maxResults) {
    if (maxResults == 0) {
        return {};
    }

    const size_t index = static_cast<size_t>(scheme);
    if (index >= kDoublePinyinSchemeCount || raw.empty()) {
        return {NormalizeFullPinyin(raw)};
    }

    std::vector<std::string> combined{std::string()};
    for (const std::string& segment : detail::SplitSegments(raw)) {
        if (segment.empty()) {
            continue;
        }
        const auto variants = detail::DecodeSegment(segment, scheme, maxResults);
        std::vector<std::string> next;
        for (const std::string& prefix : combined) {
            for (const std::string& variant : variants) {
                std::string value = prefix + variant;
                if (std::find(next.begin(), next.end(), value) == next.end()) {
                    next.push_back(std::move(value));
                    if (next.size() == maxResults) {
                        break;
                    }
                }
            }
            if (next.size() == maxResults) {
                break;
            }
        }
        combined.swap(next);
        if (combined.empty()) {
            break;
        }
    }

    if (combined.empty()) {
        combined.push_back(NormalizeFullPinyin(raw));
    }
    return combined;
}

inline bool TryDecodeBest(
    const std::string& raw,
    DoublePinyinScheme scheme,
    std::string& out) {
    out.clear();
    const size_t index = static_cast<size_t>(scheme);
    if (raw.empty() || index >= kDoublePinyinSchemeCount) {
        return false;
    }

    std::string result;
    bool sawSegment = false;
    for (const std::string& segment : detail::SplitSegments(raw)) {
        if (segment.empty()) {
            continue;
        }
        sawSegment = true;
        std::string decoded;
        if (!detail::DecodeSegmentStrict(segment, scheme, decoded) || decoded.empty()) {
            out.clear();
            return false;
        }
        result += decoded;
    }

    if (!sawSegment || result.empty()) {
        out.clear();
        return false;
    }
    out = std::move(result);
    return true;
}

inline std::string DecodeBest(const std::string& raw, DoublePinyinScheme scheme) {
    const auto variants = DecodeVariants(raw, scheme, 1);
    return variants.empty() ? NormalizeFullPinyin(raw) : variants.front();
}

inline bool CanContinueWithSemicolon(const std::string& raw, DoublePinyinScheme scheme) {
    if (!UsesSemicolon(scheme)) {
        return false;
    }

    const size_t apostrophe = raw.find_last_of('\'');
    const std::string segment = NormalizeFullPinyin(
        apostrophe == std::string::npos ? raw : raw.substr(apostrophe + 1));
    if (segment.empty() || segment.back() == ';') {
        return false;
    }

    const auto& table = detail::TableFor(scheme);
    if (table.entries == nullptr || table.count == 0) {
        return false;
    }

    const size_t segmentLength = segment.size();
    std::vector<bool> reachable(segmentLength + 1, false);
    reachable[0] = true;
    const size_t codeLength = detail::MaxCodeLength(table);
    for (size_t position = 0; position < segmentLength; ++position) {
        if (!reachable[position]) {
            continue;
        }
        const size_t maxLength = std::min(codeLength, segmentLength - position);
        for (size_t length = 1; length <= maxLength; ++length) {
            if (detail::HasExactCode(table, segment.substr(position, length))) {
                reachable[position + length] = true;
            }
        }
    }

    if (!reachable[segmentLength - 1]) {
        return false;
    }

    const std::string tail(1, segment.back());
    if (detail::HasExactCode(table, tail)) {
        return false;
    }
    return detail::HasExactCode(table, tail + ";");
}

}  // namespace DoublePinyin
