#pragma once
#include <windows.h>

namespace candidate_position {

// ITfContextView::GetTextExt returns a range bounding box in screen
// coordinates. A hidden or minimized document is documented to return
// S_OK with {0,0,0,0}; a collapsed caret can legitimately be zero-width,
// but a usable text rectangle must still have non-zero height or width.
inline bool IsUsableTextExtRect(const RECT& rc) {
    if (rc.left == 0 && rc.top == 0 && rc.right == 0 && rc.bottom == 0) {
        return false;
    }
    if (rc.right < rc.left || rc.bottom < rc.top) return false;
    return rc.right > rc.left || rc.bottom > rc.top;
}

inline bool IsUsableCaretRect(const RECT& rc) {
    return rc.right >= rc.left && rc.bottom >= rc.top &&
           (rc.right > rc.left || rc.bottom > rc.top);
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
