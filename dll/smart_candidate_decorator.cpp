// dll/smart_candidate_decorator.cpp — Parses rime-ice emoji/others rules and
// inserts their replacement values as independent candidates after exact
// first-page matches.
#include "smart_candidate_decorator.h"

#include <algorithm>
#include <utility>

#include "../shared/runtime_paths.h"
#include "text_resource_io.h"

namespace {

bool isAsciiWhitespace(char value) {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

std::string trimAsciiWhitespace(const std::string& value) {
    std::size_t first = 0;
    while (first < value.size() && isAsciiWhitespace(value[first])) ++first;
    std::size_t last = value.size();
    while (last > first && isAsciiWhitespace(value[last - 1])) --last;
    return value.substr(first, last - first);
}

std::vector<std::string> splitTabs(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t begin = 0;
    for (;;) {
        const std::size_t tab = line.find('\t', begin);
        if (tab == std::string::npos) {
            fields.push_back(line.substr(begin));
            break;
        }
        fields.push_back(line.substr(begin, tab - begin));
        begin = tab + 1;
    }
    return fields;
}

std::string extractInsertionValue(const std::string& key,
                                  const std::string& replacement) {
    std::string value = trimAsciiWhitespace(replacement);
    if (key.empty() || value.empty() || value == key) return {};

    // emoji.txt and others.txt store "key<TAB>key value"; a three-column file
    // may store the value directly in the final column. Strip a leading key
    // only when it is followed by whitespace so a genuine value that merely
    // begins with the key is preserved.
    if (value.size() > key.size() &&
        value.compare(0, key.size(), key) == 0 &&
        isAsciiWhitespace(value[key.size()])) {
        value = trimAsciiWhitespace(value.substr(key.size()));
    }
    return value;
}

}  // namespace

void SmartCandidateDecorator::clear() {
    m_emojiRules.clear();
    m_otherRules.clear();
}

void SmartCandidateDecorator::initialize(const std::wstring& dataDirectory) {
    clear();
    const bool emojiLoaded = loadDictionary(
        pinyin_paths::JoinPath(dataDirectory, L"emoji.txt"),
        false, m_emojiRules);
    const bool othersLoaded = loadDictionary(
        pinyin_paths::JoinPath(dataDirectory, L"others.txt"),
        true, m_otherRules);
    if (!emojiLoaded || !othersLoaded) {
        OutputDebugStringA(
            "[PinyinIME] Smart candidate dictionaries are unavailable\n");
    }
}

bool SmartCandidateDecorator::loadDictionary(
    const std::wstring& path,
    bool skipDashLines,
    Rules& rules) {
    std::string content;
    if (!pinyin_text_io::readUtf8File(path, content)) return false;
    pinyin_text_io::stripUtf8Bom(content);

    for (const std::string& line : pinyin_text_io::splitLines(content)) {
        if (line.empty()) continue;
        const std::vector<std::string> fields = splitTabs(line);
        if (fields.size() < 2 || fields.front().empty()) continue;

        const std::string& key = fields.front();
        if (skipDashLines && key.front() == '-') continue;

        // Use the last non-empty tab column. Real rime-ice data uses two
        // columns ("key<TAB>key value"); this also supports the requested
        // three-column shape ("key<TAB>...<TAB>value") and trailing tabs.
        std::string replacement;
        for (std::size_t i = fields.size(); i > 1; --i) {
            std::string field = trimAsciiWhitespace(fields[i - 1]);
            if (!field.empty()) {
                replacement = std::move(field);
                break;
            }
        }

        const std::string value = extractInsertionValue(key, replacement);
        if (value.empty()) continue;
        rules[key] = value;
    }
    return true;
}

const std::string* SmartCandidateDecorator::findRule(
    const Rules& rules,
    const std::string& candidateText) {
    const auto it = rules.find(candidateText);
    return it == rules.end() ? nullptr : &it->second;
}

CandidateMeta SmartCandidateDecorator::makeInsertedCandidate(
    const CandidateMeta& matched,
    const std::string& replacement) {
    CandidateMeta inserted = matched;
    inserted.text = replacement;
    inserted.type = CandidateType::Fallback;
    inserted.score = CandidateScoreDetail{};
    inserted.suppress_learning = true;

    const std::uint64_t ownId = MakeStableCandidateId(
        inserted.type, inserted.text,
        inserted.consumed_raw, inserted.consumed_syllable);
    std::uint64_t mixed = matched.stable_id ^
        (ownId + 0x9e3779b97f4a7c15ull + (matched.stable_id << 6) +
         (matched.stable_id >> 2));
    if (mixed == 0) mixed = ownId;
    inserted.stable_id = mixed;
    return inserted;
}

void SmartCandidateDecorator::insertAfterFirstPageMatches(
    std::vector<CandidateMeta>& candidates,
    std::size_t firstPageCount,
    const PinyinSettings& settings) const {
    if (candidates.empty() || firstPageCount == 0 ||
        (!settings.smartCandidateEmoji && !settings.smartCandidateOthers)) {
        return;
    }

    const std::size_t matchLimit =
        (std::min)(firstPageCount, candidates.size());
    std::vector<CandidateMeta> expanded;
    expanded.reserve(candidates.size() + matchLimit * 2);

    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const std::string* emoji = nullptr;
        const std::string* other = nullptr;
        if (i < matchLimit) {
            if (settings.smartCandidateEmoji) {
                emoji = findRule(m_emojiRules, candidates[i].text);
            }
            if (settings.smartCandidateOthers) {
                other = findRule(m_otherRules, candidates[i].text);
            }
        }

        CandidateMeta original = std::move(candidates[i]);
        CandidateMeta emojiCandidate;
        const bool hasEmoji = emoji != nullptr;
        if (hasEmoji) {
            emojiCandidate = makeInsertedCandidate(original, *emoji);
        }
        CandidateMeta otherCandidate;
        const bool hasOther = other != nullptr;
        if (hasOther) {
            otherCandidate = makeInsertedCandidate(original, *other);
        }

        expanded.push_back(std::move(original));
        if (hasEmoji) expanded.push_back(std::move(emojiCandidate));
        if (hasOther) expanded.push_back(std::move(otherCandidate));
    }

    candidates = std::move(expanded);
}
