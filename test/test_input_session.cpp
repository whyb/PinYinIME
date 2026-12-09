// test/test_input_session.cpp — InputSession state and projection tests
#include "../dll/input_session.h"

#include <cstdio>
#include <string>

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
        std::fprintf(
            stderr,
            "FAIL: %s (expected \"%s\", got \"%s\")\n",
            message,
            expected.c_str(),
            actual.c_str());
        ++g_failures;
    }
}

void ExpectEqual(
    std::size_t actual,
    std::size_t expected,
    const char* message) {
    if (actual != expected) {
        std::fprintf(
            stderr,
            "FAIL: %s (expected %zu, got %zu)\n",
            message,
            expected,
            actual);
        ++g_failures;
    }
}

void Type(InputSession& session, const std::string& text) {
    for (char ch : text) {
        Expect(session.insert(ch), "insert should accept pinyin input");
    }
}

void TestInitialState() {
    InputSession session;
    Expect(!session.hasInput(), "new session has no input");
    ExpectEqual(session.rawInput(), "", "new session raw input");
    ExpectEqual(session.displayText(), "", "new session display text");
    ExpectEqual(session.rawCursor(), 0u, "new session raw cursor");
    ExpectEqual(session.displayCursorOffset(), 0u, "new session display cursor");
    ExpectEqual(session.generation(), 0u, "new session generation");
    Expect(!session.backspace(), "backspace at start is a no-op");
    Expect(!session.deleteForward(), "delete at end is a no-op");
    Expect(!session.moveLeft(), "left at start is a no-op");
    Expect(!session.moveRight(), "right at end is a no-op");
}

void TestFullPinyinAutomaticBoundaries() {
    InputSession session;
    Type(session, "nijintian");

    ExpectEqual(session.rawInput(), "nijintian", "raw input stays unseparated");
    ExpectEqual(session.displayText(), "ni'jin'tian", "full pinyin display segmentation");
    ExpectEqual(session.encodeWithExplicitBoundaries(), "nijintian", "no explicit boundaries encoded");
    ExpectEqual(session.rawCursor(), 9u, "raw cursor follows inserted characters");
    ExpectEqual(session.displayCursorOffset(), 11u, "display cursor includes auto apostrophes");

    const auto& projection = session.displayProjection();
    ExpectEqual(projection.segments.size(), 3u, "three automatic display segments");
    if (projection.segments.size() == 3u) {
        ExpectEqual(projection.segments[0].text, "ni", "first automatic segment");
        ExpectEqual(projection.segments[1].text, "jin", "second automatic segment");
        ExpectEqual(projection.segments[2].text, "tian", "third automatic segment");
        Expect(projection.segments[0].complete, "first segment is complete");
        Expect(projection.segments[1].complete, "second segment is complete");
        Expect(projection.segments[2].complete, "third segment is complete");
        Expect(
            !projection.segments[1].explicit_boundary_before,
            "automatic apostrophe is not marked explicit");
    }
    ExpectEqual(projection.raw_to_display[2], 3u, "raw mapping after first auto apostrophe");
    ExpectEqual(projection.raw_to_display[3], 4u, "raw mapping after next raw character");
}

void TestExplicitBoundaryAndXian() {
    InputSession session;
    session.replaceRawInputForTest("xian", 2);
    ExpectEqual(session.displayText(), "xian", "xian remains one complete syllable");
    ExpectEqual(session.encodeWithExplicitBoundaries(), "xian", "xian has no explicit separator");

    const std::uint64_t beforeBoundary = session.generation();
    Expect(session.insertBoundary(), "insert explicit boundary at raw cursor");
    ExpectEqual(session.generation(), beforeBoundary + 1, "boundary mutation advances generation");
    ExpectEqual(session.rawInput(), "xian", "explicit boundary does not mutate raw");
    ExpectEqual(session.rawCursor(), 2u, "explicit boundary does not move cursor");
    ExpectEqual(session.encodeWithExplicitBoundaries(), "xi'an", "explicit boundary encoding");
    ExpectEqual(session.displayText(), "xi'an", "explicit boundary drives display");
    ExpectEqual(session.displayCursorOffset(), 3u, "cursor maps after explicit apostrophe");

    const auto& projection = session.displayProjection();
    ExpectEqual(projection.segments.size(), 2u, "explicit boundary splits display segments");
    if (projection.segments.size() == 2u) {
        ExpectEqual(projection.segments[0].text, "xi", "first explicit segment");
        ExpectEqual(projection.segments[1].text, "an", "second explicit segment");
        Expect(projection.segments[1].explicit_boundary_before, "second segment starts at explicit boundary");
    }

    Expect(session.insertBoundary(), "toggle explicit boundary off");
    ExpectEqual(session.encodeWithExplicitBoundaries(), "xian", "boundary toggle removes encoding");
    ExpectEqual(session.displayText(), "xian", "removed boundary restores one syllable");

    session.replaceRawInputForTest("xian", 2);
    Expect(session.insert('\''), "apostrophe key toggles a boundary");
    ExpectEqual(session.rawInput(), "xian", "apostrophe key is not written into raw");
    ExpectEqual(session.displayText(), "xi'an", "apostrophe key creates explicit boundary");
}

void TestPartialTail() {
    InputSession session;
    session.replaceRawInputForTest("nijint", 6);
    ExpectEqual(session.displayText(), "ni'jin't", "partial trailing syllable stays a segment");
    const auto& projection = session.displayProjection();
    ExpectEqual(projection.segments.size(), 3u, "partial tail segment count");
    if (projection.segments.size() == 3u) {
        Expect(projection.segments.back().complete == false, "trailing segment is incomplete");
    }

    session.replaceRawInputForTest("zhongg", 6);
    ExpectEqual(session.displayText(), "zhong'g", "partial initial after a complete syllable");
    session.replaceRawInputForTest("xianz", 5);
    ExpectEqual(session.displayText(), "xian'z", "partial tail after xian");
    session.replaceRawInputForTest("x", 1);
    ExpectEqual(session.displayText(), "x", "single partial initial remains visible");
}

void TestDoublePinyinDisplayIsRawOnly() {
    InputSession session;
    session.setInputMode(InputMode::DoublePinyin, DoublePinyinScheme::Flypy);
    session.replaceRawInputForTest("nijintian", 9);
    ExpectEqual(session.displayText(), "nijintian", "double pinyin does not auto-decode/segment");
    ExpectEqual(session.displayProjection().segments.size(), 1u, "double pinyin stays one display segment");

    session.moveLeft();
    session.moveLeft();
    session.moveLeft();
    session.moveLeft();
    ExpectEqual(session.rawCursor(), 5u, "double pinyin cursor moves through raw characters");
    Expect(session.insertBoundary(), "explicit boundary in double pinyin");
    ExpectEqual(session.rawInput(), "nijintian", "double pinyin boundary leaves raw unchanged");
    ExpectEqual(session.displayText(), "nijin'tian", "double pinyin preserves explicit boundary");
    ExpectEqual(session.encodeWithExplicitBoundaries(), "nijin'tian", "double pinyin explicit encoding");
    Expect(session.doublePinyinScheme() == DoublePinyinScheme::Flypy, "scheme is retained");

    session.setInputMode(InputMode::FullPinyin, DoublePinyinScheme::Flypy);
    ExpectEqual(session.displayText(), "ni'jin'tian", "switching to full pinyin reprojects same raw");
}

void TestBoundaryMigration() {
    InputSession session;
    session.replaceRawInputForTest("xian", 2);
    Expect(session.insertBoundary(), "create boundary for insertion test");
    Expect(session.insert('g'), "insert character at explicit boundary");
    ExpectEqual(session.rawInput(), "xigan", "character insertion changes raw only");
    ExpectEqual(session.rawCursor(), 3u, "cursor advances after insertion");
    ExpectEqual(session.encodeWithExplicitBoundaries(), "xig'an", "boundary shifts with inserted character");

    Expect(session.backspace(), "backspace removes inserted character");
    ExpectEqual(session.rawInput(), "xian", "backspace removes a real raw character");
    ExpectEqual(session.rawCursor(), 2u, "backspace moves cursor back");
    ExpectEqual(session.encodeWithExplicitBoundaries(), "xi'an", "boundary shifts back after backspace");

    session.replaceRawInputForTest("xian", 1);
    Expect(session.insertBoundary(), "create boundary for forward delete test");
    Expect(session.deleteForward(), "delete forward removes character");
    ExpectEqual(session.rawInput(), "xan", "delete forward removes a real raw character");
    ExpectEqual(session.rawCursor(), 1u, "delete forward keeps cursor position");
    ExpectEqual(session.encodeWithExplicitBoundaries(), "x'an", "boundary shifts after forward delete");

    session.replaceRawInputForTest("nijintian", 9);
    Expect(session.backspace(), "backspace at end works");
    ExpectEqual(session.rawInput(), "nijintia", "end backspace removes last raw character");
    ExpectEqual(session.displayText(), "ni'jin'tia", "projection rebuilds after end backspace");
}

void TestMixedEnglishProjection() {
    InputSession session;
    Type(session, "uujiasuqi");
    ExpectEqual(session.rawInput(), "uujiasuqi", "mixed English raw input preserved");
    ExpectEqual(session.displayText(), "uujiasuqi", "mixed English is displayed verbatim");
    ExpectEqual(session.encodeWithExplicitBoundaries(), "uujiasuqi", "mixed English lookup key stays contiguous");

    session.replaceRawInputForTest("nijintian", 9);
    ExpectEqual(session.displayText(), "ni'jin'tian", "Chinese segmentation still works");
    session.setInputMode(InputMode::DoublePinyin, DoublePinyinScheme::Flypy);
    Type(session, "uujxsuqi");
    ExpectEqual(session.displayText(), "nijintianuujxsuqi", "double-pinyin mixed input has no auto separators");
    ExpectEqual(session.encodeWithExplicitBoundaries(), "nijintianuujxsuqi", "double-pinyin mixed raw key preserved");
}

void TestCursorBoundariesAndClear() {
    InputSession session;
    session.replaceRawInputForTest("xian", 2);
    Expect(session.insertBoundary(), "set boundary for cursor test");
    ExpectEqual(session.displayCursorOffset(), 3u, "cursor starts after boundary quote");
    Expect(session.moveRight(), "move right over raw character");
    ExpectEqual(session.rawCursor(), 3u, "raw cursor moved");
    ExpectEqual(session.displayCursorOffset(), 4u, "display cursor accounts for quote");
    Expect(session.moveLeft(), "move left over raw character");
    ExpectEqual(session.displayCursorOffset(), 3u, "display cursor moves back after quote");

    session.replaceRawInputForTest("nijintian", 5);
    ExpectEqual(session.displayCursorOffset(), 7u, "cursor after automatic apostrophe");
    Expect(session.moveLeft(), "move left from automatic boundary");
    ExpectEqual(session.rawCursor(), 4u, "automatic separator is not a raw cursor stop");
    ExpectEqual(session.displayCursorOffset(), 5u, "left move crosses one raw character");
    Expect(session.moveRight(), "move right back to automatic boundary");
    ExpectEqual(session.rawCursor(), 5u, "right move reaches boundary");
    ExpectEqual(session.displayCursorOffset(), 7u, "right move lands after automatic apostrophe");

    const std::uint64_t beforeClear = session.generation();
    session.clear();
    Expect(!session.hasInput(), "clear removes raw input");
    ExpectEqual(session.rawCursor(), 0u, "clear resets cursor");
    ExpectEqual(session.displayText(), "", "clear resets display");
    Expect(session.generation() == beforeClear + 1, "clear advances generation");
    Expect(session.explicitBoundaries().empty(), "clear removes explicit boundaries");
    session.clear();
    Expect(session.generation() == beforeClear + 1, "clear on empty state is a no-op");
}

} // namespace

int main() {
    TestInitialState();
    TestFullPinyinAutomaticBoundaries();
    TestExplicitBoundaryAndXian();
    TestPartialTail();
    TestDoublePinyinDisplayIsRawOnly();
    TestBoundaryMigration();
    TestMixedEnglishProjection();
    TestCursorBoundariesAndClear();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d input session test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All input session tests passed\n");
    return 0;
}
