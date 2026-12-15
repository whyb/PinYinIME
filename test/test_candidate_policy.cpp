// test/test_candidate_policy.cpp — Unified candidate generation and ranking policy regression.
//
// Why this file exists:
// Candidate policy used to be checked piecemeal in test_lattice_decoder,
// test_prefix_candidates_dict, test_incremental_decoder, test_user_dict and
// test_candidate_stability. Those checks failed for different reasons but all
// protected the same user-visible invariant: a valid phrase must remain
// reachable and must not be displaced by a weaker shorter path.
//
// Keeping one ordered suite makes those contracts explicit:
//   Generation_*       exact words and partial prefixes keep their spans/type.
//   Ranking_*          complete words, predictive completions and context win
//                      over weaker candidates before a quota trims the list.
//   Incremental_*      typing/backspace must not discard an already valid path.
//   Stability_*        an unfinished tail must never produce an empty popup.
//   RealDictionary_*   the policy must work on the shipped dict.bin, not only
//                      on synthetic frequencies. The single-syllable/word matrix
//                      compares full pinyin with all seven double-pinyin
//                      schemes so a mode-specific quota/dedupe regression
//                      cannot hide behind one hand-picked case.
//
// Real-dictionary coverage intentionally includes bixuejian -> 碧血剑. The word
// exists in rime-ice/cn_dicts/tencent.dict.yaml line 727078, but the old
// compiler selected only the xie reading of 血 and produced bixiejian. A merged
// test that skipped this layer still would miss the reported disappearance.
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../dll/candidate_assembler.h"
#include "../dll/context_model.h"
#include "../dll/incremental_decoder.h"
#include "../dll/input_session.h"
#include "../dll/lattice_decoder.h"
#include "../dll/syllable_graph.h"
#include "../shared/dict_binary.h"
#include "../shared/double_pinyin.h"
#include "../shared/ipc_protocol.h"
#include "../shared/pinyin_syllables.h"
#include "test_common.h"

namespace {

int g_failures = 0;

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

using Dictionary = std::unordered_map<std::string, std::vector<LexiconEntry>>;

void Add(Dictionary& dictionary, const std::string& key,
         const std::string& word, int frequency) {
    dictionary[key].push_back({word, frequency, 0});
}

std::vector<LexiconEntry> Lookup(const Dictionary& dictionary,
                                 const std::string& key) {
    auto it = dictionary.find(key);
    return it == dictionary.end() ? std::vector<LexiconEntry>{} : it->second;
}

const CandidateMeta* FindCandidate(const std::vector<CandidateMeta>& candidates,
                                   const std::string& text,
                                   CandidateType type,
                                   std::size_t raw_end = static_cast<std::size_t>(-1),
                                   std::size_t syllable_end = static_cast<std::size_t>(-1)) {
    for (const auto& candidate : candidates) {
        if (candidate.text != text || candidate.type != type) continue;
        if (raw_end != static_cast<std::size_t>(-1) &&
            candidate.consumed_raw.end != raw_end) continue;
        if (syllable_end != static_cast<std::size_t>(-1) &&
            candidate.consumed_syllable.end != syllable_end) continue;
        return &candidate;
    }
    return nullptr;
}

bool Contains(const std::vector<CandidateMeta>& candidates,
              const std::string& text,
              CandidateType type,
              std::size_t raw_end,
              std::size_t syllable_end) {
    return FindCandidate(candidates, text, type, raw_end, syllable_end) != nullptr;
}

std::size_t IndexOf(const std::vector<CandidateMeta>& candidates,
                    const std::string& text) {
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].text == text) return i;
    }
    return candidates.size();
}

bool StartsWith(const std::string& value, const std::string& prefix) {
    return value.size() >= prefix.size() &&
           value.compare(0, prefix.size(), prefix) == 0;
}

std::vector<std::string> TextList(const std::vector<CandidateMeta>& candidates) {
    std::vector<std::string> result;
    result.reserve(candidates.size());
    for (const auto& candidate : candidates) result.push_back(candidate.text);
    return result;
}

std::vector<CandidateMeta> AssembleLattice(LatticeResult lattice) {
    return CandidateAssembler::Assemble(std::move(lattice), {}, 24, 16, 48);
}

Dictionary MakeLongWordDictionary() {
    Dictionary dictionary;
    Add(dictionary, "shang", "上", 1000);
    Add(dictionary, "wu", "午", 1000);
    Add(dictionary, "tou", "头", 1000);
    Add(dictionary, "ying", "影", 1000);
    Add(dictionary, "ji", "机", 1000);
    Add(dictionary, "shangwu", "商务", 5000);
    Add(dictionary, "touying", "投影", 5000);
    Add(dictionary, "shangwutouying", "商务投影", 20000);
    Add(dictionary, "shangwutouyingji", "商务投影机", 50000);
    return dictionary;
}

LatticeResult DecodeSynthetic(IncrementalDecoder& decoder,
                              const Dictionary& dictionary,
                              const std::string& key) {
    return decoder.decode(
        key, key.size(), {}, true, 1,
        [&dictionary](const std::string& lookup) {
            return Lookup(dictionary, lookup);
        });
}

void PrintFirst(const char* label, const std::vector<CandidateMeta>& candidates) {
    std::printf("%s:", label);
    const std::size_t count = (std::min)(candidates.size(), static_cast<std::size_t>(10));
    for (std::size_t i = 0; i < count; ++i) {
        std::printf(" %s", candidates[i].text.c_str());
    }
    std::printf("\n");
}

// Original failure: an exact full sentence or exact whole word could be
// discarded while a prefix survived. This locks the type/span metadata that the
// ranker later uses to put the complete word tier first.
void TestGenerationExactAndPrefixSpans() {
    Dictionary dictionary;
    Add(dictionary, "ni", "你", 1000000);
    Add(dictionary, "ni", "尼", 1000);
    Add(dictionary, "jin", "进", 6000);
    Add(dictionary, "jin", "今", 5000);
    Add(dictionary, "jin", "近", 4000);
    Add(dictionary, "nijin", "你进", 10000);
    Add(dictionary, "nijin", "你今", 5000);
    Add(dictionary, "nijin", "你近", 4000);
    Add(dictionary, "tian", "天", 10000);
    Add(dictionary, "nijintian", "你今天", 10000);
    Add(dictionary, "nijintian", "尼今天", 100);

    const SyllableGraph graph = SyllableGraph::Build("nijintian", 9, {}, true);
    LatticeResult lattice = LatticeDecoder::Decode(
        graph, 24, 4,
        [&dictionary](const std::string& key) {
            return Lookup(dictionary, key);
        });
    const auto candidates = AssembleLattice(std::move(lattice));

    const CandidateMeta* full = FindCandidate(
        candidates, "你今天", CandidateType::FullSentence, 9, 3);
    Expect(full != nullptr, "full sentence 你今天 is present");
    if (full) {
        Expect(full->score.token_count == 1, "exact full word is one token");
        Expect(full->score.system_frequency == 10000,
               "exact full word keeps system frequency");
    }
    Expect(FindCandidate(candidates, "你", CandidateType::Prefix, 2, 1) != nullptr,
           "prefix 你 keeps the ni span");
    Expect(FindCandidate(candidates, "你进", CandidateType::Prefix, 5, 2) != nullptr,
           "prefix 你进 keeps the nijin span");
    Expect(FindCandidate(candidates, "你今", CandidateType::Prefix, 5, 2) != nullptr,
           "prefix 你今 keeps the nijin span");
    Expect(FindCandidate(candidates, "你近", CandidateType::Prefix, 5, 2) != nullptr,
           "prefix 你近 keeps the nijin span");
}

// Original failure from 4c05b51: the decoder emitted 32 ordinary paths and the
// ordinary max_full quota removed a high-frequency predictive completion before
// the user could ever see it. The strongest predictive completion therefore has
// a protected slot outside the normal quota; this test prevents that protection
// from being removed as an accidental shortcut.
void TestRankingPredictiveCompletionSurvivesFullQuota() {
    LatticeResult lattice;
    for (int i = 0; i < 32; ++i) {
        CandidateMeta ordinary;
        ordinary.text = "候选" + std::to_string(i);
        ordinary.type = CandidateType::FullSentence;
        ordinary.consumed_raw = {0, 4, true};
        ordinary.consumed_syllable = {0, 1, true};
        ordinary.score.total_score = 100.0 - i;
        ordinary.score.path_score = ordinary.score.total_score;
        ordinary.score.token_count = 2;
        lattice.full_sentence.push_back(std::move(ordinary));
    }
    lattice.full_sentence.push_back(
        CandidateAssembler::MakeInputCompletion("目标词", 10, 4, 2, false));

    const auto candidates = CandidateAssembler::Assemble(
        std::move(lattice), {}, 24, 12, 48);
    Expect(std::any_of(candidates.begin(), candidates.end(),
                       [](const CandidateMeta& candidate) {
                           return candidate.text == "目标词";
                       }),
           "predictive completion survives the ordinary full-candidate quota");
}

// Original failure from 4c05b51: once a shorter prefix was stable, typing the
// rest of a different whole word kept the shorter prefix first. A composed
// completion must be allowed to lead when the newly typed tail is stronger.
void TestRankingComposedCompletionLeadsShortPrefix() {
    Dictionary dictionary;
    Add(dictionary, "wo", "我", 1000000);
    Add(dictionary, "wei", "为", 800000);
    Add(dictionary, "le", "了", 900000);
    Add(dictionary, "weile", "为了", 50000);

    IncrementalDecoder decoder;
    const std::string key = "woweil";
    LatticeResult lattice = DecodeSynthetic(decoder, dictionary, key);
    lattice.full_sentence.push_back(
        CandidateAssembler::MakeComposedCompletion("我为来", 0, key.size(), 4));
    const auto candidates = AssembleLattice(std::move(lattice));
    Expect(!candidates.empty() && candidates.front().text == "我为来",
           "tail completion ranks ahead of the shorter stable prefix");
}

// Original failure from ff67d34: the first candidate regressed from 引用/引用的
// to 因用 while the user continued typing, and backspace did not restore the
// previous ordered view. Incremental state may reuse work, but it must preserve
// the same candidate text order as a cold decode.
void TestIncrementalIncompleteTailKeepsExactWordPrefix() {
    Dictionary dictionary;
    Add(dictionary, "yin", "因", 900000);
    Add(dictionary, "yong", "用", 800000);
    Add(dictionary, "de", "的", 1000000);
    Add(dictionary, "da", "大", 700000);
    Add(dictionary, "yinyong", "引用", 500000);
    Add(dictionary, "yinyongde", "引用的", 100000);
    Add(dictionary, "daima", "代码", 400000);

    IncrementalDecoder decoder;
    std::vector<std::string> yinyongdeCandidates;
    for (const std::string& key : {
             std::string("yinyong"),
             std::string("yinyongd"),
             std::string("yinyongde"),
             std::string("yinyongded"),
             std::string("yinyongdeda"),
             std::string("yinyongdedai"),
             std::string("yinyongdedaim"),
             std::string("yinyongdedaima")}) {
        const auto candidates = AssembleLattice(DecodeSynthetic(decoder, dictionary, key));
        IncrementalDecoder coldDecoder;
        const auto coldCandidates = AssembleLattice(
            DecodeSynthetic(coldDecoder, dictionary, key));
        Expect(TextList(candidates) == TextList(coldCandidates),
               "incremental incomplete-tail result matches cold decode");
        Expect(!candidates.empty(), "incomplete-tail sequence has candidates");
        if (!candidates.empty()) {
            Expect(candidates.front().text.rfind("引用", 0) == 0,
                   "incomplete-tail sequence keeps the exact-word prefix");
            Expect(candidates.front().text.rfind("因用", 0) != 0,
                   "incomplete-tail sequence rejects character concatenation");
        }
        if (key == "yinyongde") yinyongdeCandidates = TextList(candidates);
    }

    const auto restored = AssembleLattice(DecodeSynthetic(decoder, dictionary, "yinyongde"));
    Expect(TextList(restored) == yinyongdeCandidates,
           "backspace restore keeps the exact-word candidate order");
}

// Original failure: an accepted shorter path disappeared when the unfinished
// tail made the graph ambiguous. The deeper 我为了 path must remain reachable.
void TestIncrementalAmbiguousTailKeepsDeeperPrefix() {
    Dictionary dictionary;
    Add(dictionary, "wo", "我", 1000000);
    Add(dictionary, "wei", "为", 800000);
    Add(dictionary, "le", "了", 900000);
    Add(dictionary, "weile", "为了", 50000);

    IncrementalDecoder decoder;
    for (const std::string& key : {
             std::string("wowei"),
             std::string("woweil"),
             std::string("woweile"),
             std::string("woweilen")}) {
        const auto candidates = AssembleLattice(DecodeSynthetic(decoder, dictionary, key));
        Expect(!candidates.empty(), "ambiguous tail keeps candidates");
        if (key == "woweilen") {
            Expect(!candidates.empty() && StartsWith(candidates.front().text, "我为了"),
                   "ambiguous len path retains the deeper 我为了 prefix");
        }
    }
}

// Original user-dict regression: continuing input made the leading candidate
// shorter than the one already shown. The first candidate may change when a new
// valid word is formed, but it must not fall back to a strict prefix of the
// previously displayed candidate.
void TestIncrementalCandidateDoesNotShorten() {
    Dictionary dictionary;
    Add(dictionary, "w", "我", 100000);
    Add(dictionary, "wo", "我", 100000);
    Add(dictionary, "wowe", "我为", 100000);
    Add(dictionary, "wowei", "我为", 100000);
    Add(dictionary, "weile", "为了", 100000);
    Add(dictionary, "woweile", "我为了", 100000);

    IncrementalDecoder decoder;
    std::string previous;
    std::string typed;
    for (char ch : std::string("woweilen")) {
        typed.push_back(ch);
        const auto candidates = AssembleLattice(DecodeSynthetic(decoder, dictionary, typed));
        // A lone initial consonant is not yet a complete lookup key in the
        // low-level decoder; the engine-level popup starts from the first valid
        // syllable prefix. Once a candidate exists, it must keep existing.
        if (typed.size() >= 2) {
            Expect(!candidates.empty(), "progressive candidate sequence never becomes empty");
        }
        if (!candidates.empty()) {
            const std::string& current = candidates.front().text;
            Expect(previous.empty() || current == previous ||
                   !(current.size() < previous.size() && StartsWith(previous, current)),
                   "leading candidate does not shorten on further input");
            previous = current;
        }
    }
}

// Backspace must restore the cached prefix's full ordered view, not just produce
// any non-empty list. Stable ids are included because candidate selection relies
// on them for the same visible row after a cache round-trip.
void TestStabilityBackspaceRestoresOrder() {
    const Dictionary dictionary = MakeLongWordDictionary();
    IncrementalDecoder decoder;
    const auto prefixCandidates = AssembleLattice(
        DecodeSynthetic(decoder, dictionary, "shangwutouying"));
    (void)DecodeSynthetic(decoder, dictionary, "shangwutouyingji");
    const auto restoredCandidates = AssembleLattice(
        DecodeSynthetic(decoder, dictionary, "shangwutouying"));

    Expect(prefixCandidates.size() == restoredCandidates.size(),
           "backspace restores candidate count");
    if (prefixCandidates.size() == restoredCandidates.size()) {
        for (std::size_t i = 0; i < prefixCandidates.size(); ++i) {
            Expect(prefixCandidates[i].text == restoredCandidates[i].text &&
                   prefixCandidates[i].stable_id == restoredCandidates[i].stable_id,
                   "backspace restores candidate order and stable id");
        }
    }
}

std::vector<LexiconEntry> LookupExact(const BinaryDictReader& reader,
                                      const std::string& key) {
    std::vector<LexiconEntry> entries;
    uint32_t count = 0;
    const DictFileEntry* found = reader.find(key, count);
    if (!found || count == 0) return entries;
    const uint32_t limit = (std::min)(count, 64u);
    entries.reserve(limit);
    for (uint32_t i = 0; i < limit; ++i) {
        const char* word = reader.getWord(found[i].word_offset);
        if (!word || word[0] == '\0') continue;
        entries.push_back({word, found[i].frequency, 0});
    }
    return entries;
}

std::vector<CandidateMeta> DecodeReal(const BinaryDictReader& reader,
                                      const std::string& key,
                                      const ContextState* context = nullptr) {
    const SyllableGraph graph = SyllableGraph::Build(key, key.size(), {}, true);
    LatticeResult lattice = LatticeDecoder::Decode(
        graph, 24, 64,
        [&reader](const std::string& lookup) {
            return LookupExact(reader, lookup);
        });
    if (context) {
        ContextModel::Apply(lattice.full_sentence, *context, key);
        ContextModel::Apply(lattice.prefixes, *context, key);
    }
    return AssembleLattice(std::move(lattice));
}

std::vector<CandidateMeta> DecodeRealIncremental(
    IncrementalDecoder& decoder,
    const BinaryDictReader& reader,
    const std::string& key) {
    const LatticeResult lattice = decoder.decode(
        key, key.size(), {}, true, 1,
        [&reader](const std::string& lookup) {
            return LookupExact(reader, lookup);
        });
    return AssembleLattice(lattice);
}

std::string EncodeSyllableForScheme(
    DoublePinyinScheme scheme,
    std::string_view syllable) {
    const size_t index = static_cast<size_t>(scheme);
    if (index >= kDoublePinyinSchemeCount) return {};
    const auto& table = double_pinyin_generated::kSchemeTables[index];
    for (size_t i = 0; i < table.count; ++i) {
        if (syllable == table.entries[i].syllable) {
            return table.entries[i].code;
        }
    }
    return {};
}

std::string EncodeFullPinyinForScheme(
    const std::string& key,
    DoublePinyinScheme scheme) {
    std::string raw;
    const auto segments = pinyin_syllables::Segment(key);
    if (segments.empty()) return {};
    for (const auto& segment : segments) {
        if (!segment.complete) return {};
        const std::string code = EncodeSyllableForScheme(
            scheme, std::string_view(key).substr(segment.begin,
                                                  segment.end - segment.begin));
        if (code.empty()) return {};
        raw += code;
    }
    return raw;
}

// The engine receives a canonical full-pinyin key after double-pinyin decoding.
// This helper reproduces the two candidate sources used by PinyinEngine: the
// lattice decoder and the exact/prefix dictionary completion. The raw length is
// deliberately the scheme-code length for double pinyin, matching production.
std::vector<CandidateMeta> AssembleRealKeyForMode(
    const BinaryDictReader& reader,
    const std::string& key,
    std::size_t rawLength,
    bool rawAligned) {
    IncrementalDecoder decoder;
    LatticeResult lattice = decoder.decode(
        key, rawLength, {}, rawAligned, 1,
        [&reader](const std::string& lookup) {
            return LookupExact(reader, lookup);
        });

    std::unordered_set<std::string> exactWords;
    for (const auto& entry : reader.queryExact(key, IPC_MAX_CANDIDATES)) {
        exactWords.insert(entry.first);
    }
    const auto segments = pinyin_syllables::Segment(key);
    const std::size_t syllableCount =
        (std::max)(static_cast<std::size_t>(1), segments.size());
    for (const auto& entry : reader.query(key, IPC_MAX_CANDIDATES)) {
        const bool exactWord = exactWords.count(entry.first) != 0;
        lattice.full_sentence.push_back(
            CandidateAssembler::MakeInputCompletion(
                entry.first, entry.second, rawLength, syllableCount, exactWord));
    }
    return AssembleLattice(std::move(lattice));
}

// Regression from the Microsoft double-pinyin report: "bi" had only a handful
// of candidates and omitted 碧, while full pinyin "bi" had several pages. The
// old assembler keyed full candidates by span, so the same visible word from
// the decoder (invalid raw span in double mode) and dictionary completion (valid
// raw span) survived as two quota entries. This is not scheme-specific: all
// double-pinyin schemes use the same canonical-key pipeline, so every scheme is
// checked against full pinyin for common single-syllable words and multi-syllable
// words, including the original bixuejian report.
void TestAllDoublePinyinSchemesMatchFullCandidatePools(
    const BinaryDictReader& reader) {
    struct Case {
        const char* key;
        const char* expected;
    };
    const Case cases[] = {
        {"bi", "碧"}, {"ni", "你"}, {"hao", "好"}, {"shi", "是"},
        {"zhong", "中"}, {"guo", "国"}, {"ren", "人"}, {"da", "大"},
        {"xue", "学"}, {"xian", "先"}, {"shang", "上"}, {"wu", "无"},
        {"ai", "爱"}, {"an", "安"}, {"ang", "昂"}, {"ou", "欧"},
        {"yu", "与"}, {"yi", "一"}, {"hua", "花"}, {"shui", "水"},
        {"tian", "天"}, {"le", "了"}, {"ye", "也"}, {"ma", "吗"},
        {"de", "的"}, {"he", "和"}, {"ge", "个"}, {"ke", "可"},
        {"zhe", "这"}, {"che", "车"}, {"she", "蛇"}, {"xie", "些"},
        {"jie", "接"}, {"yue", "越"},
        {"bixuejian", "碧血剑"}, {"nihao", "你好"},
        {"zhongguo", "中国"}, {"shijie", "世界"},
        {"xianzai", "现在"}, {"beijing", "北京"},
    };

    for (const Case& test : cases) {
        const std::string key(test.key);
        const auto full = AssembleRealKeyForMode(
            reader, key, key.size(), true);
        Expect(IndexOf(full, test.expected) < full.size(),
               "real dictionary: full candidate pool misses expected word");
        Expect(full.size() >= 20,
               "real dictionary: full candidate pool has fewer than 20 candidates");

        for (size_t schemeIndex = 0;
             schemeIndex < kDoublePinyinSchemeCount; ++schemeIndex) {
            const auto scheme = static_cast<DoublePinyinScheme>(schemeIndex);
            const std::string raw = EncodeFullPinyinForScheme(key, scheme);
            if (raw.empty()) {
                std::fprintf(stderr,
                             "FAIL: scheme %s has no code for full key %s\n",
                             doublePinyinSchemeToConfig(scheme).c_str(),
                             key.c_str());
                ++g_failures;
                continue;
            }
            std::string decoded;
            if (!DoublePinyin::TryDecodeBest(raw, scheme, decoded) ||
                decoded != key) {
                std::fprintf(stderr,
                             "FAIL: scheme %s code %s decodes to %s, expected %s\n",
                             doublePinyinSchemeToConfig(scheme).c_str(),
                             raw.c_str(), decoded.c_str(), key.c_str());
                ++g_failures;
                continue;
            }

            const auto doublePinyin = AssembleRealKeyForMode(
                reader, key, raw.size(), false);
            Expect(doublePinyin.size() >= 20,
                   "real dictionary: double candidate pool has fewer than 20 candidates");
            const bool sameSize = full.size() == doublePinyin.size();
            const bool sameText = std::all_of(
                full.begin(), full.end(),
                [&doublePinyin](const CandidateMeta& candidate) {
                    return IndexOf(doublePinyin, candidate.text) !=
                           doublePinyin.size();
                }) &&
                std::all_of(
                    doublePinyin.begin(), doublePinyin.end(),
                    [&full](const CandidateMeta& candidate) {
                        return IndexOf(full, candidate.text) != full.size();
                    });
            if (!sameSize || !sameText) {
                std::fprintf(stderr,
                             "FAIL: scheme %s %s -> %s pool differs "
                             "(full=%zu double=%zu)\n",
                             doublePinyinSchemeToConfig(scheme).c_str(),
                             raw.c_str(), key.c_str(), full.size(),
                             doublePinyin.size());
                const auto missing = [&](const std::vector<CandidateMeta>& from,
                                         const std::vector<CandidateMeta>& to) {
                    std::vector<std::string> result;
                    for (const auto& candidate : from) {
                        if (IndexOf(to, candidate.text) == to.size()) {
                            result.push_back(candidate.text);
                        }
                    }
                    return result;
                };
                const auto fullOnly = missing(full, doublePinyin);
                const auto doubleOnly = missing(doublePinyin, full);
                if (!fullOnly.empty()) {
                    std::fprintf(stderr, "  full-only:");
                    for (const auto& text : fullOnly) std::fprintf(stderr, " %s", text.c_str());
                    std::fprintf(stderr, "\n");
                }
                if (!doubleOnly.empty()) {
                    std::fprintf(stderr, "  double-only:");
                    for (const auto& text : doubleOnly) std::fprintf(stderr, " %s", text.c_str());
                    std::fprintf(stderr, "\n");
                }
                ++g_failures;
            }
        }
    }
}

std::vector<CandidateMeta> DecodeWithInputCompletions(
    const BinaryDictReader& reader,
    const std::string& key) {
    const SyllableGraph graph = SyllableGraph::Build(key, key.size(), {}, true);
    LatticeResult lattice = LatticeDecoder::Decode(
        graph, 24, 64,
        [&reader](const std::string& lookup) {
            return LookupExact(reader, lookup);
        });

    const auto segments = pinyin_syllables::Segment(key);
    const std::size_t syllableCount =
        (std::max)(static_cast<std::size_t>(1), segments.size());
    for (const auto& entry : reader.query(key, IPC_MAX_CANDIDATES)) {
        lattice.full_sentence.push_back(
            CandidateAssembler::MakeInputCompletion(
                entry.first, entry.second, key.size(), syllableCount, false));
    }
    return AssembleLattice(std::move(lattice));
}

void TestRealDictionaryCandidatePolicy(const BinaryDictReader& reader) {
    const auto nijintian = DecodeReal(reader, "nijintian");
    const auto xian = DecodeReal(reader, "xian");
    const auto shangwu = DecodeReal(reader, "shangwu");
    const auto shangwut = DecodeWithInputCompletions(reader, "shangwut");
    const auto bixuejian = DecodeReal(reader, "bixuejian");
    PrintFirst("nijintian", nijintian);
    PrintFirst("xian", xian);
    PrintFirst("shangwu", shangwu);
    PrintFirst("shangwut", shangwut);
    PrintFirst("bixuejian", bixuejian);

    Expect(Contains(nijintian, "你今天", CandidateType::FullSentence, 9, 3),
           "real dictionary: missing full 你今天");
    Expect(Contains(nijintian, "你", CandidateType::Prefix, 2, 1),
           "real dictionary: missing prefix 你");
    Expect(Contains(nijintian, "你进", CandidateType::Prefix, 5, 2),
           "real dictionary: missing prefix 你进");
    Expect(Contains(nijintian, "你今", CandidateType::Prefix, 5, 2),
           "real dictionary: missing prefix 你今");
    Expect(Contains(nijintian, "你近", CandidateType::Prefix, 5, 2),
           "real dictionary: missing prefix 你近");

    Expect(Contains(xian, "先", CandidateType::FullSentence, 4, 1),
           "real dictionary: missing 先 on xian path");
    Expect(Contains(xian, "现", CandidateType::FullSentence, 4, 1),
           "real dictionary: missing 现 on xian path");
    Expect(Contains(xian, "线", CandidateType::FullSentence, 4, 1),
           "real dictionary: missing 线 on xian path");
    Expect(Contains(xian, "西安", CandidateType::FullSentence, 4, 2),
           "real dictionary: missing 西安 on xi+an path");

    // Exact whole words must lead their own complete key. Otherwise a single
    // character from a prefix path can interrupt shangwu and make the popup
    // appear to ignore the dictionary hit.
    const char* const expectedShangwuWords[] = {"上午", "商务", "尚无", "尚武", "晌午"};
    for (std::size_t i = 0; i < std::size(expectedShangwuWords); ++i) {
        Expect(IndexOf(shangwu, expectedShangwuWords[i]) == i,
               "real dictionary: exact shangwu words are ordered first");
        const CandidateMeta* candidate = FindCandidate(
            shangwu, expectedShangwuWords[i], CandidateType::FullSentence);
        if (!candidate) {
            Expect(false, "real dictionary: missing exact shangwu whole word");
            continue;
        }
        Expect(candidate->score.token_count == 1,
               "real dictionary: exact shangwu word is one token");
        Expect(candidate->consumed_raw.end == 7 &&
               candidate->consumed_syllable.end == 2,
               "real dictionary: exact shangwu word consumes the full input");
    }
    const std::size_t shangPrefix = IndexOf(shangwu, "上");
    Expect(shangPrefix < shangwu.size(), "real dictionary: missing 上 prefix");
    for (const char* word : expectedShangwuWords) {
        Expect(IndexOf(shangwu, word) < shangPrefix,
               "real dictionary: exact shangwu words precede short prefixes");
    }

    Expect(IndexOf(nijintian, "你今天") < IndexOf(nijintian, "你"),
           "real dictionary: full sentence precedes its prefix");
    Expect(IndexOf(nijintian, "你") < IndexOf(nijintian, "你进"),
           "real dictionary: prefix order regressed");
    Expect(IndexOf(xian, "先") < IndexOf(xian, "西安") &&
           IndexOf(xian, "西安") < IndexOf(xian, "现"),
           "real dictionary: xian boundary order regressed");
    Expect(IndexOf(shangwut, "商务谈判") < IndexOf(shangwut, "商务"),
           "real dictionary: whole-word completion precedes shorter prefix");

    // After confirming 你进, context should promote 天 over 甜. This is the
    // context-reranking part of the old real-dictionary test, kept separate
    // from partial-commit behavior because it directly checks ordering.
    ContextState context;
    context.confirmed_text = "你进";
    const auto tian = DecodeReal(reader, "tian", &context);
    Expect(IndexOf(tian, "天") < IndexOf(tian, "甜"),
           "real dictionary: context ranks 天 before 甜");

    // The reported regression: tencent.dict.yaml has 碧血剑 with no explicit
    // reading. The compiler must emit the accepted xue reading as well as the
    // xie reading. Both query and assembled candidate are checked so a future
    // compiler or service regression cannot hide behind the other layer.
    const auto directBixuejian = reader.query("bixuejian", 16);
    Expect(std::any_of(directBixuejian.begin(), directBixuejian.end(),
                       [](const auto& entry) { return entry.first == "碧血剑"; }),
           "real dictionary: bixuejian key is missing 碧血剑");
    const CandidateMeta* bixuejianCandidate = FindCandidate(
        bixuejian, "碧血剑", CandidateType::FullSentence, 9, 3);
    Expect(bixuejianCandidate != nullptr,
           "real dictionary: bixuejian candidate list is missing 碧血剑");
    if (bixuejianCandidate) {
        Expect(bixuejianCandidate->score.token_count == 1,
               "real dictionary: 碧血剑 is an exact one-token word");
    }
    Expect(IndexOf(bixuejian, "碧血剑") < 5,
           "real dictionary: 碧血剑 is reachable in the first screen");
    const auto directBixiejian = reader.query("bixiejian", 16);
    Expect(std::any_of(directBixiejian.begin(), directBixiejian.end(),
                       [](const auto& entry) { return entry.first == "碧血剑"; }),
           "real dictionary: bixiejian should retain the alternate reading");

    // Reproduce the reported keystroke path, not only the final lookup. Each
    // prefix must match a cold decode, and the completed bixuejian sequence must
    // expose 碧血剑 as an exact candidate.
    IncrementalDecoder bixueDecoder;
    const std::string reported = "bixuejian";
    for (std::size_t length = 1; length <= reported.size(); ++length) {
        const std::string key = reported.substr(0, length);
        const auto candidates = DecodeRealIncremental(bixueDecoder, reader, key);
        IncrementalDecoder coldDecoder;
        const auto coldCandidates = DecodeRealIncremental(coldDecoder, reader, key);
        Expect(TextList(candidates) == TextList(coldCandidates),
               "real dictionary: bixuejian prefix differs from cold decode");
        if (key == reported) {
            Expect(std::any_of(candidates.begin(), candidates.end(),
                               [](const CandidateMeta& candidate) {
                                   return candidate.text == "碧血剑" &&
                                          candidate.type == CandidateType::FullSentence &&
                                          candidate.score.token_count == 1;
                               }),
                   "real dictionary: progressive bixuejian exposes exact 碧血剑");
        }
    }

    // Incremental progress must agree with a cold decode at every prefix. The
    // old bug was specifically visible after the first complete phrase became
    // stable: the leading 引用 path changed into character-by-character noise.
    IncrementalDecoder progressiveDecoder;
    const std::string progressive = "yinyongdedaima";
    for (std::size_t length = 1; length <= progressive.size(); ++length) {
        const std::string key = progressive.substr(0, length);
        const auto candidates = DecodeRealIncremental(progressiveDecoder, reader, key);
        IncrementalDecoder coldDecoder;
        const auto coldCandidates = DecodeRealIncremental(coldDecoder, reader, key);
        Expect(TextList(candidates) == TextList(coldCandidates),
               "real dictionary: progressive decode differs from cold decode");
        if (key.size() >= 7) {
            Expect(!candidates.empty(),
                   "real dictionary: progressive input lost every candidate");
            if (!candidates.empty()) {
                Expect(candidates.front().text.rfind("引用", 0) == 0,
                       "real dictionary: progressive input lost the 引用 path");
                Expect(candidates.front().text.rfind("因用", 0) != 0,
                       "real dictionary: progressive input regressed to 因用");
            }
        }
    }
}

// Historical partial-tail bug: adding one unfinished letter after a complete
// phrase made the whole candidate popup empty. The old test used ordinary seeds
// instead of the reporter's exact string so it caught the class rather than one
// accidental input. This is why this check remains dictionary-driven.
bool TestOneLetterTailsNeverEmpty(const BinaryDictReader& reader,
                                  const char* seed) {
    const auto baseline = reader.compose(seed, 16);
    if (baseline.empty()) return true;
    bool ok = true;
    for (char letter = 'a'; letter <= 'z'; ++letter) {
        const std::string tail(1, letter);
        if (reader.query(tail, 1).empty()) continue;
        const std::string partial = std::string(seed) + letter;
        if (reader.compose(partial, 16).empty()) {
            std::fprintf(stderr, "FAIL: empty candidates for unfinished tail: %s\n",
                         partial.c_str());
            ok = false;
        }
    }
    return ok;
}

bool TestSequentialTailNeverEmpty(const BinaryDictReader& reader,
                                  const char* seed,
                                  const char* tail) {
    if (reader.compose(seed, 16).empty()) return true;
    bool ok = true;
    std::string partial(seed);
    for (const char* p = tail; *p; ++p) {
        partial.push_back(*p);
        const std::string fragment(partial, std::string(seed).size());
        if (reader.query(fragment, 1).empty()) continue;
        if (reader.compose(partial, 16).empty()) {
            std::fprintf(stderr, "FAIL: empty candidates at unfinished tail: %s\n",
                         partial.c_str());
            ok = false;
        }
    }
    return ok;
}

// A real-dictionary counterpart for the double-pinyin page-count regression.
// Both modes must assemble the same visible candidate pool for the same
// canonical key. The raw_aligned flag is the only intentional difference: it
// tells the decoder whether raw spans can be mapped one-to-one to canonical
// pinyin, and must not reduce the number of usable candidates.
void TestFullAndDoublePinyinCandidatePoolParity(const BinaryDictReader& reader) {
    auto assembleForMode = [&reader](bool raw_aligned) {
        IncrementalDecoder decoder;
        LatticeResult lattice = decoder.decode(
            "bi", 2, {}, raw_aligned, 1,
            [&reader](const std::string& lookup) {
                return LookupExact(reader, lookup);
            });
        const auto entries = reader.query("bi", IPC_MAX_CANDIDATES);
        for (const auto& entry : entries) {
            lattice.full_sentence.push_back(
                CandidateAssembler::MakeInputCompletion(
                    entry.first, entry.second, 2, 1, true));
        }
        return AssembleLattice(std::move(lattice));
    };

    const auto full = assembleForMode(true);
    const auto doublePinyin = assembleForMode(false);
    std::printf("bi candidate parity: full=%zu double=%zu\n",
                full.size(), doublePinyin.size());
    Expect(full.size() == doublePinyin.size(),
           "real dictionary: full and double pinyin candidate pool sizes match");
    Expect(full.size() >= 20,
           "real dictionary: candidate pool spans several pages");
    Expect(!full.empty() && !doublePinyin.empty(),
           "real dictionary: candidate parity is not empty");
}

void TestStabilityUnfinishedTailNeverEmpty(const BinaryDictReader& reader) {
    const char* const seeds[] = {
        "nihao", "beijing", "zhongguo", "shijie", "xianzai", "xiawu", "haoyou"
    };
    const char* const tails[] = {"zhuang", "jintian"};
    bool ok = true;
    for (const char* seed : seeds) {
        ok = TestOneLetterTailsNeverEmpty(reader, seed) && ok;
        for (const char* tail : tails) {
            ok = TestSequentialTailNeverEmpty(reader, seed, tail) && ok;
        }
    }
    Expect(ok, "unfinished tail must never remove every candidate");
}

}  // namespace

int main() {
    TestGenerationExactAndPrefixSpans();
    TestRankingPredictiveCompletionSurvivesFullQuota();
    TestRankingComposedCompletionLeadsShortPrefix();
    TestIncrementalIncompleteTailKeepsExactWordPrefix();
    TestIncrementalAmbiguousTailKeepsDeeperPrefix();
    TestIncrementalCandidateDoesNotShorten();
    TestStabilityBackspaceRestoresOrder();

    const std::wstring dictPath = defaultDictPath();
    HANDLE file = CreateFileW(dictPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "FAIL: open dict.bin: %ls\n", dictPath.c_str());
        return 1;
    }
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping) {
        std::fprintf(stderr, "FAIL: map dict.bin\n");
        return 1;
    }
    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        std::fprintf(stderr, "FAIL: view dict.bin\n");
        CloseHandle(mapping);
        return 1;
    }

    BinaryDictReader reader;
    if (!reader.attach(view)) {
        std::fprintf(stderr, "FAIL: attach dict.bin\n");
        UnmapViewOfFile(view);
        CloseHandle(mapping);
        return 1;
    }

    std::printf("Loaded: %zu keys, %zu entries\n\n",
                reader.stateCount(), reader.entryCount());
    TestRealDictionaryCandidatePolicy(reader);
    TestFullAndDoublePinyinCandidatePoolParity(reader);
    TestAllDoublePinyinSchemesMatchFullCandidatePools(reader);
    TestStabilityUnfinishedTailNeverEmpty(reader);

    UnmapViewOfFile(view);
    CloseHandle(mapping);

    if (g_failures != 0) {
        std::fprintf(stderr, "%d candidate policy test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All candidate policy tests passed\n");
    return 0;
}