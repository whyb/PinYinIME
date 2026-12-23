#pragma once
// imm32/imm32_composition.h - Unicode COMPOSITIONSTRING writer for the
// traditional IMM32 backend. All HIMC access goes through ImmLockIMC/IMCC.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <imm.h>
#include <immdev.h>

#include <cstddef>
#include <string>
#include <vector>

namespace pinyin_imm32 {

constexpr UINT kCandidateListIndex = 0;
constexpr DWORD kCandidateListMask = 1u << kCandidateListIndex;

struct CompositionState {
    std::wstring composition_text;
    // Cursor position and clause values are UTF-16 code-unit offsets for an
    // IME_PROP_UNICODE text service.
    std::size_t cursor_position = 0;
    std::vector<BYTE> attributes;
    std::vector<DWORD> clauses;
    std::wstring result_text;
    std::vector<DWORD> result_clauses;
    bool active = false;
};

// Writes a complete Unicode COMPOSITIONSTRING into HIMC::hCompStr. String
// length fields are UTF-16 code-unit counts for IME_PROP_UNICODE (matching
// Windows IMM32/Weasel); all offsets are byte offsets from the start of
// COMPOSITIONSTRING. Attribute lengths and clause lengths are byte counts.
bool WriteComposition(HIMC himc, const CompositionState& state);

// Replaces hCompStr with an empty composition (no result string).
bool ClearCompositionBuffer(HIMC himc);

// Releases the IMC composition buffer entirely (used on IME unselect/destroy).
void DestroyCompositionBuffer(HIMC himc);

} // namespace pinyin_imm32