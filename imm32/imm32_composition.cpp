#include "imm32_composition.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace pinyin_imm32 {
namespace {

constexpr std::size_t kMaxBufferBytes = 16u * 1024u * 1024u;

std::size_t AlignUp(std::size_t value, std::size_t alignment) {
    if (alignment <= 1) return value;
    return (value + alignment - 1) & ~(alignment - 1);
}

std::vector<DWORD> SanitizeClauses(
    const std::vector<DWORD>& source, std::size_t textLength) {
    std::vector<DWORD> clauses;
    if (textLength == 0) return clauses;
    const DWORD end = static_cast<DWORD>(std::min<std::size_t>(
        textLength, std::numeric_limits<DWORD>::max()));
    for (DWORD value : source) {
        if (value > end) value = end;
        if (clauses.empty() || value >= clauses.back()) clauses.push_back(value);
    }
    if (clauses.empty() || clauses.front() != 0) clauses.insert(clauses.begin(), 0);
    if (clauses.back() != end) clauses.push_back(end);
    // Keep only a stricly increasing boundary sequence ending at `end`.
    std::vector<DWORD> normalized;
    normalized.reserve(clauses.size());
    for (DWORD value : clauses) {
        if (normalized.empty() || value > normalized.back()) normalized.push_back(value);
    }
    if (normalized.front() != 0) normalized.insert(normalized.begin(), 0);
    if (normalized.back() != end) normalized.push_back(end);
    return normalized;
}

} // namespace

bool WriteComposition(HIMC himc, const CompositionState& state) {
    if (!himc) return false;
    LPINPUTCONTEXT imc = ImmLockIMC(himc);
    if (!imc) return false;

    const std::size_t compChars = state.composition_text.size();
    const std::size_t resultChars = state.result_text.size();
    const std::size_t attrCount = compChars;
    const std::vector<DWORD> compClauses = SanitizeClauses(state.clauses, compChars);
    const std::vector<DWORD> resultClauses =
        SanitizeClauses(state.result_clauses, resultChars);

    std::size_t cursor = state.cursor_position;
    if (cursor > compChars) cursor = compChars;

    std::size_t offset = sizeof(COMPOSITIONSTRING);
    const std::size_t compOffset = AlignUp(offset, sizeof(wchar_t));
    offset = compOffset + compChars * sizeof(wchar_t) +
             (compChars ? sizeof(wchar_t) : 0);
    const std::size_t attrOffset = AlignUp(offset, 1);
    offset = attrOffset + attrCount;
    const std::size_t clauseOffset = AlignUp(offset, sizeof(DWORD));
    offset = clauseOffset + compClauses.size() * sizeof(DWORD);
    const std::size_t resultOffset = AlignUp(offset, sizeof(wchar_t));
    offset = resultOffset + resultChars * sizeof(wchar_t) +
             (resultChars ? sizeof(wchar_t) : 0);
    const std::size_t resultClauseOffset = AlignUp(offset, sizeof(DWORD));
    offset = resultClauseOffset + resultClauses.size() * sizeof(DWORD);
    const std::size_t totalSize = AlignUp(offset, 8);

    if (totalSize > kMaxBufferBytes ||
        totalSize > static_cast<std::size_t>(std::numeric_limits<DWORD>::max())) {
        ImmUnlockIMC(himc);
        return false;
    }

    HIMCC buffer = imc->hCompStr;
    buffer = buffer
        ? ImmReSizeIMCC(buffer, static_cast<DWORD>(totalSize))
        : ImmCreateIMCC(static_cast<DWORD>(totalSize));
    if (!buffer) {
        ImmUnlockIMC(himc);
        return false;
    }
    imc->hCompStr = buffer;

    BYTE* memory = static_cast<BYTE*>(ImmLockIMCC(buffer));
    if (!memory) {
        ImmUnlockIMC(himc);
        return false;
    }
    std::memset(memory, 0, totalSize);

    auto* cs = reinterpret_cast<COMPOSITIONSTRING*>(memory);
    cs->dwSize = static_cast<DWORD>(totalSize);

    // IME_PROP_UNICODE string lengths are counts of WCHARs. Offsets are byte
    // offsets from the start of COMPOSITIONSTRING.
    cs->dwCompStrOffset = static_cast<DWORD>(compOffset);
    cs->dwCompStrLen = static_cast<DWORD>(compChars);
    cs->dwCompReadStrOffset = static_cast<DWORD>(compOffset);
    cs->dwCompReadStrLen = static_cast<DWORD>(compChars);

    cs->dwCompAttrOffset = static_cast<DWORD>(attrOffset);
    cs->dwCompAttrLen = static_cast<DWORD>(attrCount);
    cs->dwCompReadAttrOffset = static_cast<DWORD>(attrOffset);
    cs->dwCompReadAttrLen = static_cast<DWORD>(attrCount);

    cs->dwCompClauseOffset = static_cast<DWORD>(clauseOffset);
    cs->dwCompClauseLen = static_cast<DWORD>(compClauses.size() * sizeof(DWORD));
    cs->dwCompReadClauseOffset = static_cast<DWORD>(clauseOffset);
    cs->dwCompReadClauseLen =
        static_cast<DWORD>(compClauses.size() * sizeof(DWORD));

    cs->dwCursorPos = static_cast<DWORD>(cursor);
    cs->dwDeltaStart = 0;

    cs->dwResultStrOffset = static_cast<DWORD>(resultOffset);
    cs->dwResultStrLen = static_cast<DWORD>(resultChars);
    cs->dwResultReadStrOffset = static_cast<DWORD>(resultOffset);
    cs->dwResultReadStrLen = static_cast<DWORD>(resultChars);

    cs->dwResultClauseOffset = static_cast<DWORD>(resultClauseOffset);
    cs->dwResultClauseLen =
        static_cast<DWORD>(resultClauses.size() * sizeof(DWORD));
    cs->dwResultReadClauseOffset = static_cast<DWORD>(resultClauseOffset);
    cs->dwResultReadClauseLen =
        static_cast<DWORD>(resultClauses.size() * sizeof(DWORD));

    if (compChars > 0) {
        std::memcpy(memory + compOffset, state.composition_text.data(),
                    compChars * sizeof(wchar_t));
        BYTE* attrs = memory + attrOffset;
        if (!state.attributes.empty()) {
            const std::size_t copyCount = std::min(attrCount, state.attributes.size());
            std::memcpy(attrs, state.attributes.data(), copyCount);
            for (std::size_t i = copyCount; i < attrCount; ++i) attrs[i] = ATTR_INPUT;
        } else {
            std::memset(attrs, ATTR_INPUT, attrCount);
        }
    }
    if (!compClauses.empty()) {
        std::memcpy(memory + clauseOffset, compClauses.data(),
                    compClauses.size() * sizeof(DWORD));
    }
    if (resultChars > 0) {
        std::memcpy(memory + resultOffset, state.result_text.data(),
                    resultChars * sizeof(wchar_t));
    }
    if (!resultClauses.empty()) {
        std::memcpy(memory + resultClauseOffset, resultClauses.data(),
                    resultClauses.size() * sizeof(DWORD));
    }

    ImmUnlockIMCC(buffer);
    ImmUnlockIMC(himc);
    return true;
}

bool ClearCompositionBuffer(HIMC himc) {
    return WriteComposition(himc, CompositionState{});
}

void DestroyCompositionBuffer(HIMC himc) {
    if (!himc) return;
    LPINPUTCONTEXT imc = ImmLockIMC(himc);
    if (!imc) return;
    if (imc->hCompStr) {
        ImmDestroyIMCC(imc->hCompStr);
        imc->hCompStr = nullptr;
    }
    ImmUnlockIMC(himc);
}

} // namespace pinyin_imm32