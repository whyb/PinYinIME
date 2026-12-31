#pragma once
// shared/dictionary_version_stamp.h - single source of truth for the dictionary
// manifest stamp shared by the installer and the dictionary service.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <string>

#include "dictionary_build.h"
#include "pinyin_version.h"

namespace pinyin_dict {

inline std::wstring CurrentDictionaryVersionStamp() {
    return PinyinDictionaryVersionStamp(PINYINIME_VERSION);
}

}  // namespace pinyin_dict
