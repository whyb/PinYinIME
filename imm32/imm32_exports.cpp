// imm32/imm32_exports.cpp - exported traditional IMM32 IME ABI.
//
// All signatures are deliberately taken from the current Windows SDK
// immdev.h declarations. This module is a standalone x86 IME; it does not
// export COM/TSF entry points and is not PinyinIMETSF32.dll.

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

HINSTANCE g_hDllInst = nullptr;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID /*reserved*/) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hDllInst = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

extern "C" {

BOOL WINAPI ImeInquire(LPIMEINFO info, LPTSTR uiClass, DWORD systemInfoFlags) {
    (void)systemInfoFlags;
    if (!info || !uiClass) return FALSE;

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
    if (!himc || !keyState) return FALSE;
    return pinyin_imm32::Imm32Manager::Instance().WantsKey(
               himc, vKey, lKeyData, keyState)
               ? TRUE
               : FALSE;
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
    return pinyin_imm32::Imm32Manager::Instance().Notify(
               himc, action, index, value)
               ? TRUE
               : FALSE;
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