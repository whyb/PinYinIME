// test/test_partial_commit.cpp — CommitPlan, InputSession context, ContextModel
#include "../dll/composition_controller.h"
#include "../dll/context_model.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

void ExpectEqual(
    const std::string& actual,
    const std::string& expected,
    const char* message) {
    if (actual != expected) {
        std::fprintf(stderr, "FAIL: %s (expected=\"%s\", got=\"%s\")\n",
                     message, expected.c_str(), actual.c_str());
        ++g_failures;
    }
}

CandidateMeta MakeCandidate(
    const char* text,
    CandidateType type,
    std::size_t raw_begin,
    std::size_t raw_end,
    std::size_t syllable_end,
    double score) {
    CandidateMeta candidate;
    candidate.text = text;
    candidate.type = type;
    candidate.consumed_raw = {raw_begin, raw_end, true};
    candidate.consumed_syllable = {0, syllable_end, true};
    candidate.score.path_score = score;
    candidate.score.total_score = score;
    candidate.score.token_count = type == CandidateType::FullSentence ? 2 : 1;
    candidate.stable_id = MakeStableCandidateId(
        candidate.type,
        candidate.text,
        candidate.consumed_raw,
        candidate.consumed_syllable);
    return candidate;
}

void TestPartialCommitPlan() {
    InputSession session;
    session.replaceRawInputForTest("nijintian", 9);

    const CandidateMeta selected = MakeCandidate(
        "你进", CandidateType::Prefix, 0, 5, 2, 20.0);
    const std::vector<CandidateMeta> candidates = {
        selected,
        MakeCandidate("你今天", CandidateType::FullSentence, 0, 9, 3, 18.0),
        MakeCandidate("你进天", CandidateType::FullSentence, 0, 9, 3, 19.0),
        MakeCandidate("你近", CandidateType::Prefix, 0, 5, 2, 17.0),
    };

    const auto plan = CompositionController::Prepare(
        session, "nijintian", selected, candidates);
    Expect(plan.has_value(), "partial plan is prepared");
    if (!plan) return;
    Expect(plan->partial, "candidate is treated as partial");
    ExpectEqual(plan->confirmed_text, "你进", "confirmed text");
    ExpectEqual(plan->remaining_raw, "tian", "remaining raw");
    ExpectEqual(plan->remaining_display, "tian", "remaining display");
    ExpectEqual(plan->learning_key, "nijin", "learning key comes from consumed raw span");
    Expect(plan->continuation_hints.count("天") == 1,
           "continuation hint for 天 is present");
    Expect(plan->continuation_hints.count("你进天") == 0,
           "continuation hint stores suffix, not complete candidate");

    const std::uint64_t commitGeneration = session.commitGeneration();
    Expect(CompositionController::Apply(session, *plan), "partial plan applies");
    ExpectEqual(session.rawInput(), "tian", "InputSession retains pending suffix");
    ExpectEqual(session.displayText(), "tian", "pending display rebuilds");
    ExpectEqual(session.contextState().confirmed_text, "你进", "context stores confirmed text");
    Expect(session.contextState().confirmed_segments.size() == 1,
           "one confirmed segment is stored");
    Expect(session.commitGeneration() == commitGeneration + 1,
           "commit generation advances");

    Expect(session.backspace(), "backspace after partial commit");
    ExpectEqual(session.rawInput(), "tia", "backspace edits remaining input only");
    Expect(session.commitGeneration() == commitGeneration + 1,
           "editing pending suffix does not advance commit generation");
    ExpectEqual(session.contextState().confirmed_text, "你进",
                "backspace preserves confirmed context");

    session.clearPending();
    Expect(session.contextState().continuation_hints.empty(),
           "pending clear removes stale continuation hints");
    Expect(session.contextState().continuation_raw_key.empty(),
           "pending clear removes stale continuation key");
}

void TestFullPlan() {
    InputSession session;
    session.replaceRawInputForTest("nijintian", 9);
    const CandidateMeta selected = MakeCandidate(
        "你今天", CandidateType::FullSentence, 0, 9, 3, 25.0);
    const auto plan = CompositionController::Prepare(
        session, "nijintian", selected, {selected});
    Expect(plan.has_value(), "full plan is prepared");
    if (!plan) return;
    Expect(!plan->partial, "full candidate is not partial");
    ExpectEqual(plan->learning_key, "nijintian", "full candidate learns full key");
    Expect(CompositionController::Apply(session, *plan), "full plan applies");
    Expect(!session.hasInput(), "full commit clears pending input");
}

void TestContextModelRanking() {
    CandidateMeta sweet = MakeCandidate(
        "甜", CandidateType::FullSentence, 0, 4, 1, 10.0);
    CandidateMeta sky = MakeCandidate(
        "天", CandidateType::FullSentence, 0, 4, 1, 10.0);
    std::vector<CandidateMeta> candidates = {sweet, sky};

    ContextState context;
    context.confirmed_text = "你进";
    context.continuation_raw_key = "tian";
    context.continuation_hints["天"] = 3.0;
    ContextModel::Apply(candidates, context, "tian");
    Expect(candidates[1].score.context_score > candidates[0].score.context_score,
           "天 receives stronger context score than 甜");
    Expect(candidates[1].score.total_score > candidates[0].score.total_score,
           "天 outranks equal-frequency 甜 with continuation context");

    const double before = candidates[1].score.total_score;
    ContextModel::Apply(candidates, context, "tian");
    Expect(candidates[1].score.total_score == before,
           "ContextModel application is idempotent");

    std::vector<CandidateMeta> incompatible = {
        MakeCandidate("天", CandidateType::FullSentence, 0, 4, 1, 10.0),
        MakeCandidate("甜", CandidateType::FullSentence, 0, 4, 1, 10.0),
    };
    ContextModel::Apply(incompatible, context, "hang");
    Expect(incompatible[0].score.context_score == 0.0 &&
               incompatible[1].score.context_score == 0.0,
           "context hints are ignored after pending pinyin changes incompatibly");
}

} // namespace

int main() {
    TestPartialCommitPlan();
    TestFullPlan();
    TestContextModelRanking();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d partial commit test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All partial commit tests passed\n");
    return 0;
}

