#pragma once
// imm32/imm32_ime.h - shared process resources for PinyinIMEIMMx86.ime.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

#include "../dll/opencc_converter.h"
#include "../dll/smart_candidate_decorator.h"
#include "../dll/symbols_v_repository.h"
#include "../shared/pinyin_typo_map.h"

extern HINSTANCE g_hDllInst;

namespace pinyin_imm32 {

inline constexpr wchar_t kImm32UiClassName[] = L"PinyinIMEIme";
inline constexpr wchar_t kImm32ImeDescription[] = L"极简拼音输入法 (IMM32)";

// Read-only per-process resources. They are initialized once and intentionally
// leaked so process teardown never runs OpenCC/STL destructors under loader
// lock. Per-HIMC PinyinEngine/DictClient/IpcClient instances are independent.
struct Imm32SharedResources {
    OpenCCConverter opencc;
    SymbolsVRepository symbols_v;
    SmartCandidateDecorator smart_candidates;
    pinyin_typo::PinyinTypoMap typo_map;
    std::wstring resource_directory;
    bool initialized = false;
};

Imm32SharedResources& SharedResources();
std::wstring ResolveResourceDirectory();
void PrewarmConversion(ChineseConversion conversion);

} // namespace pinyin_imm32