// dll/input_session.cpp — Input composition state and display projection
#include "input_session.h"

#include <algorithm>
#include <set>
#include <vector>

#include "pinyin_syllables.h"

namespace {

char NormalizePinyinCharacter(char ch) {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<char>(ch - 'A' + 'a');
    }
    return ch;
}

bool IsRawPinyinCharacter(char ch) {
    return (ch >= 'a' && ch <= 'z') || ch == ';';
}

bool IsLiteralVModeCharacter(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9');
}

} // namespace

std::size_t DisplayProjection::displayOffsetForRawCursor(
    std::size_t rawCursor) const {
    if (raw_to_display.empty()) {
        return 0;
    }
    return raw_to_display[std::min(rawCursor, raw_to_display.size() - 1)];
}

void InputSession::setInputMode(
    InputMode mode,
    DoublePinyinScheme scheme) {
    if (m_inputMode == mode && m_doublePinyinScheme == scheme) {
        return;
    }
    m_inputMode = mode;
    m_doublePinyinScheme = scheme;
    Touch();
}

bool InputSession::insert(char ch, bool preserveCase) {
    if (ch == '\'') {
        return insertBoundary();
    }

    if (!preserveCase) ch = NormalizePinyinCharacter(ch);
    const bool allowed = preserveCase
        ? IsLiteralVModeCharacter(ch)
        : IsRawPinyinCharacter(ch);
    if (!allowed) {
        return false;
    }

    MigrateBoundariesForInsert(m_rawCursor);
    m_rawInput.insert(m_rawInput.begin() + static_cast<std::ptrdiff_t>(m_rawCursor), ch);
    ++m_rawCursor;
    Touch();
    return true;
}

bool InputSession::insertBoundary() {
    if (m_rawCursor == 0 || m_rawCursor >= m_rawInput.size()) {
        return false;
    }

    const auto it = m_explicitBoundaries.find(m_rawCursor);
    if (it == m_explicitBoundaries.end()) {
        m_explicitBoundaries.insert(m_rawCursor);
    } else {
        m_explicitBoundaries.erase(it);
    }
    Touch();
    return true;
}

bool InputSession::backspace() {
    if (m_rawCursor == 0) {
        return false;
    }

    const std::size_t removedPosition = m_rawCursor - 1;
    MigrateBoundariesForBackspace(removedPosition);
    m_rawInput.erase(removedPosition, 1);
    --m_rawCursor;
    Touch();
    return true;
}

bool InputSession::deleteForward() {
    if (m_rawCursor >= m_rawInput.size()) {
        return false;
    }

    const std::size_t removedPosition = m_rawCursor;
    MigrateBoundariesForDeleteForward(removedPosition);
    m_rawInput.erase(removedPosition, 1);
    Touch();
    return true;
}

bool InputSession::moveLeft() {
    if (m_rawCursor == 0) {
        return false;
    }
    --m_rawCursor;
    Touch();
    return true;
}

bool InputSession::moveRight() {
    if (m_rawCursor >= m_rawInput.size()) {
        return false;
    }
    ++m_rawCursor;
    Touch();
    return true;
}

void InputSession::clear() {
    if (m_rawInput.empty() && m_rawCursor == 0 && m_explicitBoundaries.empty() &&
        m_context_state.confirmed_segments.empty()) {
        return;
    }
    m_rawInput.clear();
    m_rawCursor = 0;
    m_explicitBoundaries.clear();
    m_context_state = ContextState{};
    Touch();
}

bool InputSession::clearPending() {
    if (m_rawInput.empty() && m_rawCursor == 0 && m_explicitBoundaries.empty()) {
        return false;
    }
    m_rawInput.clear();
    m_rawCursor = 0;
    m_explicitBoundaries.clear();
    m_context_state.continuation_hints.clear();
    m_context_state.continuation_raw_key.clear();
    Touch();
    return true;
}

bool InputSession::applyPartialCommit(
    std::size_t consumed_raw_end,
    const std::string& confirmed_text,
    const std::string& lookup_key,
    const std::unordered_map<std::string, double>& continuation_hints) {
    if (consumed_raw_end == 0 || consumed_raw_end > m_rawInput.size() ||
        confirmed_text.empty()) {
        return false;
    }

    m_rawInput.erase(0, consumed_raw_end);

    std::set<std::size_t> migrated;
    for (std::size_t boundary : m_explicitBoundaries) {
        if (boundary <= consumed_raw_end) {
            continue;
        }
        const std::size_t next = boundary - consumed_raw_end;
        if (next > 0 && next < m_rawInput.size()) {
            migrated.insert(next);
        }
    }
    m_explicitBoundaries = std::move(migrated);
    m_rawCursor = m_rawInput.size();

    ConfirmedSegment segment;
    segment.text = confirmed_text;
    segment.lookup_key = lookup_key;
    m_context_state.confirmed_segments.push_back(std::move(segment));
    m_context_state.confirmed_text += confirmed_text;
    m_context_state.continuation_raw_key = m_rawInput;
    for (const auto& hint : continuation_hints) {
        auto& current = m_context_state.continuation_hints[hint.first];
        current = (std::max)(current, hint.second);
    }

    ++m_commit_generation;
    Touch();
    return true;
}

void InputSession::replaceRawInputForTest(
    const std::string& input,
    std::size_t cursor,
    bool preserveCase) {
    m_rawInput.clear();
    m_rawInput.reserve(input.size());
    m_explicitBoundaries.clear();

    for (char ch : input) {
        if (ch == '\'') {
            if (!m_rawInput.empty()) {
                m_explicitBoundaries.insert(m_rawInput.size());
            }
            continue;
        }
        if (!preserveCase) ch = NormalizePinyinCharacter(ch);
        if (ch != '\0') {
            m_rawInput.push_back(ch);
        }
    }

    for (auto it = m_explicitBoundaries.begin(); it != m_explicitBoundaries.end();) {
        if (*it == 0 || *it >= m_rawInput.size()) {
            it = m_explicitBoundaries.erase(it);
        } else {
            ++it;
        }
    }

    m_rawCursor = std::min(cursor, m_rawInput.size());
    Touch();
}

std::string InputSession::encodeWithExplicitBoundaries() const {
    std::string encoded;
    encoded.reserve(m_rawInput.size() + m_explicitBoundaries.size());
    for (std::size_t i = 0; i < m_rawInput.size(); ++i) {
        if (i > 0 && m_explicitBoundaries.find(i) != m_explicitBoundaries.end()) {
            encoded.push_back('\'');
        }
        encoded.push_back(m_rawInput[i]);
    }
    return encoded;
}

void InputSession::Touch() {
    ++m_generation;
    RebuildProjection();
}

void InputSession::MigrateBoundariesForInsert(std::size_t position) {
    const std::size_t newRawSize = m_rawInput.size() + 1;
    std::set<std::size_t> migrated;
    for (std::size_t boundary : m_explicitBoundaries) {
        const std::size_t next = boundary >= position ? boundary + 1 : boundary;
        if (next > 0 && next < newRawSize) {
            migrated.insert(next);
        }
    }
    m_explicitBoundaries = std::move(migrated);
}

void InputSession::MigrateBoundariesForBackspace(std::size_t removedPosition) {
    const std::size_t newRawSize = m_rawInput.size() - 1;
    std::set<std::size_t> migrated;
    for (std::size_t boundary : m_explicitBoundaries) {
        const std::size_t next =
            boundary > removedPosition ? boundary - 1 : boundary;
        if (next > 0 && next < newRawSize) {
            migrated.insert(next);
        }
    }
    m_explicitBoundaries = std::move(migrated);
}

void InputSession::MigrateBoundariesForDeleteForward(std::size_t removedPosition) {
    const std::size_t newRawSize = m_rawInput.size() - 1;
    std::set<std::size_t> migrated;
    for (std::size_t boundary : m_explicitBoundaries) {
        const std::size_t next =
            boundary > removedPosition ? boundary - 1 : boundary;
        if (next > 0 && next < newRawSize) {
            migrated.insert(next);
        }
    }
    m_explicitBoundaries = std::move(migrated);
}

void InputSession::RebuildProjection() {
    DisplayProjection next;
    next.raw_to_display.assign(m_rawInput.size() + 1, 0);

    std::set<std::size_t> cuts;
    for (std::size_t boundary : m_explicitBoundaries) {
        if (boundary > 0 && boundary < m_rawInput.size()) {
            cuts.insert(boundary);
        }
    }

    if (m_inputMode == InputMode::FullPinyin) {
        std::vector<std::size_t> chunkStarts;
        chunkStarts.reserve(cuts.size() + 1);
        chunkStarts.push_back(0);
        chunkStarts.insert(chunkStarts.end(), cuts.begin(), cuts.end());

        for (std::size_t chunkIndex = 0; chunkIndex < chunkStarts.size(); ++chunkIndex) {
            const std::size_t begin = chunkStarts[chunkIndex];
            const std::size_t end =
                chunkIndex + 1 < chunkStarts.size()
                    ? chunkStarts[chunkIndex + 1]
                    : m_rawInput.size();
            if (begin >= end) {
                continue;
            }

            const std::string_view chunk(m_rawInput.data() + begin, end - begin);
            for (const auto& segment : pinyin_syllables::Segment(chunk)) {
                const std::size_t cut = begin + segment.end;
                if (cut > 0 && cut < m_rawInput.size()) {
                    cuts.insert(cut);
                }
            }
        }
    }

    next.text.reserve(m_rawInput.size() + cuts.size());
    for (std::size_t i = 0; i < m_rawInput.size(); ++i) {
        if (i > 0 && cuts.find(i) != cuts.end()) {
            next.text.push_back('\'');
        }
        next.raw_to_display[i] = next.text.size();
        next.text.push_back(m_rawInput[i]);
        next.raw_to_display[i + 1] = next.text.size();
    }

    std::vector<std::size_t> segmentBounds;
    segmentBounds.reserve(cuts.size() + 2);
    segmentBounds.push_back(0);
    segmentBounds.insert(segmentBounds.end(), cuts.begin(), cuts.end());
    if (m_rawInput.empty() || segmentBounds.back() != m_rawInput.size()) {
        segmentBounds.push_back(m_rawInput.size());
    }

    for (std::size_t i = 0; i + 1 < segmentBounds.size(); ++i) {
        const std::size_t begin = segmentBounds[i];
        const std::size_t end = segmentBounds[i + 1];
        if (begin >= end) {
            continue;
        }

        DisplaySegment segment;
        segment.raw_begin = begin;
        segment.raw_end = end;
        segment.text = m_rawInput.substr(begin, end - begin);
        segment.display_begin = next.raw_to_display[begin];
        segment.display_end = segment.display_begin + segment.text.size();
        segment.complete =
            m_inputMode == InputMode::FullPinyin &&
            pinyin_syllables::IsSyllable(segment.text);
        segment.explicit_boundary_before =
            begin > 0 && m_explicitBoundaries.find(begin) != m_explicitBoundaries.end();
        next.segments.push_back(std::move(segment));
    }

    next.cursor_offset = next.displayOffsetForRawCursor(m_rawCursor);
    m_projection = std::move(next);
}
