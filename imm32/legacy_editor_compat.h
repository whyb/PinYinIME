#pragma once

namespace pinyin_imm32 {

// Applies narrowly-scoped in-process compatibility fixes for legacy
// self-drawn edit controls that disable IME association or mix character
// indices with UTF-8 byte offsets. Files on disk are never modified.
void EnsureLegacyEditorCompatibility();

// Repairs a self-drawn edit control that was created before this IMM32 IME
// was selected, and restores focus association if that control is already
// focused. Safe to call repeatedly on the host UI thread.
void RepairLegacyEditorIfPresent();

} // namespace pinyin_imm32
