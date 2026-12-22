#pragma once
#include <windows.h>

namespace candidate_position {

// ITfContextView::GetTextExt returns a range bounding box in screen
// coordinates. A hidden or minimized document is documented to return
// S_OK with {0,0,0,0}; a collapsed caret can legitimately be zero-width,
// but a usable text rectangle must still have positive height. Zero-height
// and obviously bogus 1x1 placeholder rectangles (reported by some legacy
// TSF/CUAS hosts such as old QQ) are rejected as well.
inline bool IsUsableTextExtRect(const RECT& rc) {
    if (rc.right < rc.left || rc.bottom < rc.top) return false;
    const long long width = static_cast<long long>(rc.right) - rc.left;
    const long long height = static_cast<long long>(rc.bottom) - rc.top;
    // Zero-height (including {0,0,0,0} and horizontal lines) is never usable.
    if (height <= 0) return false;
    // Reject obviously bogus 1x1 placeholder rectangles (cf. Qingjian #1258).
    if (width <= 1 && height <= 1) return false;
    // A zero-width collapsed caret with positive height remains valid.
    return true;
}

inline bool IsUsableCaretRect(const RECT& rc) {
    // Win32 GUITHREADINFO::rcCaret follows the same rule: a zero-width tall
    // rect is a valid collapsed caret, while zero-height and 1x1 rects are
    // unusable.
    return IsUsableTextExtRect(rc);
}

inline POINT AnchorPointFromRect(const RECT& rc) {
    // Place the candidate window at the beginning of the line and just
    // below the caret rectangle.
    return POINT{rc.left, rc.bottom};
}

inline bool IsPointOnDisplay(POINT pt) {
    // MONITOR_DEFAULTTONULL intentionally rejects off-screen coordinates
    // instead of snapping them to an unrelated monitor. This also handles
    // negative virtual-screen coordinates correctly.
    return MonitorFromPoint(pt, MONITOR_DEFAULTTONULL) != nullptr;
}

// Pure bounds check used by the fallback selector below. bounds is a
// screen-space rectangle (right/bottom exclusive), normally the virtual
// screen or target monitor rectangle gathered by CandidateWindow.
inline bool IsPointInsideBounds(POINT pt, const RECT& bounds) {
    return bounds.right > bounds.left && bounds.bottom > bounds.top &&
           pt.x >= bounds.left && pt.x < bounds.right &&
           pt.y >= bounds.top && pt.y < bounds.bottom;
}

// Margin used by the foreground-window fallback anchor. The final offset is
// clamped to half of the (visible) client rectangle so small windows still
// produce an interior point instead of a corner.
constexpr LONG kForegroundAnchorMargin = 16;

// Inputs for SelectFallbackAnchor(). Every source is optional and is used
// only when its matching has* flag is true. No Win32 APIs are called by the
// selector: CandidateWindow gathers the points/rectangles (including
// displayBounds) and passes them in.
struct FallbackAnchorInput {
    // Screen-space display bounds used for "on display" checks. Set
    // hasDisplayBounds=true with the virtual screen rect (or target monitor
    // rect) for strict validation; when false, explicit last-anchor/cursor
    // points are trusted and the foreground rect is used as-is.
    bool hasDisplayBounds = false;
    RECT displayBounds = {0, 0, 0, 0};

    bool hasLastValidAnchor = false;
    POINT lastValidAnchor = {0, 0};

    bool hasMouseCursor = false;
    POINT mouseCursor = {0, 0};

    // Foreground window client rectangle in screen coordinates.
    bool hasForegroundClientRect = false;
    RECT foregroundClientRect = {0, 0, 0, 0};
};

// Chooses a fallback candidate anchor for CandidateWindow when TSF
// GetWnd/GetTextExt, the Win32 caret and UIA all fail. Priority:
//   1. last valid anchor, if on display;
//   2. mouse cursor, if on display;
//   3. safe interior point of the foreground window client rect, clamped to
//      the display bounds when provided;
//   4. false.
// Explicit sources may legitimately be (0,0); the foreground-rect path never
// collapses to a screen corner (degenerate 1x1 rectangles are rejected and a
// positive margin is kept wherever the rect is large enough). The output
// point is written only on success.
inline bool SelectFallbackAnchor(const FallbackAnchorInput& input, POINT* out) {
    if (!out) return false;

    auto onDisplay = [&input](POINT pt) -> bool {
        if (!input.hasDisplayBounds) return true;
        return IsPointInsideBounds(pt, input.displayBounds);
    };

    if (input.hasLastValidAnchor && onDisplay(input.lastValidAnchor)) {
        *out = input.lastValidAnchor;
        return true;
    }
    if (input.hasMouseCursor && onDisplay(input.mouseCursor)) {
        *out = input.mouseCursor;
        return true;
    }

    if (input.hasForegroundClientRect) {
        RECT rc = input.foregroundClientRect;
        if (rc.right <= rc.left || rc.bottom <= rc.top) return false;
        if (input.hasDisplayBounds) {
            // Clamp the client rect to the visible display area so a window
            // partially off-screen still yields an on-display interior point;
            // a fully off-screen window is rejected below.
            if (rc.left < input.displayBounds.left) rc.left = input.displayBounds.left;
            if (rc.top < input.displayBounds.top) rc.top = input.displayBounds.top;
            if (rc.right > input.displayBounds.right) rc.right = input.displayBounds.right;
            if (rc.bottom > input.displayBounds.bottom) rc.bottom = input.displayBounds.bottom;
            if (rc.right <= rc.left || rc.bottom <= rc.top) return false;
        }
        const long long width = static_cast<long long>(rc.right) - rc.left;
        const long long height = static_cast<long long>(rc.bottom) - rc.top;
        // Reject degenerate 1x1 placeholders so this path can never return a
        // bare corner such as (0,0).
        if (width <= 1 || height <= 1) return false;
        const long long margin = static_cast<long long>(kForegroundAnchorMargin);
        const long long offsetX = (width / 2 < margin) ? width / 2 : margin;
        const long long offsetY = (height / 2 < margin) ? height / 2 : margin;
        const POINT pt{static_cast<LONG>(rc.left + offsetX),
                       static_cast<LONG>(rc.top + offsetY)};
        if (!onDisplay(pt)) return false;
        *out = pt;
        return true;
    }
    return false;
}

// Keeps the last valid TSF measurements independent from the pre-composition
// anchor. Invalid updates never erase a previously usable measurement.
class AnchorCache {
public:
    void Clear() {
        hasComposition_ = false;
        hasPreComposition_ = false;
        composition_ = POINT{0, 0};
        preComposition_ = POINT{0, 0};
    }

    bool RecordCompositionRect(const RECT& rc) {
        if (!IsUsableTextExtRect(rc)) return false;
        composition_ = AnchorPointFromRect(rc);
        hasComposition_ = true;
        return true;
    }

    bool RecordPreCompositionRect(const RECT& rc) {
        if (!IsUsableTextExtRect(rc)) return false;
        preComposition_ = AnchorPointFromRect(rc);
        hasPreComposition_ = true;
        return true;
    }

    bool TryComposition(POINT* out) const {
        if (!out || !hasComposition_) return false;
        *out = composition_;
        return true;
    }

    bool TryPreComposition(POINT* out) const {
        if (!out || !hasPreComposition_) return false;
        *out = preComposition_;
        return true;
    }

private:
    POINT composition_ = {0, 0};
    POINT preComposition_ = {0, 0};
    bool hasComposition_ = false;
    bool hasPreComposition_ = false;
};

}  // namespace candidate_position
