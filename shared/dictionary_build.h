#pragma once
// shared/dictionary_build.h — Single source of truth for dictionary compilation policy.
//
// The dictionary is a phrase lexicon, not a character-only index. Truncating
// phrases to three characters silently removes valid four-character idioms and
// longer words from both dict.bin and the hot-word cache. Keep the compiler's
// natural 16-character limit and invalidate old generated dictionaries whenever
// this policy changes.

#include <string>

inline constexpr int kPinyinDictionaryMaxChars = 16;
inline constexpr int kPinyinDictionaryHotwords = 150000;
inline constexpr wchar_t kPinyinDictionaryRevision[] = L"dict-16-char";

inline std::wstring PinyinDictionaryVersionStamp(const wchar_t* applicationVersion) {
    std::wstring stamp = applicationVersion ? applicationVersion : L"";
    stamp += L"|";
    stamp += kPinyinDictionaryRevision;
    return stamp;
}
