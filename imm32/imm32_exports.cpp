// imm32/imm32_exports.cpp - exported traditional IMM32 IME ABI.
//
// All signatures are deliberately taken from the current Windows SDK
// immdev.h declarations. This module is a standalone x86 IME; it does not
// export COM/TSF entry points and is not a PinyinIMETSF TSF DLL.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <imm.h>
#include <immdev.h>

#include <cstring>
#include <cwchar>

#include "../shared/utf_utils.h"
#include "imm32_context.h"
#include "imm32_ime.h"
#include "imm32_trace.h"
#include "legacy_editor_compat.h"

HINSTANCE g_hDllInst = nullptr;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID /*reserved*/) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hDllInst = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

namespace {

LRESULT CALLBACK Imm32UiWindowProc(HWND hwnd, UINT message, WPARAM wParam,
                                   LPARAM lParam) {
    // PinyinIME provides composition and candidate data through HIMC buffers;
    // this window class only exists because Windows' IMM32 loader requires a
    // registered UI class with at least two pointer-sized extra bytes.
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

bool EnsureImm32UiClassRegistered() {
    if (!g_hDllInst) return false;
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = Imm32UiWindowProc;
    windowClass.hInstance = g_hDllInst;
    windowClass.lpszClassName = pinyin_imm32::kImm32UiClassName;
    windowClass.cbWndExtra = static_cast<int>(2 * sizeof(LONG_PTR));
    if (RegisterClassW(&windowClass) != 0) return true;
    const DWORD error = GetLastError();
    if (error == ERROR_CLASS_ALREADY_EXISTS) return true;
    pinyin_imm32::Imm32Trace("RegisterClassW(%ls) failed err=%lu",
                             pinyin_imm32::kImm32UiClassName, error);
    return false;
}

} // namespace

extern "C" {

BOOL WINAPI ImeInquire(LPIMEINFO info, LPTSTR uiClass, DWORD systemInfoFlags) {
    (void)systemInfoFlags;
    if (!info || !uiClass) return FALSE;
    if (!EnsureImm32UiClassRegistered()) return FALSE;
    pinyin_imm32::EnsureLegacyEditorCompatibility();
    pinyin_imm32::RepairLegacyEditorIfPresent();

    std::memset(info, 0, sizeof(*info));
    info->dwPrivateDataSize = 0;
    info->fdwProperty = IME_PROP_UNICODE;
    info->fdwConversionCaps = IME_CMODE_NATIVE | IME_CMODE_FULLSHAPE;
    info->fdwSentenceCaps = IME_SMODE_NONE;
    info->fdwUICaps = 0;
    info->fdwSCSCaps = 0;
    info->fdwSelectCaps = SELECT_CAP_CONVERSION;
    wcscpy_s(uiClass, IME_UI_CLASS_NAME_SIZE, pinyin_imm32::kImm32UiClassName);
    pinyin_imm32::Imm32Trace("IMM32 ImeInquire property=0x%08lX class=%ls",
               static_cast<unsigned long>(info->fdwProperty), uiClass);
    return TRUE;
}

BOOL WINAPI ImeConfigure(HKL /*hkl*/, HWND /*hwnd*/, DWORD /*mode*/,
                         LPVOID /*data*/) {
    // Configuration is owned by PinyinIME.exe, not by the IME DLL.
    return FALSE;
}

DWORD WINAPI ImeConversionList(HIMC /*himc*/, LPCTSTR /*source*/,
                               LPCANDIDATELIST /*dest*/, DWORD /*bufLen*/,
                               UINT /*flag*/) {
    return 0;
}

BOOL WINAPI ImeDestroy(UINT force) {
    (void)force;
    pinyin_imm32::Imm32Manager::Instance().ShutdownAll();
    pinyin_imm32::Imm32Trace("IMM32 ImeDestroy");
    return TRUE;
}

LRESULT WINAPI ImeEscape(HIMC /*himc*/, UINT subFunc, LPVOID data) {
    if (subFunc == IME_ESC_IME_NAME && data != nullptr) {
        wcscpy_s(static_cast<wchar_t*>(data), IME_ESC_STRING_BUFFER_SIZE,
                 pinyin_imm32::kImm32ImeDescription);
        return TRUE;
    }
    return 0;
}

BOOL WINAPI ImeProcessKey(HIMC himc, UINT vKey, LPARAM lKeyData,
                          CONST LPBYTE keyState) {
    if (!himc || !keyState) {
        pinyin_imm32::Imm32Trace(
            "IMM32 ImeProcessKey rejected himc=%p keyState=%p vk=0x%02X",
            himc, keyState, static_cast<unsigned>(vKey));
        return FALSE;
    }
    const bool wants = pinyin_imm32::Imm32Manager::Instance().WantsKey(
        himc, vKey, lKeyData, keyState);
    pinyin_imm32::Imm32Trace(
        "IMM32 ImeProcessKey himc=%p vk=0x%02X lParam=0x%08lX -> %d",
        himc, static_cast<unsigned>(vKey), static_cast<unsigned long>(lKeyData),
        wants ? 1 : 0);
    return wants ? TRUE : FALSE;
}

BOOL WINAPI ImeSelect(HIMC himc, BOOL select) {
    if (!himc) return FALSE;
    return pinyin_imm32::Imm32Manager::Instance().Select(
               himc, select != FALSE)
               ? TRUE
               : FALSE;
}

BOOL WINAPI ImeSetActiveContext(HIMC himc, BOOL focus) {
    if (!himc) return focus ? FALSE : TRUE;
    return pinyin_imm32::Imm32Manager::Instance().SetActiveContext(
               himc, focus != FALSE)
               ? TRUE
               : FALSE;
}

UINT WINAPI ImeToAsciiEx(UINT vKey, UINT scanCode, CONST LPBYTE keyState,
                         LPTRANSMSGLIST transBuf, UINT fuState, HIMC himc) {
    if (!himc || !transBuf || !keyState) return 0;
    return pinyin_imm32::Imm32Manager::Instance().TranslateKey(
        vKey, scanCode, keyState, transBuf, fuState, himc);
}

BOOL WINAPI NotifyIME(HIMC himc, DWORD action, DWORD index, DWORD value) {
    if (!himc) return FALSE;
    const bool result = pinyin_imm32::Imm32Manager::Instance().Notify(
        himc, action, index, value);
    pinyin_imm32::Imm32Trace(
        "IMM32 NotifyIME himc=%p action=0x%lX index=0x%lX value=0x%lX -> %d",
        himc, static_cast<unsigned long>(action),
        static_cast<unsigned long>(index), static_cast<unsigned long>(value),
        result ? 1 : 0);
    return result ? TRUE : FALSE;
}

BOOL WINAPI ImeRegisterWord(LPCTSTR /*reading*/, DWORD /*style*/,
                            LPCTSTR /*word*/) {
    return FALSE;
}

BOOL WINAPI ImeUnregisterWord(LPCTSTR /*reading*/, DWORD /*style*/,
                              LPCTSTR /*word*/) {
    return FALSE;
}

UINT WINAPI ImeGetRegisterWordStyle(UINT /*item*/, LPSTYLEBUF /*style*/) {
    return 0;
}

UINT WINAPI ImeEnumRegisterWord(REGISTERWORDENUMPROC /*callback*/,
                                LPCTSTR /*reading*/, DWORD /*style*/,
                                LPCTSTR /*word*/, LPVOID /*data*/) {
    return 0;
}

BOOL WINAPI ImeSetCompositionString(HIMC himc, DWORD index, LPVOID comp,
                                    DWORD compLen, LPVOID read,
                                    DWORD readLen) {
    if (!himc) return FALSE;
    return pinyin_imm32::Imm32Manager::Instance().SetCompositionString(
               himc, index, comp, compLen, read, readLen)
               ? TRUE
               : FALSE;
}


// Not declared in the public immdev.h yet, but loaded by Windows/Wine IMM32
// for the optional IME context menu. PinyinIME has no native IME menu.
DWORD WINAPI ImeGetImeMenuItems(HIMC /*himc*/, DWORD /*flags*/,
                                DWORD /*type*/, LPIMEMENUITEMINFOW /*parent*/,
                                LPIMEMENUITEMINFOW /*items*/, DWORD /*size*/) {
    return 0;
}

} // extern "C"
