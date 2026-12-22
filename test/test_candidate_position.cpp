#include "../dll/candidate_position.h"
#include <cstdio>

static int failures = 0;

static void Expect(bool condition, const char* message) {
    if (!condition) {
        std::printf("FAIL: %s\n", message);
        ++failures;
    }
}

int main() {
    const RECT hidden = {0, 0, 0, 0};
    const RECT caret = {0, 0, 0, 20};
    const RECT candidateCaret = {100, 200, 100, 220};
    const RECT inverted = {120, 240, 100, 220};
    const RECT oneByOne = {100, 100, 101, 101};
    const RECT zeroHeightWide = {100, 100, 180, 100};
    const RECT zeroWidthOneHigh = {100, 100, 100, 101};

    Expect(!candidate_position::IsUsableTextExtRect(hidden),
           "GetTextExt all-zero rectangle must be rejected");
    Expect(candidate_position::IsUsableTextExtRect(caret),
           "zero-width collapsed caret rectangle with height must be accepted");
    Expect(candidate_position::IsUsableTextExtRect(candidateCaret),
           "normal collapsed caret rectangle must be accepted");
    Expect(!candidate_position::IsUsableTextExtRect(inverted),
           "inverted rectangle must be rejected");
    Expect(!candidate_position::IsUsableTextExtRect(oneByOne),
           "1x1 GetTextExt placeholder rectangle must be rejected");
    Expect(!candidate_position::IsUsableTextExtRect(zeroHeightWide),
           "zero-height GetTextExt rectangle must be rejected");
    Expect(!candidate_position::IsUsableTextExtRect(zeroWidthOneHigh),
           "0x1 degenerate GetTextExt rectangle must be rejected");
    Expect(candidate_position::IsUsableTextExtRect(RECT{100, 100, 101, 120}),
           "1px-wide tall caret rectangle must be accepted");

    const POINT anchor = candidate_position::AnchorPointFromRect(candidateCaret);
    Expect(anchor.x == 100 && anchor.y == 220,
           "candidate anchor must use caret left and bottom");

    Expect(!candidate_position::IsUsableCaretRect(hidden),
           "empty Win32 caret rectangle must be rejected");
    Expect(candidate_position::IsUsableCaretRect(caret),
           "non-empty Win32 caret rectangle must be accepted");
    Expect(candidate_position::IsUsableCaretRect(RECT{100, 100, 100, 120}),
           "zero-width tall Win32 caret rectangle must be accepted");
    Expect(!candidate_position::IsUsableCaretRect(oneByOne),
           "1x1 Win32 caret rectangle must be rejected");
    Expect(!candidate_position::IsUsableCaretRect(zeroHeightWide),
           "zero-height Win32 caret rectangle must be rejected");

    Expect(candidate_position::IsPointOnDisplay(POINT{0, 0}),
           "primary display origin must be accepted");
    Expect(!candidate_position::IsPointOnDisplay(POINT{-10000000, -10000000}),
           "far off-screen point must be rejected instead of snapped");

    // --- Fallback anchor selector -------------------------------------
    const RECT display = {0, 0, 1920, 1080};
    POINT chosen = {-7, -7};

    {
        candidate_position::FallbackAnchorInput input;
        input.hasDisplayBounds = true;
        input.displayBounds = display;
        Expect(!candidate_position::SelectFallbackAnchor(input, &chosen),
               "selector must fail when no source is available");
        Expect(!candidate_position::SelectFallbackAnchor(input, nullptr),
               "selector must reject a null output pointer");
    }

    {
        candidate_position::FallbackAnchorInput input;
        input.hasDisplayBounds = true;
        input.displayBounds = display;
        input.hasLastValidAnchor = true;
        input.lastValidAnchor = POINT{321, 456};
        input.hasMouseCursor = true;
        input.mouseCursor = POINT{700, 800};
        input.hasForegroundClientRect = true;
        input.foregroundClientRect = RECT{100, 100, 900, 700};

        Expect(candidate_position::SelectFallbackAnchor(input, &chosen) &&
                   chosen.x == 321 && chosen.y == 456,
               "last valid anchor must win over mouse cursor and foreground rect");

        input.hasLastValidAnchor = false;
        Expect(candidate_position::SelectFallbackAnchor(input, &chosen) &&
                   chosen.x == 700 && chosen.y == 800,
               "mouse cursor must win over foreground rect when no cached anchor exists");

        input.hasLastValidAnchor = true;
        input.lastValidAnchor = POINT{-50000, -50000};
        input.hasMouseCursor = true;
        input.mouseCursor = POINT{50000, 50000};
        Expect(candidate_position::SelectFallbackAnchor(input, &chosen),
               "on-display foreground rect must be used when explicit points are off-screen");
        Expect(chosen.x > 100 && chosen.x < 900 && chosen.y > 100 && chosen.y < 700,
               "foreground fallback anchor must be an interior point of the client rect");
        Expect(chosen.x == 100 + candidate_position::kForegroundAnchorMargin &&
                   chosen.y == 100 + candidate_position::kForegroundAnchorMargin,
               "foreground fallback anchor must keep a positive margin from the rect edges");
    }

    {
        // Off-screen explicit sources are rejected when no foreground rect exists.
        candidate_position::FallbackAnchorInput input;
        input.hasDisplayBounds = true;
        input.displayBounds = display;
        input.hasLastValidAnchor = true;
        input.lastValidAnchor = POINT{2500, 1500};
        input.hasMouseCursor = true;
        input.mouseCursor = POINT{-10, -10};
        chosen = POINT{-7, -7};
        Expect(!candidate_position::SelectFallbackAnchor(input, &chosen),
               "off-screen anchor and cursor must be rejected without a foreground rect");
        Expect(chosen.x == -7 && chosen.y == -7,
               "output point must be left untouched when selection fails");
    }

    {
        // Partially off-screen foreground rect is clamped into the display.
        candidate_position::FallbackAnchorInput input;
        input.hasDisplayBounds = true;
        input.displayBounds = display;
        input.hasForegroundClientRect = true;
        input.foregroundClientRect = RECT{-400, -300, 200, 120};
        Expect(candidate_position::SelectFallbackAnchor(input, &chosen),
               "partially off-screen foreground rect must be clamped into the display");
        Expect(chosen.x >= 0 && chosen.x < 200 && chosen.y >= 0 && chosen.y < 120,
               "clamped foreground anchor must stay inside the visible client area");
        Expect(chosen.x > 0 && chosen.y > 0,
               "clamped foreground anchor must keep an interior margin from display edges");
    }

    {
        candidate_position::FallbackAnchorInput input;
        input.hasDisplayBounds = true;
        input.displayBounds = display;
        input.hasForegroundClientRect = true;
        input.foregroundClientRect = RECT{3000, 2000, 3200, 2200};
        Expect(!candidate_position::SelectFallbackAnchor(input, &chosen),
               "fully off-screen foreground rect must be rejected");
    }

    {
        candidate_position::FallbackAnchorInput input;
        input.hasDisplayBounds = true;
        input.displayBounds = display;
        input.hasForegroundClientRect = true;

        // Rect smaller than the margin: offset must clamp to the interior center.
        input.foregroundClientRect = RECT{200, 200, 210, 210};
        Expect(candidate_position::SelectFallbackAnchor(input, &chosen),
               "foreground rect smaller than the margin must still yield an anchor");
        Expect(chosen.x == 205 && chosen.y == 205,
               "foreground rect smaller than the margin must clamp to its interior center");

        // 2x2 at the display origin must not collapse to (0,0).
        input.foregroundClientRect = RECT{0, 0, 2, 2};
        Expect(candidate_position::SelectFallbackAnchor(input, &chosen) &&
                   chosen.x == 1 && chosen.y == 1,
               "tiny foreground rect at origin must return an interior point, not (0,0)");

        // 1x1 is degenerate and must be rejected instead of returning a corner.
        input.foregroundClientRect = RECT{0, 0, 1, 1};
        Expect(!candidate_position::SelectFallbackAnchor(input, &chosen),
               "1x1 foreground rect must be rejected rather than returning a corner");
    }

    {
        // An explicit on-display (0,0) source (e.g. cached caret) is still valid.
        candidate_position::FallbackAnchorInput input;
        input.hasDisplayBounds = true;
        input.displayBounds = display;
        input.hasLastValidAnchor = true;
        input.lastValidAnchor = POINT{0, 0};
        Expect(candidate_position::SelectFallbackAnchor(input, &chosen) &&
                   chosen.x == 0 && chosen.y == 0,
               "explicit on-display (0,0) anchor must still be allowed");
    }

    {
        // Negative virtual-screen coordinates (monitor left of primary).
        candidate_position::FallbackAnchorInput input;
        input.hasDisplayBounds = true;
        input.displayBounds = RECT{-1920, 0, 1920, 1080};
        input.hasLastValidAnchor = true;
        input.lastValidAnchor = POINT{-200, 100};
        Expect(candidate_position::SelectFallbackAnchor(input, &chosen) &&
                   chosen.x == -200 && chosen.y == 100,
               "negative virtual-screen coordinates inside bounds must be accepted");
    }

    {
        // Without display bounds, explicit points are trusted as already
        // validated by the caller.
        candidate_position::FallbackAnchorInput input;
        input.hasMouseCursor = true;
        input.mouseCursor = POINT{640, 480};
        Expect(candidate_position::SelectFallbackAnchor(input, &chosen) &&
                   chosen.x == 640 && chosen.y == 480,
               "mouse cursor must be usable when the caller supplies no display bounds");
    }

    candidate_position::AnchorCache cache;
    Expect(cache.RecordPreCompositionRect(RECT{200, 300, 200, 320}),
           "valid pre-composition rectangle must be recorded");
    POINT resolved = {0, 0};
    Expect(cache.TryPreComposition(&resolved) && resolved.x == 200 && resolved.y == 320,
           "pre-composition anchor must be available as fallback");
    Expect(!cache.TryComposition(&resolved),
           "composition anchor must stay empty before the first update");

    Expect(cache.RecordCompositionRect(candidateCaret),
           "valid composition rectangle must be recorded");
    Expect(cache.TryComposition(&resolved) && resolved.x == 100 && resolved.y == 220,
           "latest valid composition anchor must be returned");

    Expect(!cache.RecordCompositionRect(hidden),
           "invalid composition update must be rejected");
    Expect(cache.TryComposition(&resolved) && resolved.x == 100 && resolved.y == 220,
           "invalid update must preserve the last valid composition anchor");
    Expect(cache.TryPreComposition(&resolved) && resolved.x == 200 && resolved.y == 320,
           "invalid update must not overwrite the independent pre-composition anchor");

    cache.Clear();
    Expect(!cache.TryComposition(&resolved) && !cache.TryPreComposition(&resolved),
           "clear must remove both anchor sources");

    if (failures == 0) {
        std::puts("Candidate position cache tests passed");
    }
    return failures == 0 ? 0 : 1;
}
