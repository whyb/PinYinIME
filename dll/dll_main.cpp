// dll/dll_main.cpp — PinyinIMETSF*.dll COM 入口
// 实现: DllMain, DllRegisterServer, DllUnregisterServer, DllGetClassObject, DllCanUnloadNow
#include <windows.h>
#include <new>
#include "../shared/tsf_guids.h"
#include "../shared/tsf_registration.h"
#include "text_service.h"  // CPinyinTextService 完整定义 (class_factory 需要)
#include "class_factory.h"

HINSTANCE g_hDllInst = nullptr;
LONG g_cDllRef = 0;

// 全局引擎指针 (供候选窗口访问)
class PinyinEngine;
PinyinEngine* g_pSharedEngine = nullptr;

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hDllInst = hInst;
        DisableThreadLibraryCalls(hInst);
    }
    return TRUE;
}

// ── DllRegisterServer: COM + 当前位宽 TSF Profile/Category 自包含注册 ──
// 由 64 位 regsvr32/PinyinIME.exe 调用时写入 64 位视图；由
// SysWOW64\regsvr32.exe 调用时写入 WOW6432Node 和 32 位 CTF 视图。
STDAPI DllRegisterServer() {
    const std::wstring dllPath = pinyin_tsf::GetModuleFilePath(g_hDllInst);
    if (dllPath.empty()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    return pinyin_tsf::RegisterTextServiceSelf(dllPath.c_str());
}

// ── DllUnregisterServer: 注销当前位宽的 CTF Profile/Category 与 COM 类 ──
STDAPI DllUnregisterServer() {
    return pinyin_tsf::UnregisterTextServiceSelf();
}

// ── DllCanUnloadNow ──
STDAPI DllCanUnloadNow() {
    return (InterlockedCompareExchange(&g_cDllRef, 0, 0) == 0) ? S_OK : S_FALSE;
}

// ── DllGetClassObject: 创建类工厂 ──
STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (ppv == nullptr) return E_POINTER;
    *ppv = nullptr;

    if (rclsid != CLSID_PinyinIME)
        return CLASS_E_CLASSNOTAVAILABLE;

    CPinyinClassFactory* pFactory = new (std::nothrow) CPinyinClassFactory();
    if (!pFactory) return E_OUTOFMEMORY;

    HRESULT hr = pFactory->QueryInterface(riid, ppv);
    pFactory->Release();
    return hr;
}
