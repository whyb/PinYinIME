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

    Expect(!candidate_position::IsUsableTextExtRect(hidden),
           "GetTextExt all-zero rectangle must be rejected");
    Expect(candidate_position::IsUsableTextExtRect(caret),
           "zero-width collapsed caret rectangle with height must be accepted");
    Expect(candidate_position::IsUsableTextExtRect(candidateCaret),
           "normal collapsed caret rectangle must be accepted");
    Expect(!candidate_position::IsUsableTextExtRect(inverted),
           "inverted rectangle must be rejected");

    const POINT anchor = candidate_position::AnchorPointFromRect(candidateCaret);
    Expect(anchor.x == 100 && anchor.y == 220,
           "candidate anchor must use caret left and bottom");

    Expect(!candidate_position::IsUsableCaretRect(hidden),
           "empty Win32 caret rectangle must be rejected");
    Expect(candidate_position::IsUsableCaretRect(caret),
           "non-empty Win32 caret rectangle must be accepted");

    Expect(candidate_position::IsPointOnDisplay(POINT{0, 0}),
           "primary display origin must be accepted");
    Expect(!candidate_position::IsPointOnDisplay(POINT{-10000000, -10000000}),
           "far off-screen point must be rejected instead of snapped");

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
