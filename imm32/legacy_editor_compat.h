#pragma once

namespace pinyin_imm32 {

// Applies narrowly-scoped in-process compatibility fixes for legacy
// self-drawn edit controls that disable IME association or mix character
// indices with UTF-8 byte offsets. Files on disk are never modified.
void EnsureLegacyEditorCompatibility();

} // namespace pinyin_imm32
