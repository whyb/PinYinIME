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


void TestUnalignedFullSentenceKeepsCompleteRawSpan() {
    Dictionary dict;
    Add(dict, "le", "了", 1000000);
    Add(dict, "le", "乐", 1000);
    Add(dict, "ni", "你", 1000000);
    Add(dict, "hao", "好", 1000000);

    IncrementalDecoder decoder;
    const auto full = decoder.decode(
        "le", 2, {}, false, 1,
        [&dict](const std::string& lookup) { return Lookup(dict, lookup); });
    const CandidateMeta* liao = Find(full.full_sentence, "了", CandidateType::FullSentence);
    Expect(liao != nullptr, "unaligned decode keeps full-sentence candidate");
    if (liao) {
        Expect(liao->consumed_raw.valid,
               "full-sentence candidate keeps a valid raw span");
        Expect(liao->consumed_raw.begin == 0 && liao->consumed_raw.end == 2,
               "full-sentence candidate consumes the entire raw scheme code");
    }

    const auto multi = decoder.decode(
        "nihao", 3, {}, false, 1,
        [&dict](const std::string& lookup) { return Lookup(dict, lookup); });
    const CandidateMeta* nihao = Find(multi.full_sentence, "你好", CandidateType::FullSentence);
    Expect(nihao != nullptr, "unaligned multi-syllable decode keeps full sentence");
    if (nihao) {
        Expect(nihao->consumed_raw.valid && nihao->consumed_raw.end == 3,
               "multi-syllable full candidate consumes the raw scheme code");
    }
    for (const CandidateMeta& prefix : multi.prefixes) {
        Expect(!prefix.consumed_raw.valid,
               "unaligned prefix candidates keep invalid raw spans");
    }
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
    TestUnalignedFullSentenceKeepsCompleteRawSpan();
    TestConfiguredBeamWidthsKeepLongWord();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d incremental decoder test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All incremental decoder tests passed\n");
    return 0;
}
