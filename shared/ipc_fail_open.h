#pragma once
// shared/ipc_fail_open.h - pure key policy for dictionary-service fail-open.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "chinese_punctuation.h"

namespace pinyin_ipc {

inline bool IsChinesePunctuationVirtualKey(DWORD vk) {
    return vk == VK_OEM_1 || vk == VK_OEM_2 || vk == VK_OEM_3 ||
           vk == VK_OEM_4 || vk == VK_OEM_5 || vk == VK_OEM_6 ||
           vk == VK_OEM_7 || vk == VK_OEM_COMMA || vk == VK_OEM_PERIOD ||
           vk == VK_OEM_MINUS || vk == VK_OEM_PLUS || vk == VK_OEM_102;
}

inline bool ShouldFailOpenTextInput(DWORD vk,
                                    bool shiftDown,
                                    bool capsLock,
                                    bool chineseMode,
                                    bool ctrlDown,
                                    bool altDown,
                                    bool winDown,
                                    bool vModeOwnsKey,
                                    bool chinesePunctuationEnabled,
                                    bool serviceReady) {
    if (!chineseMode || ctrlDown || altDown || winDown || vModeOwnsKey ||
        serviceReady) {
        return false;
    }
    if (!shiftDown && !capsLock && vk >= 'A' && vk <= 'Z') return true;
    if (!chinesePunctuationEnabled) return false;
    if (!shiftDown && IsChinesePunctuationVirtualKey(vk)) return true;
    if (shiftDown && vk >= '0' && vk <= '9') return true;
    return shiftDown && HasChinesePunctuation(vk, true);
}

}  // namespace pinyin_ipc
