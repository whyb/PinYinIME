// test/test_incremental_decoder.cpp — Incremental decoder equivalence and long-word tests
#include <algorithm>
#include <cstdio>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "../dll/candidate_assembler.h"
#include "../dll/incremental_decoder.h"
#include "../dll/lattice_decoder.h"
#include "../dll/syllable_graph.h"

namespace {
int g_failures = 0;
void Expect(bool condition, const char* message) {
    if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message); ++g_failures; }
}
using Dictionary = std::unordered_map<std::string, std::vector<LexiconEntry>>;
void Add(Dictionary& dict, const std::string& key, const std::string& word, int frequency) {
    dict[key].push_back({word, frequency, 0});
}
std::vector<LexiconEntry> Lookup(const Dictionary& dict, const std::string& key) {
    auto it = dict.find(key);
    return it == dict.end() ? std::vector<LexiconEntry>{} : it->second;
}
const CandidateMeta* Find(const std::vector<CandidateMeta>& candidates,
                          const std::string& text, CandidateType type) {
    for (const auto& candidate : candidates)
        if (candidate.text == text && candidate.type == type) return &candidate;
    return nullptr;
}

bool Contains(const std::vector<CandidateMeta>& candidates, const std::string& text,
              CandidateType type) {
    return Find(candidates, text, type) != nullptr;
}
bool StartsWith(const std::string& value, const std::string& prefix) {
    return value.size() >= prefix.size() &&
           value.compare(0, prefix.size(), prefix) == 0;
}
std::vector<std::string> TextList(const std::vector<CandidateMeta>& candidates) {
    std::vector<std::string> result;
    for (const auto& candidate : candidates) result.push_back(candidate.text);
    return result;
}
Dictionary MakeDictionary() {
    Dictionary dict;
    Add(dict, "shang", "上", 1000);
    Add(dict, "wu", "午", 1000);
    Add(dict, "tou", "头", 1000);
    Add(dict, "ying", "影", 1000);
    Add(dict, "ji", "机", 1000);
    Add(dict, "shangwu", "商务", 5000);
    Add(dict, "touying", "投影", 5000);
    Add(dict, "yi", "仪", 1000);
    Add(dict, "she", "设", 1000);
    Add(dict, "bei", "备", 1000);
    Add(dict, "shangwutouying", "商务投影", 20000);
    Add(dict, "shangwutouyingji", "商务投影机", 50000);
    Add(dict, "shangwutouyingyi", "商务投影仪", 45000);
    Add(dict, "shangwutouyingshebei", "商务投影设备", 42000);
    return dict;
}
LatticeResult Decode(IncrementalDecoder& decoder, const Dictionary& dict,
                     const std::string& key, std::uint64_t version = 1) {
    return decoder.decode(key, key.size(), {}, true, version,
        [&dict](const std::string& lookup) { return Lookup(dict, lookup); });
}
void TestLongWordIsRecalledAcrossIncrementalBoundary() {
    const Dictionary dict = MakeDictionary();
    IncrementalDecoder incremental;
    IncrementalDecoder cold;
    const auto prefix = Decode(incremental, dict, "shangwutouying");
    Expect(Contains(prefix.full_sentence, "商务投影", CandidateType::FullSentence),
           "prefix contains 商务投影");
    const auto extended = Decode(incremental, dict, "shangwutouyingji");
    const auto coldExtended = Decode(cold, dict, "shangwutouyingji");
    const CandidateMeta* longWord = Find(
        extended.full_sentence, "商务投影机", CandidateType::FullSentence);
    Expect(longWord != nullptr,
           "incremental extension recalls 商务投影机 as one token");
    if (longWord) {
        Expect(longWord->consumed_raw.begin == 0 &&
               longWord->consumed_raw.end == 16 &&
               longWord->consumed_raw.valid,
               "long-word candidate carries the full raw span");
        Expect(longWord->consumed_syllable.end == 5,
               "long-word candidate carries five syllables");
        Expect(longWord->stable_id != 0,
               "long-word candidate has a stable id");
    }
    const auto incrementalCandidates = CandidateAssembler::Assemble(extended, {}, 24, 16, 48);
    const auto coldCandidates = CandidateAssembler::Assemble(coldExtended, {}, 24, 16, 48);
    Expect(TextList(incrementalCandidates) == TextList(coldCandidates),
           "incremental extension matches fresh decode");
    Expect(incremental.stats().incremental_extends == 1,
           "extension path used incremental decoding");
    Expect(incremental.stats().full_rebuilds == 1,
           "short extension reuses the decoder history instead of rebuilding");
}
void TestBackspaceRestoresPreviousView() {
    const Dictionary dict = MakeDictionary();
    IncrementalDecoder decoder;
    const auto prefix = Decode(decoder, dict, "shangwutouying");
    const auto prefixCandidates = CandidateAssembler::Assemble(prefix, {}, 24, 16, 48);
    (void)Decode(decoder, dict, "shangwutouyingji");
    const auto restored = Decode(decoder, dict, "shangwutouying");
    const auto restoredCandidates = CandidateAssembler::Assemble(restored, {}, 24, 16, 48);
    Expect(TextList(restoredCandidates) == TextList(prefixCandidates),
           "Backspace restore matches cached prefix candidates");
    Expect(decoder.stats().history_restores >= 1,
           "Backspace used history restore path");
}
void TestVersionChangeInvalidatesFrontier() {
    const Dictionary dict = MakeDictionary();
    IncrementalDecoder decoder;
    (void)Decode(decoder, dict, "shangwutouying", 1);
    const auto before = decoder.stats();
    (void)Decode(decoder, dict, "shangwutouyingji", 2);
    Expect(decoder.stats().full_rebuilds > before.full_rebuilds,
           "version change forces a full rebuild");
}

std::vector<std::string> DecodeFullBaseline(const Dictionary& dict,
                                            const std::string& key) {
    const SyllableGraph graph = SyllableGraph::Build(key, key.size(), {}, true);
    LatticeResult lattice = LatticeDecoder::Decode(
        graph, 24, 64,
        [&dict](const std::string& lookup) { return Lookup(dict, lookup); });
    return TextList(CandidateAssembler::Assemble(std::move(lattice), {}, 24, 16, 48));
}

void TestColdDecodeMatchesLegacyLattice() {
    Dictionary dict = MakeDictionary();
    Add(dict, "ni", "你", 1000000);
    Add(dict, "jin", "进", 6000);
    Add(dict, "tian", "天", 10000);
    Add(dict, "nijin", "你进", 10000);
    Add(dict, "nijintian", "你今天", 10000);
    Add(dict, "xi", "西", 5000);
    Add(dict, "an", "安", 5000);
    Add(dict, "xian", "先", 10000);
    Add(dict, "xian", "西安", 2000);

    IncrementalDecoderOptions options;
    options.beam_width = 16;
    IncrementalDecoder decoder(options);
    for (const std::string& key : {
             std::string("xian"),
             std::string("nijintian"),
             std::string("shangwutouying"),
             std::string("shangwutouyingji")}) {
        const auto actual = CandidateAssembler::Assemble(
            Decode(decoder, dict, key), {}, 24, 16, 48);
        const auto expected = DecodeFullBaseline(dict, key);
        const auto actualText = TextList(actual);
        if (actualText != expected) {
            std::fprintf(stderr, "DIFF key=%s\n  actual:", key.c_str());
            for (const auto& text : actualText) std::fprintf(stderr, " %s", text.c_str());
            std::fprintf(stderr, "\n  legacy:");
            for (const auto& text : expected) std::fprintf(stderr, " %s", text.c_str());
            std::fprintf(stderr, "\n");
        }
        Expect(actualText == expected,
               "cold incremental decode order matches legacy lattice");
    }
}


void TestIncrementalExtensionReusesLexiconQueries() {
    const Dictionary dict = MakeDictionary();
    IncrementalDecoder decoder;
    (void)decoder.decode(
        "shangwutouying", 14, {}, true, 1,
        [&dict](const std::string& lookup) { return Lookup(dict, lookup); });
    const auto hitsBefore = decoder.stats().lexicon_cache_hits;
    (void)decoder.decode(
        "shangwutouyingji", 16, {}, true, 1,
        [&dict](const std::string& lookup) { return Lookup(dict, lookup); });
    Expect(decoder.stats().lexicon_cache_hits > hitsBefore,
           "incremental extension reuses cached lexicon lookups");
}


void TestLongInputKeepsIncrementalPath() {
    Dictionary dict;
    Add(dict, "ni", "你", 100000);
    IncrementalDecoder decoder;
    std::string key;
    std::uint64_t rootReplaysAfterWarmup = 0;
    for (int i = 0; i < 100; ++i) {
        key += "ni";
        (void)decoder.decode(
            key, key.size(), {}, true, 1,
            [&dict](const std::string& lookup) { return Lookup(dict, lookup); });
        if (i == 50) rootReplaysAfterWarmup = decoder.stats().root_replays;
    }
    Expect(decoder.stats().full_rebuilds == 1,
           "200-char input performs only the initial full rebuild");
    Expect(decoder.stats().incremental_extends >= 90,
           "200-char input stays on the incremental extension path");
    if (decoder.stats().root_replays != rootReplaysAfterWarmup) {
        std::fprintf(stderr,
                     "  root replay warmup=%llu final=%llu rebuilds=%llu\n",
                     static_cast<unsigned long long>(rootReplaysAfterWarmup),
                     static_cast<unsigned long long>(decoder.stats().root_replays),
                     static_cast<unsigned long long>(decoder.stats().full_rebuilds));
    }
    Expect(decoder.stats().root_replays == rootReplaysAfterWarmup,
           "long input stops replaying from the root after the replay window");
}


void TestLongWordVariantsAcrossReplayWindow() {
    const Dictionary dict = MakeDictionary();
    IncrementalDecoder decoder;
    (void)Decode(decoder, dict, "shangwutouying");

    auto projector = Decode(decoder, dict, "shangwutouyingyi");
    Expect(Contains(projector.full_sentence, "商务投影仪", CandidateType::FullSentence),
           "incremental extension recalls 商务投影仪");

    (void)Decode(decoder, dict, "shangwutouying");
    auto equipment = Decode(decoder, dict, "shangwutouyingshebei");
    Expect(Contains(equipment.full_sentence, "商务投影设备", CandidateType::FullSentence),
           "incremental extension recalls 商务投影设备");
}


void TestExplicitBoundaryConstrainsLongWordEdges() {
    Dictionary dict;
    Add(dict, "xian", "先", 10000);
    Add(dict, "xian", "西安", 2000);
    Add(dict, "xi", "西", 5000);
    Add(dict, "an", "安", 5000);
    IncrementalDecoder decoder;
    const auto result = decoder.decode(
        "xian", 4, {2}, true, 1,
        [&dict](const std::string& lookup) { return Lookup(dict, lookup); });
    Expect(Contains(result.full_sentence, "西安", CandidateType::FullSentence),
           "explicit boundary keeps xi+an path");
    Expect(!Contains(result.full_sentence, "先", CandidateType::FullSentence),
           "explicit boundary rejects xian single-syllable edge");
}


void TestConfiguredBeamWidthsKeepLongWord() {
    const Dictionary dict = MakeDictionary();
    for (std::size_t width : {5u, 10u, 20u, 24u}) {
        IncrementalDecoderOptions options;
        options.beam_width = width;
        IncrementalDecoder decoder(options);
        (void)Decode(decoder, dict, "shangwutouying");
        const auto extended = Decode(decoder, dict, "shangwutouyingji");
        Expect(Contains(extended.full_sentence, "商务投影机",
                        CandidateType::FullSentence),
               "configured beam width keeps the long word");
    }
}

void TestIncompleteTailKeepsExactWordPrefix() {
    Dictionary dict;
    Add(dict, "yin", "因", 900000);
    Add(dict, "yong", "用", 800000);
    Add(dict, "de", "的", 1000000);
    Add(dict, "da", "大", 700000);
    Add(dict, "yinyong", "引用", 500000);
    Add(dict, "yinyongde", "引用的", 100000);
    Add(dict, "daima", "代码", 400000);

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
        const auto lattice = Decode(decoder, dict, key);
        const auto candidates = CandidateAssembler::Assemble(
            lattice, {}, 24, 16, 48);
        IncrementalDecoder coldDecoder;
        const auto coldCandidates = CandidateAssembler::Assemble(
            Decode(coldDecoder, dict, key), {}, 24, 16, 48);
        Expect(TextList(candidates) == TextList(coldCandidates),
               "incremental incomplete-tail result matches cold decode");
        Expect(!candidates.empty(), "incomplete-tail sequence has candidates");
        if (!candidates.empty()) {
            if (candidates.front().text.rfind("引用", 0) != 0) {
                std::fprintf(stderr, "  key=%s first=%s tokens=%d\n",
                             key.c_str(), candidates.front().text.c_str(),
                             candidates.front().score.token_count);
                for (const auto& prefix : lattice.prefixes) {
                    std::fprintf(stderr, "    prefix=%s end=%zu tokens=%d score=%.2f\n",
                                 prefix.text.c_str(),
                                 prefix.consumed_syllable.end,
                                 prefix.score.token_count,
                                 prefix.score.total_score);
                }
            }
            Expect(candidates.front().text.rfind("引用", 0) == 0,
                   "incomplete-tail sequence keeps the exact-word prefix");
            Expect(candidates.front().text.rfind("因用", 0) != 0,
                   "incomplete-tail sequence rejects character concatenation");
        }
        if (key == "yinyongde") yinyongdeCandidates = TextList(candidates);
    }

    const auto restored = CandidateAssembler::Assemble(
        Decode(decoder, dict, "yinyongde"), {}, 24, 16, 48);
    Expect(TextList(restored) == yinyongdeCandidates,
           "backspace restore keeps the exact-word candidate order");
}

void TestAmbiguousTailKeepsDeeperWordPath() {
    Dictionary dict;
    Add(dict, "wo", "我", 1000000);
    Add(dict, "wei", "为", 800000);
    Add(dict, "le", "了", 900000);
    Add(dict, "weile", "为了", 50000);

    IncrementalDecoder decoder;
    for (const std::string& key : {
             std::string("wowei"),
             std::string("woweil"),
             std::string("woweile"),
             std::string("woweilen")}) {
        const auto candidates = CandidateAssembler::Assemble(
            Decode(decoder, dict, key), {}, 24, 16, 48);
        Expect(!candidates.empty(), "ambiguous tail keeps candidates");
        if (key == "woweilen") {
            Expect(!candidates.empty() &&
                   StartsWith(candidates.front().text, "我为了"),
                   "ambiguous len path retains the deeper 我为了 prefix");
        }
    }
}

void TestComposedCompletionLeadsShortPrefix() {
    Dictionary dict;
    Add(dict, "wo", "我", 1000000);
    Add(dict, "wei", "为", 800000);
    Add(dict, "le", "了", 900000);
    Add(dict, "weile", "为了", 50000);

    IncrementalDecoder decoder;
    const std::string key = "woweil";
    LatticeResult lattice = Decode(decoder, dict, key);
    lattice.full_sentence.push_back(
        CandidateAssembler::MakeComposedCompletion(
            "我为来", 0, key.size(), 4));
    const auto candidates = CandidateAssembler::Assemble(
        std::move(lattice), {}, 24, 16, 48);
    Expect(!candidates.empty() && candidates.front().text == "我为来",
           "tail completion ranks ahead of the shorter stable prefix");
}

} // namespace
int main() {
    TestLongWordIsRecalledAcrossIncrementalBoundary();
    TestBackspaceRestoresPreviousView();
    TestVersionChangeInvalidatesFrontier();
    TestColdDecodeMatchesLegacyLattice();
    TestIncrementalExtensionReusesLexiconQueries();
    TestLongInputKeepsIncrementalPath();
    TestLongWordVariantsAcrossReplayWindow();
    TestExplicitBoundaryConstrainsLongWordEdges();
    TestConfiguredBeamWidthsKeepLongWord();
    TestIncompleteTailKeepsExactWordPrefix();
    TestAmbiguousTailKeepsDeeperWordPath();
    TestComposedCompletionLeadsShortPrefix();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d incremental decoder test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All incremental decoder tests passed\n");
    return 0;
}
