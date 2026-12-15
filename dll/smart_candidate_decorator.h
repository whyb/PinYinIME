// dll/smart_candidate_decorator.h — Loads exact-match extra candidates from
// rime-ice/opencc emoji.txt and others.txt.
#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

#include "../shared/pinyin_settings.h"
#include "candidate_meta.h"

class SmartCandidateDecorator {
public:
    void initialize(const std::wstring& dataDirectory);
    void clear();

    // Inserts an independent candidate immediately after every exact match in
    // the original first page. The inserted candidate is selected and committed
    // like any other candidate, without being learned into the user dictionary.
    void insertAfterFirstPageMatches(std::vector<CandidateMeta>& candidates,
                                     std::size_t firstPageCount,
                                     const PinyinSettings& settings) const;

    std::size_t emojiRuleCount() const { return m_emojiRules.size(); }
    std::size_t otherRuleCount() const { return m_otherRules.size(); }

private:
    using Rules = std::unordered_map<std::string, std::string>;

    static bool loadDictionary(const std::wstring& path,
                               bool skipDashLines,
                               Rules& rules);
    static const std::string* findRule(const Rules& rules,
                                       const std::string& candidateText);
    static CandidateMeta makeInsertedCandidate(const CandidateMeta& matched,
                                               const std::string& replacement);

    Rules m_emojiRules;
    Rules m_otherRules;
};
