// dll/input_session.h — Single source of truth for the active composition
#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "double_pinyin.h"

struct DisplaySegment {
    std::size_t raw_begin = 0;
    std::size_t raw_end = 0;
    std::size_t display_begin = 0;
    std::size_t display_end = 0;
    std::string text;
    bool complete = false;
    bool explicit_boundary_before = false;
};

struct DisplayProjection {
    std::string text;
    std::size_t cursor_offset = 0;

    // Index i is the display offset for raw cursor position i. A synthetic or
    // explicit separator belongs to the boundary before the next raw unit, so
    // a cursor at that boundary is placed after the apostrophe.
    std::vector<std::size_t> raw_to_display;
    std::vector<DisplaySegment> segments;

    std::size_t displayOffsetForRawCursor(std::size_t rawCursor) const;
    std::size_t rawCursorToDisplayOffset(std::size_t rawCursor) const {
        return displayOffsetForRawCursor(rawCursor);
    }
};

struct ConfirmedSegment {
    std::string text;
    std::string lookup_key;
};

struct ContextState {
    std::vector<ConfirmedSegment> confirmed_segments;
    std::string confirmed_text;
    std::string continuation_raw_key;
    std::unordered_map<std::string, double> continuation_hints;
};

class InputSession {
public:
    InputSession() = default;

    // Mode/scheme changes preserve raw input, cursor, and explicit boundaries.
    void setInputMode(
        InputMode mode,
        DoublePinyinScheme scheme = DoublePinyinScheme::Natural);
    InputMode inputMode() const { return m_inputMode; }
    DoublePinyinScheme doublePinyinScheme() const { return m_doublePinyinScheme; }

    // Inserts one raw pinyin character at the cursor. Apostrophes are displayed
    // synthetically and are never stored in raw input.
    bool insert(char ch, bool preserveCase = false);

    // Toggles an explicit boundary at the raw cursor without changing raw text.
    bool insertBoundary();

    bool backspace();
    bool deleteForward();
    bool moveLeft();
    bool moveRight();
    void clear();

    // Partial Commit: remove the decoder-provided raw prefix and retain the
    // confirmed segment as context for the remaining composition.
    bool applyPartialCommit(
        std::size_t consumed_raw_end,
        const std::string& confirmed_text,
        const std::string& lookup_key,
        const std::unordered_map<std::string, double>& continuation_hints);
    bool clearPending();

    // Deterministic setup hook for tests. Cursor is clamped to the parsed raw
    // input length. Encoded apostrophes, if supplied, become explicit
    // boundaries rather than raw characters.
    void replaceRawInputForTest(
        const std::string& input,
        std::size_t cursor,
        bool preserveCase = false);

    const std::string& rawInput() const { return m_rawInput; }
    std::string encodeWithExplicitBoundaries() const;
    std::size_t rawCursor() const { return m_rawCursor; }
    bool hasInput() const { return !m_rawInput.empty(); }
    std::uint64_t generation() const { return m_generation; }
    std::uint64_t commitGeneration() const { return m_commit_generation; }

    const std::string& displayText() const { return m_projection.text; }
    std::size_t displayCursorOffset() const { return m_projection.cursor_offset; }
    const DisplayProjection& displayProjection() const { return m_projection; }
    const DisplayProjection& projection() const { return m_projection; }

    const std::set<std::size_t>& explicitBoundaries() const {
        return m_explicitBoundaries;
    }
    const ContextState& contextState() const { return m_context_state; }
    ContextState& mutableContextState() { return m_context_state; }

private:
    void RebuildProjection();
    void Touch();
    void MigrateBoundariesForInsert(std::size_t position);
    void MigrateBoundariesForBackspace(std::size_t removedPosition);
    void MigrateBoundariesForDeleteForward(std::size_t removedPosition);

    InputMode m_inputMode = InputMode::FullPinyin;
    DoublePinyinScheme m_doublePinyinScheme = DoublePinyinScheme::Natural;
    std::string m_rawInput;
    std::size_t m_rawCursor = 0;
    std::set<std::size_t> m_explicitBoundaries;
    std::uint64_t m_generation = 0;
    std::uint64_t m_commit_generation = 0;
    DisplayProjection m_projection;
    ContextState m_context_state;
};
