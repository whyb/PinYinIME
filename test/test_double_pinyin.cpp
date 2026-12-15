#include "../shared/double_pinyin.h"
#include "../dll/pinyin_engine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

int g_failures = 0;

void Expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

void ExpectEqual(const std::string& actual, const std::string& expected, const std::string& message) {
    if (actual != expected) {
        std::cerr << "FAIL: " << message << " (expected '" << expected
                  << "', got '" << actual << "')\n";
        ++g_failures;
    }
}

void ExpectScheme(
    DoublePinyinScheme scheme,
    const std::string& raw,
    const std::string& expected,
    const std::string& message) {
    ExpectEqual(DoublePinyin::DecodeBest(raw, scheme), expected, message);
}

void ExpectStrictScheme(
    DoublePinyinScheme scheme,
    const std::string& raw,
    const std::string& expected,
    const std::string& message) {
    std::string decoded;
    Expect(DoublePinyin::TryDecodeBest(raw, scheme, decoded), message + " succeeds");
    ExpectEqual(decoded, expected, message);
}

void ExpectStrictRejected(
    DoublePinyinScheme scheme,
    const std::string& raw,
    const std::string& message) {
    std::string decoded = "not-cleared";
    Expect(!DoublePinyin::TryDecodeBest(raw, scheme, decoded), message + " is rejected");
    Expect(decoded.empty(), message + " clears output");
}

void TestSchemeMetadata() {
    const char* expectedIds[] = {
        "double_pinyin",
        "double_pinyin_flypy",
        "double_pinyin_mspy",
        "double_pinyin_sogou",
        "double_pinyin_abc",
        "double_pinyin_jiajia",
        "double_pinyin_ziguang",
    };
    const bool expectedSemicolon[] = {false, false, true, true, false, false, true};

    Expect(kDoublePinyinSchemeCount == 7, "scheme count must be 7");
    Expect(static_cast<size_t>(DoublePinyinScheme::Count) == 7, "scheme enum Count must be 7");
    for (size_t i = 0; i < kDoublePinyinSchemeCount; ++i) {
        const auto scheme = static_cast<DoublePinyinScheme>(i);
        ExpectEqual(kDoublePinyinSchemes[i].id, expectedIds[i], "scheme id order");
        ExpectEqual(
            doublePinyinSchemeToConfig(scheme),
            expectedIds[i],
            "scheme config round-trip");
        Expect(
            doublePinyinSchemeFromConfig(expectedIds[i]) == scheme,
            "scheme config parser order");
        Expect(
            doublePinyinSchemeDisplayName(scheme) != nullptr &&
                doublePinyinSchemeDisplayName(scheme)[0] != L'\0',
            "scheme display name must not be empty");
        Expect(
            DoublePinyin::UsesSemicolon(scheme) == expectedSemicolon[i],
            "scheme semicolon flag");
    }

    Expect(inputModeFromConfig("full_pinyin") == InputMode::FullPinyin, "full input mode parse");
    Expect(inputModeFromConfig("double_pinyin") == InputMode::DoublePinyin, "double input mode parse");
    ExpectEqual(inputModeToConfig(InputMode::FullPinyin), "full_pinyin", "full input mode config");
    ExpectEqual(inputModeToConfig(InputMode::DoublePinyin), "double_pinyin", "double input mode config");
    Expect(
        doublePinyinSchemeFromConfig("not-a-scheme") == DoublePinyinScheme::Natural,
        "invalid scheme falls back to natural");
}

void TestMappingCounts() {
    const size_t expectedCounts[] = {417, 417, 429, 423, 407, 423, 411};
    for (size_t i = 0; i < kDoublePinyinSchemeCount; ++i) {
        const auto& table = double_pinyin_generated::kSchemeTables[i];
        Expect(table.count == expectedCounts[i], "generated mapping count");
        for (size_t j = 1; j < table.count; ++j) {
            Expect(
                std::string(table.entries[j - 1].code) <= std::string(table.entries[j].code),
                "generated entries must be sorted by code");
        }
    }
}

void TestAllSyllableRoundTrips() {
    std::unordered_set<std::string> syllables;
    for (size_t i = 0; i < kDoublePinyinSchemeCount; ++i) {
        const auto scheme = static_cast<DoublePinyinScheme>(i);
        const auto& table = double_pinyin_generated::kSchemeTables[i];
        for (size_t j = 0; j < table.count; ++j) {
            const std::string code = table.entries[j].code;
            const std::string syllable = table.entries[j].syllable;
            syllables.insert(syllable);
            ExpectEqual(
                DoublePinyin::DecodeBest(code, scheme),
                syllable,
                std::string(kDoublePinyinSchemes[i].id) + " mapping " + code + " -> " + syllable);
            std::string strictDecoded;
            Expect(
                DoublePinyin::TryDecodeBest(code, scheme, strictDecoded),
                std::string(kDoublePinyinSchemes[i].id) + " strict mapping " + code + " succeeds");
            ExpectEqual(
                strictDecoded,
                syllable,
                std::string(kDoublePinyinSchemes[i].id) + " strict mapping " + code + " -> " + syllable);
        }
    }
    Expect(syllables.size() == 407, "all generated tables must cover 407 distinct syllables");
}

void TestSampleDecoding() {
    ExpectScheme(DoublePinyinScheme::Natural, "nihk", "nihao", "natural nihk");
    ExpectScheme(DoublePinyinScheme::Flypy, "nihc", "nihao", "flypy nihc");
    ExpectScheme(DoublePinyinScheme::Mspy, "nihk", "nihao", "mspy nihk");
    ExpectScheme(DoublePinyinScheme::Sogou, "nihk", "nihao", "sogou nihk");
    ExpectScheme(DoublePinyinScheme::Abc, "nihk", "nihao", "abc nihk");
    ExpectScheme(DoublePinyinScheme::Jiajia, "nihd", "nihao", "jiajia nihd");
    ExpectScheme(DoublePinyinScheme::Ziguang, "nihq", "nihao", "ziguang nihq");
}

void TestSemicolon() {
    ExpectScheme(DoublePinyinScheme::Mspy, "y;", "ying", "mspy y;");
    ExpectScheme(DoublePinyinScheme::Sogou, "y;", "ying", "sogou y;");
    ExpectScheme(DoublePinyinScheme::Ziguang, "y;", "ying", "ziguang y;");
    ExpectScheme(DoublePinyinScheme::Mspy, "b;", "bing", "mspy b;");

    Expect(DoublePinyin::CanContinueWithSemicolon("b", DoublePinyinScheme::Mspy), "mspy b can continue");
    Expect(DoublePinyin::CanContinueWithSemicolon("ni'b", DoublePinyinScheme::Mspy), "mspy ni'b can continue");
    Expect(DoublePinyin::CanContinueWithSemicolon("n", DoublePinyinScheme::Sogou), "sogou n can continue");
    Expect(DoublePinyin::CanContinueWithSemicolon("y", DoublePinyinScheme::Ziguang), "ziguang y can continue");
    Expect(!DoublePinyin::CanContinueWithSemicolon("h", DoublePinyinScheme::Mspy), "invalid h; continuation");
    Expect(!DoublePinyin::CanContinueWithSemicolon("b;", DoublePinyinScheme::Mspy), "completed b;");
    Expect(!DoublePinyin::CanContinueWithSemicolon("ni", DoublePinyinScheme::Mspy), "complete ni");
    Expect(!DoublePinyin::CanContinueWithSemicolon("b", DoublePinyinScheme::Natural), "natural has no semicolon code");
}

void TestZeroInitialAndAliases() {
    ExpectScheme(DoublePinyinScheme::Natural, "aa", "a", "natural zero initial a");
    ExpectScheme(DoublePinyinScheme::Flypy, "aa", "a", "flypy zero initial a");
    ExpectScheme(DoublePinyinScheme::Mspy, "oa", "a", "mspy zero initial a");
    ExpectScheme(DoublePinyinScheme::Sogou, "oa", "a", "sogou zero initial a");
    ExpectScheme(DoublePinyinScheme::Abc, "oa", "a", "abc zero initial a");
    ExpectScheme(DoublePinyinScheme::Jiajia, "oa", "a", "jiajia zero initial a");
    ExpectScheme(DoublePinyinScheme::Ziguang, "oa", "a", "ziguang zero initial a");
    ExpectScheme(DoublePinyinScheme::Mspy, "o", "o", "mspy one-key o");

    ExpectScheme(DoublePinyinScheme::Mspy, "jt", "jue", "mspy jue alias jt");
    ExpectScheme(DoublePinyinScheme::Mspy, "jv", "jue", "mspy jue alias jv");
    const auto variants = DoublePinyin::DecodeVariants("jv", DoublePinyinScheme::Mspy, 4);
    Expect(
        std::find(variants.begin(), variants.end(), "jue") != variants.end(),
        "DecodeVariants includes jue alias");
    const auto limited = DoublePinyin::DecodeVariants("jv", DoublePinyinScheme::Mspy, 1);
    Expect(limited.size() <= 1, "DecodeVariants respects maxResults");
}

void TestApostropheAndIncompleteInput() {
    ExpectEqual(DoublePinyin::NormalizeFullPinyin("Ni'HK"), "nihk", "normalize full pinyin");
    ExpectScheme(DoublePinyinScheme::Natural, "ni'hk", "nihao", "natural apostrophe boundary");
    ExpectScheme(DoublePinyinScheme::Flypy, "NI'HC", "nihao", "flypy uppercase apostrophe boundary");

    ExpectScheme(DoublePinyinScheme::Natural, "n", "n", "single initial remains a prefix");
    ExpectScheme(DoublePinyinScheme::Natural, "nih", "nih", "incomplete tail remains a prefix");
    ExpectScheme(DoublePinyinScheme::Natural, "v", "zh", "incomplete zh initial expands to full prefix");

    const auto variants = DoublePinyin::DecodeVariants("nihk", DoublePinyinScheme::Natural, 2);
    Expect(!variants.empty(), "DecodeVariants returns a result");
    ExpectEqual(variants.front(), "nihao", "DecodeVariants best result first");
    Expect(
        std::unordered_set<std::string>(variants.begin(), variants.end()).size() == variants.size(),
        "DecodeVariants deduplicates results");
}

void TestStrictDecoding() {
    ExpectStrictScheme(DoublePinyinScheme::Natural, "nihk", "nihao", "strict natural nihk");
    ExpectStrictScheme(DoublePinyinScheme::Flypy, "nihc", "nihao", "strict flypy nihc");
    ExpectStrictScheme(DoublePinyinScheme::Mspy, "jv", "jue", "strict mspy alias jv");
    ExpectStrictScheme(DoublePinyinScheme::Mspy, "y;", "ying", "strict mspy y;");
    ExpectStrictScheme(DoublePinyinScheme::Natural, "n", "n", "strict incomplete initial");
    ExpectStrictScheme(DoublePinyinScheme::Natural, "nih", "nih", "strict incomplete tail");
    ExpectStrictScheme(
        DoublePinyinScheme::Natural,
        "ni'hk",
        "nihao",
        "strict apostrophe boundary");

    // DecodeBest historically falls back to the raw spelling for this
    // invalid Natural code. The strict entry point must reject it instead.
    ExpectEqual(
        DoublePinyin::DecodeBest("ax", DoublePinyinScheme::Natural),
        "ax",
        "legacy decoder still demonstrates raw fallback");
    ExpectStrictRejected(
        DoublePinyinScheme::Natural,
        "ax",
        "strict natural invalid code sequence");
    ExpectStrictRejected(
        DoublePinyinScheme::Natural,
        std::string(),
        "strict empty input");
}

void TestDisplayBufferMatchesInputMode() {
    PinyinSettings settings;
    settings.inputMode = InputMode::DoublePinyin;
    settings.doublePinyinScheme = DoublePinyinScheme::Natural;

    PinyinEngine engine;
    engine.setSettings(&settings);
    engine.m_userDict["nihao"] = {{"你好", 100}};
    engine.m_userDict["nihk"] = {{"原始", 100}};

    for (char c : std::string("nihk")) {
        engine.addChar(c);
    }

    ExpectEqual(
        engine.displayBuffer(),
        "nihk",
        "double-pinyin composition displays raw scheme input");
    ExpectEqual(
        engine.m_lookupKey,
        "nihao",
        "double-pinyin composition decodes to canonical full pinyin");

    const auto page = engine.getPageCandidates();
    const bool hasFullKeyCandidate = std::any_of(
        page.begin(), page.end(),
        [](const auto& candidate) { return candidate.text == "你好"; });
    const bool hasRawKeyCandidate = std::any_of(
        page.begin(), page.end(),
        [](const auto& candidate) { return candidate.text == "原始"; });
    Expect(hasFullKeyCandidate, "double-pinyin lookup uses canonical full-pinyin key");
    Expect(!hasRawKeyCandidate, "double-pinyin lookup does not use raw scheme key");

    settings.inputMode = InputMode::FullPinyin;
    engine.setSettings(&settings);
    engine.session().replaceRawInputForTest("nihao", 5);
    engine.m_lookupKey = "nihao";
    ExpectEqual(
        engine.displayBuffer(),
        "ni'hao",
        "full-pinyin composition displays automatic syllable projection");

    engine.clear();
    settings.inputMode = InputMode::DoublePinyin;
    engine.setSettings(&settings);
    engine.session().replaceRawInputForTest("nihc", 4);
    ExpectEqual(
        engine.displayBuffer(),
        "nihc",
        "incomplete composition falls back to raw buffer");

    settings.inputMode = InputMode::FullPinyin;
    engine.setSettings(&settings);
    engine.session().replaceRawInputForTest("nihk", 4);
    engine.updateCandidates();
    ExpectEqual(engine.m_lookupKey, "nihk", "full mode refreshes canonical key");

    settings.inputMode = InputMode::DoublePinyin;
    engine.setSettings(&settings);
    ExpectEqual(
        engine.m_lookupKey,
        "nihao",
        "mode change refreshes derived lookup key for existing input");
}

void TestFileReloadPreservesSession() {
    char tempDir[MAX_PATH] = {};
    if (GetTempPathA(MAX_PATH, tempDir) == 0) {
        Expect(false, "reload test obtains temp directory");
        return;
    }
    const std::string path = std::string(tempDir) +
        "pinyinime_engine_reload_" + std::to_string(GetCurrentProcessId()) + ".json";

    PinyinSettings settings;
    settings.inputMode = InputMode::FullPinyin;
    settings.doublePinyinScheme = DoublePinyinScheme::Natural;
    settings.candidateCount = 3;

    PinyinEngine engine;
    engine.setSettings(&settings);
    engine.m_userDict["nihao"] = {{"你好", 1000}};
    engine.m_userDictEpoch = 1;
    engine.session().replaceRawInputForTest("ni'haoni", 7);
    engine.updateCandidates();

    const std::string rawBefore = engine.session().rawInput();
    ExpectEqual(engine.displayBuffer(), "ni'hao'ni",
                "full-pinyin projection is active before reload");
    const auto boundariesBefore = engine.session().explicitBoundaries();
    const std::size_t cursorBefore = engine.session().rawCursor();
    engine.m_pageIndex = 2;

    PinyinSettings updated = settings;
    updated.inputMode = InputMode::DoublePinyin;
    updated.doublePinyinScheme = DoublePinyinScheme::Flypy;
    updated.candidateCount = 9;
    updated.fuzzyZ_Zh = true;
    updated.mixedChineseEnglishInput = true;
    Expect(updated.saveToFile(path), "reload settings fixture saves");

    Expect(engine.reloadSettings(path), "engine reloads settings from file");
    Expect(engine.session().inputMode() == InputMode::DoublePinyin,
           "file reload updates cached input mode");
    Expect(engine.session().doublePinyinScheme() == DoublePinyinScheme::Flypy,
           "file reload updates cached double-pinyin scheme");
    ExpectEqual(engine.session().rawInput(), rawBefore,
                "file reload preserves raw input");
    Expect(engine.session().explicitBoundaries() == boundariesBefore,
           "file reload preserves explicit boundaries");
    Expect(engine.session().rawCursor() == cursorBefore,
           "file reload preserves raw cursor");
    Expect(engine.m_pageIndex == 0,
           "file reload resets page after candidate settings change");
    ExpectEqual(engine.displayBuffer(), "ni'haoni",
                "file reload rebuilds display projection for double pinyin");
    Expect(engine.m_pSettings && engine.m_pSettings->candidateCount == 9,
           "file reload updates backing settings object");

    DeleteFileA(path.c_str());
}

void TestFuzzyVariantRules() {
    PinyinSettings settings;
    PinyinEngine engine;
    engine.setSettings(&settings);

    auto hasVariant = [&](const char* key, const char* expected) {
        const auto variants = engine.getFuzzyVariants(key);
        return std::find(variants.begin(), variants.end(), expected) != variants.end();
    };

    settings.fuzzyZ_Zh = true;
    Expect(hasVariant("zong", "zhong"), "z/zh fuzzy variant");
    settings.fuzzyC_Ch = true;
    Expect(hasVariant("cang", "chang"), "c/ch fuzzy variant");
    settings.fuzzyS_Sh = true;
    Expect(hasVariant("sang", "shang"), "s/sh fuzzy variant");
    settings.fuzzyN_L = true;
    Expect(hasVariant("lan", "nan"), "l/n fuzzy variant");
    settings.fuzzyR_L = true;
    Expect(hasVariant("ran", "lan"), "r/l fuzzy variant");
    settings.fuzzyAn_Ang = true;
    Expect(hasVariant("ban", "bang"), "an/ang fuzzy variant");
    settings.fuzzyEn_Eng = true;
    Expect(hasVariant("ben", "beng"), "en/eng fuzzy variant");
    settings.fuzzyIn_Ing = true;
    Expect(hasVariant("bin", "bing"), "in/ing fuzzy variant");
    settings.fuzzyF_H = true;
    Expect(hasVariant("hu", "fu"), "h/f fuzzy variant");
    settings.fuzzyHuang_Wang = true;
    Expect(hasVariant("huang", "wang"), "huang/wang fuzzy variant");
}

// A learned word may also exist in the system dictionary. The learned copy has
// a valid raw span in double-pinyin mode, so it wins dedupe over the decoder
// copy. It must still carry both system frequency and user weight; otherwise a
// low user weight displaces the high-frequency word from the candidate quota.
void TestLearnedCandidateKeepsMergedFrequency() {
    constexpr int kSystemFrequency = 3481243;
    constexpr int kUserFrequency = 250;
    const double systemScore =
        std::log1p(static_cast<double>(kSystemFrequency));
    const double userScore =
        std::log1p(static_cast<double>(kUserFrequency));
    const double mergedScore = systemScore + userScore;

    LatticeResult lattice;
    CandidateMeta decoded;
    decoded.text = "了";
    decoded.type = CandidateType::FullSentence;
    decoded.consumed_syllable = {0, 1, true};
    decoded.score.system_frequency = kSystemFrequency;
    decoded.score.user_frequency = kUserFrequency;
    decoded.score.system_frequency_score = systemScore;
    decoded.score.user_frequency_score = userScore;
    decoded.score.path_score = mergedScore;
    decoded.score.total_score = mergedScore;
    decoded.score.token_count = 1;
    lattice.full_sentence.push_back(std::move(decoded));

    for (int i = 0; i < 40; ++i) {
        CandidateMeta other;
        other.text = "候选" + std::to_string(i);
        other.type = CandidateType::FullSentence;
        other.consumed_syllable = {0, 1, true};
        other.score.path_score = 16.0 + static_cast<double>(i) * 0.01;
        other.score.total_score = other.score.path_score;
        other.score.token_count = 1;
        lattice.full_sentence.push_back(std::move(other));
    }

    CandidateMeta completion = CandidateAssembler::MakeInputCompletion(
        "了", kSystemFrequency, 2, 1, true, false, kUserFrequency);
    Expect(
        std::fabs(completion.score.total_score - mergedScore) < 1e-9,
        "learned input completion keeps system and user scores");
    Expect(completion.score.user_frequency == kUserFrequency,
           "learned input completion keeps user frequency metadata");
    Expect(completion.consumed_raw.valid,
           "learned input completion keeps a usable raw span");
    lattice.full_sentence.push_back(std::move(completion));

    const auto assembled = CandidateAssembler::Assemble(
        std::move(lattice), {}, 24, 16, 48);
    const auto found = std::find_if(
        assembled.begin(), assembled.end(),
        [](const CandidateMeta& candidate) { return candidate.text == "了"; });
    Expect(found != assembled.end(),
           "learned system word survives the double-pinyin candidate quota");
    if (found != assembled.end()) {
        Expect(found->consumed_raw.valid,
               "dedupe keeps the raw-aligned learned completion");
        Expect(std::fabs(found->score.total_score - mergedScore) < 1e-9,
               "dedupe does not downgrade learned word to user-only weight");
    }
}

// The dictionary and candidate assembler operate on the canonical full-pinyin
// key. Once a double-pinyin code has been decoded, input mode must not reduce
// the result set: both modes need the same candidate pool and the same page
// count for the same logical pinyin.
void TestCandidatePoolParity() {
    PinyinSettings settings;
    settings.candidateCount = 5;

    auto utf8Codepoint = [](unsigned int codepoint) {
        std::string value;
        if (codepoint <= 0x7F) {
            value.push_back(static_cast<char>(codepoint));
        } else if (codepoint <= 0x7FF) {
            value.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
            value.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        } else {
            value.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
            value.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            value.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        }
        return value;
    };

    auto makeEngine = [&](PinyinSettings& modeSettings) {
        auto engine = std::make_unique<PinyinEngine>();
        engine->setSettings(&modeSettings);
        for (unsigned int i = 0; i < 80; ++i) {
            engine->m_userDict["bi"].push_back({utf8Codepoint(0x4E00 + i), 10000 - i});
        }
        engine->m_userDictEpoch = 1;
        engine->session().replaceRawInputForTest("bi", 2);
        engine->updateCandidates();
        return engine;
    };

    PinyinSettings fullSettings = settings;
    fullSettings.inputMode = InputMode::FullPinyin;
    PinyinSettings doubleSettings = settings;
    doubleSettings.inputMode = InputMode::DoublePinyin;
    auto full = makeEngine(fullSettings);
    auto doublePinyin = makeEngine(doubleSettings);
    Expect(full->m_candidates.size() == doublePinyin->m_candidates.size(),
           "full and double pinyin use the same candidate pool size");
    Expect(full->m_candidates.size() >= 20,
           "candidate pool is large enough to span several pages");
    Expect(!full->m_candidates.empty() && !doublePinyin->m_candidates.empty(),
           "candidate pool parity does not become empty");
    if (!doublePinyin->m_candidates.empty()) {
        const bool firstHasRawSpan = doublePinyin->m_candidates.front().consumed_raw.valid;
        Expect(firstHasRawSpan,
               "double-pinyin dedupe keeps a candidate with a usable raw span");
    }
}

}  // namespace

int main() {
    TestSchemeMetadata();
    TestMappingCounts();
    TestAllSyllableRoundTrips();
    TestSampleDecoding();
    TestSemicolon();
    TestZeroInitialAndAliases();
    TestApostropheAndIncompleteInput();
    TestStrictDecoding();
    TestDisplayBufferMatchesInputMode();
    TestFileReloadPreservesSession();
    TestFuzzyVariantRules();
    TestLearnedCandidateKeepsMergedFrequency();
    TestCandidatePoolParity();

    if (g_failures != 0) {
        std::cerr << g_failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All double-pinyin tests passed\n";
    return 0;
}
