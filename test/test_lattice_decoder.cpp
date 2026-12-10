// test/test_lattice_decoder.cpp — Syllable graph and prefix candidate tests
#include "../dll/candidate_assembler.h"
#include "../dll/lattice_decoder.h"
#include "../dll/syllable_graph.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

int g_failures = 0;

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

const CandidateMeta* Find(
    const std::vector<CandidateMeta>& candidates,
    const std::string& text,
    CandidateType type,
    std::size_t raw_end,
    std::size_t syllable_end) {
    for (const auto& candidate : candidates) {
        if (candidate.text == text &&
            candidate.type == type &&
            candidate.consumed_raw.end == raw_end &&
            candidate.consumed_syllable.end == syllable_end) {
            return &candidate;
        }
    }
    return nullptr;
}

std::vector<LexiconEntry> Lookup(
    const std::unordered_map<std::string, std::vector<LexiconEntry>>& dictionary,
    const std::string& key) {
    auto it = dictionary.find(key);
    return it == dictionary.end() ? std::vector<LexiconEntry>{} : it->second;
}

void Add(
    std::unordered_map<std::string, std::vector<LexiconEntry>>& dictionary,
    const std::string& key,
    const std::string& word,
    int frequency,
    int user_frequency = 0) {
    dictionary[key].push_back({word, frequency, user_frequency});
}

void TestNijintianPrefixes() {
    std::unordered_map<std::string, std::vector<LexiconEntry>> dictionary;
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

    SyllableGraph graph = SyllableGraph::Build("nijintian", 9, {}, true);
    Expect(!graph.empty(), "nijintian syllable graph is non-empty");
    LatticeResult lattice = LatticeDecoder::Decode(
        graph,
        24,
        4,
        [&](const std::string& key) { return Lookup(dictionary, key); });
    std::vector<CandidateMeta> candidates = CandidateAssembler::Assemble(
        std::move(lattice), {}, 24, 12, 48);

    const CandidateMeta* full = Find(
        candidates, "你今天", CandidateType::FullSentence, 9, 3);
    const CandidateMeta* ni = Find(
        candidates, "你", CandidateType::Prefix, 2, 1);
    const CandidateMeta* nijin = Find(
        candidates, "你进", CandidateType::Prefix, 5, 2);
    const CandidateMeta* nijin2 = Find(
        candidates, "你今", CandidateType::Prefix, 5, 2);
    const CandidateMeta* nijin3 = Find(
        candidates, "你近", CandidateType::Prefix, 5, 2);

    Expect(full != nullptr, "full sentence 你今天 is present");
    Expect(ni != nullptr, "prefix 你 is present with ni span");
    Expect(nijin != nullptr, "prefix 你进 is present with nijin span");
    Expect(nijin2 != nullptr, "prefix 你今 is present with nijin span");
    Expect(nijin3 != nullptr, "prefix 你近 is present with nijin span");
    if (full) {
        Expect(full->consumed_raw.begin == 0, "full raw span begins at 0");
        Expect(full->consumed_syllable.begin == 0, "full syllable span begins at 0");
        Expect(full->stable_id != 0, "full candidate has stable id");
        Expect(full->score.token_count == 1, "exact full word has one token");
    }
    if (ni) {
        Expect(ni->score.system_frequency == 1000000,
               "prefix score keeps system frequency detail");
    }
}

void TestXianPathsArePreserved() {
    std::unordered_map<std::string, std::vector<LexiconEntry>> dictionary;
    Add(dictionary, "xian", "先", 10000);
    Add(dictionary, "xian", "现", 9000);
    Add(dictionary, "xian", "线", 8000);
    Add(dictionary, "xian", "西安", 2000);
    Add(dictionary, "xi", "西", 5000);
    Add(dictionary, "an", "安", 5000);

    SyllableGraph graph = SyllableGraph::Build("xian", 4, {}, true);
    Expect(graph.paths().size() >= 2, "xian retains xian and xi+an paths");
    bool saw_single = false;
    bool saw_split = false;
    for (const auto& path : graph.paths()) {
        if (path.syllables.size() == 1 && path.syllables[0].text == "xian") {
            saw_single = true;
        }
        if (path.syllables.size() == 2 &&
            path.syllables[0].text == "xi" &&
            path.syllables[1].text == "an") {
            saw_split = true;
        }
    }
    Expect(saw_single, "xian single-syllable path exists");
    Expect(saw_split, "xi+an split path exists");

    LatticeResult lattice = LatticeDecoder::Decode(
        graph,
        24,
        4,
        [&](const std::string& key) { return Lookup(dictionary, key); });
    std::vector<CandidateMeta> candidates = CandidateAssembler::Assemble(
        std::move(lattice), {}, 24, 12, 48);

    Expect(Find(candidates, "先", CandidateType::FullSentence, 4, 1) != nullptr,
           "先 uses xian single-syllable span");
    Expect(Find(candidates, "现", CandidateType::FullSentence, 4, 1) != nullptr,
           "现 is retained");
    Expect(Find(candidates, "线", CandidateType::FullSentence, 4, 1) != nullptr,
           "线 is retained");
    Expect(Find(candidates, "西安", CandidateType::FullSentence, 4, 2) != nullptr,
           "西安 uses xi+an two-syllable span");
}

void TestExplicitBoundaryConstrainsGraph() {
    const SyllableGraph unrestricted = SyllableGraph::Build("xian", 4, {}, true);
    const SyllableGraph constrained = SyllableGraph::Build("xian", 4, {2}, true);
    Expect(!unrestricted.paths().empty(), "unrestricted xian graph exists");
    Expect(!constrained.paths().empty(), "constrained xi'an graph exists");
    for (const auto& path : constrained.paths()) {
        Expect(path.syllables.size() == 2, "explicit boundary rejects xian single path");
        Expect(path.syllables[0].text == "xi", "explicit boundary starts with xi");
        Expect(path.syllables[1].text == "an", "explicit boundary ends with an");
    }
}

void TestPredictiveCompletionSurvivesFullQuota() {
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

} // namespace

int main() {
    TestNijintianPrefixes();
    TestXianPathsArePreserved();
    TestExplicitBoundaryConstrainsGraph();
    TestPredictiveCompletionSurvivesFullQuota();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d lattice decoder test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All lattice decoder tests passed\n");
    return 0;
}

