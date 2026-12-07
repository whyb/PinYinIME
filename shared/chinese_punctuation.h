#pragma once
// Shared Chinese punctuation mapping for the TSF key handler.
// Keep this header UI-free so the mapping can be regression-tested directly.
#include <windows.h>

struct ChinesePunctuationChoice {
    const wchar_t* text = nullptr;
    bool toggleDoubleQuote = false;
    bool toggleSingleQuote = false;

    explicit operator bool() const { return text != nullptr; }
};

inline const wchar_t* ChinesePunctuationBase(DWORD vk, bool shift) {
    struct Mapping {
        DWORD vk;
        bool shift;
        const wchar_t* text;
    };

    static constexpr Mapping mappings[] = {
        {VK_OEM_1,     false, L"\xFF1B"},             // ; -> ；
        {VK_OEM_1,     true,  L"\xFF1A"},             // : -> ：
        {VK_OEM_2,     false, L"\x3001"},             // / -> 、
        {VK_OEM_2,     true,  L"\xFF1F"},             // ? -> ？
        {VK_OEM_3,     false, L"\x00B7"},             // ` -> ·
        {VK_OEM_3,     true,  L"\xFF5E"},             // ~ -> ～
        {VK_OEM_4,     false, L"\x3010"},             // [ -> 【
        {VK_OEM_4,     true,  L"\xFF5B"},             // { -> ｛
        {VK_OEM_5,     false, L"\x3001"},             // \ -> 、
        {VK_OEM_5,     true,  L"\xFF5C"},             // | -> ｜
        {VK_OEM_6,     false, L"\x3011"},             // ] -> 】
        {VK_OEM_6,     true,  L"\xFF5D"},             // } -> ｝
        {VK_OEM_102,   false, L"\x3001"},             // ISO extra key -> 、
        {VK_OEM_102,   true,  L"\xFF5C"},             // ISO extra key + Shift -> ｜
        {VK_OEM_COMMA, false, L"\xFF0C"},             // , -> ，
        {VK_OEM_COMMA, true,  L"\x300A"},             // < -> 《
        {VK_OEM_PERIOD, false,L"\x3002"},             // . -> 。
        {VK_OEM_PERIOD, true, L"\x300B"},             // > -> 》
        {VK_OEM_MINUS, false, L"\xFF0D"},             // - -> －
        {VK_OEM_MINUS, true,  L"\x2014\x2014"},       // _ -> ——
        {VK_OEM_PLUS,  false, L"\xFF1D"},             // = -> ＝
        {VK_OEM_PLUS,  true,  L"\xFF0B"},             // + -> ＋
        {'0',          true,  L"\xFF09"},             // ) -> ）
        {'1',          true,  L"\xFF01"},             // ! -> ！
        {'2',          true,  L"\xFF20"},             // @ -> ＠
        {'3',          true,  L"\xFF03"},             // # -> ＃
        {'4',          true,  L"\xFFE5"},             // $ -> ￥
        {'5',          true,  L"\xFF05"},             // % -> ％
        {'6',          true,  L"\x2026\x2026"},       // ^ -> ……
        {'7',          true,  L"\xFF06"},             // & -> ＆
        {'8',          true,  L"\xFF0A"},             // * -> ＊
        {'9',          true,  L"\xFF08"},             // ( -> （
    };

    for (const Mapping& mapping : mappings) {
        if (mapping.vk == vk && mapping.shift == shift) return mapping.text;
    }
    return nullptr;
}

inline ChinesePunctuationChoice ResolveChinesePunctuation(
    DWORD vk, bool shift, bool nextDoubleQuoteOpen, bool nextSingleQuoteOpen) {
    ChinesePunctuationChoice choice;

    // Quote keys are stateful: each press alternates opening and closing marks.
    if (vk == VK_OEM_7) {
        if (shift) {
            choice.text = nextDoubleQuoteOpen ? L"\x201C" : L"\x201D";
            choice.toggleDoubleQuote = true;
        } else {
            choice.text = nextSingleQuoteOpen ? L"\x2018" : L"\x2019";
            choice.toggleSingleQuote = true;
        }
        return choice;
    }

    choice.text = ChinesePunctuationBase(vk, shift);
    return choice;
}

inline bool ShouldUseChinesePunctuation(
    bool chineseMode, bool capsLock, bool settingEnabled) {
    // Caps Lock is the visual/logical "A" mode even if the TSF conversion
    // compartment still remembers the previous Chinese state.
    return chineseMode && !capsLock && settingEnabled;
}

inline bool HasChinesePunctuation(DWORD vk, bool shift) {
    return ResolveChinesePunctuation(vk, shift, true, true).text != nullptr;
}
