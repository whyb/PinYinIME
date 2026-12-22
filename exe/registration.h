// exe/registration.h — TSF 输入法注册逻辑
// 替换旧的 registerIMEToSystem, 使用 COM + TSF 标准 API
#pragma once
#include <windows.h>
#include <commctrl.h>
#include <msctf.h>
#include <combaseapi.h>
#include "../shared/tsf_guids.h"

// ==================== 工具函数 ====================
// ==================== TSF Profile 注册 (Windows 8+ 现代 API) ====================
inline HRESULT RegisterTSFProfile(const wchar_t* dllPath) {
    // 方案1: 使用 ITfInputProcessorProfileMgr (Windows 8+, 推荐的现代 API)
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool coInit = SUCCEEDED(hr);

    ITfInputProcessorProfileMgr* pProfileMgr = nullptr;
    hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfInputProcessorProfileMgr, (void**)&pProfileMgr);

    if (SUCCEEDED(hr) && pProfileMgr) {
        // 使用 RegisterProfile 一步完成文本服务注册 + 语言配置文件添加
        hr = pProfileMgr->RegisterProfile(
            CLSID_PinyinIME,            // 文本服务 CLSID
            0x0804,                     // zh-CN
            GUID_PinyinProfile,         // Profile GUID
            L"极简拼音输入法",           // 显示名称
            (ULONG)wcslen(L"极简拼音输入法"),
            dllPath,                    // DLL 路径 (图标来源)
            (ULONG)wcslen(dllPath),
            0,                          // 图标索引
            nullptr,                    // 替代键盘布局 (无)
            0,                          // 首选触摸键盘布局
            TRUE,                       // 默认启用 (用户无需手动添加)
            0                           // flags
        );
        pProfileMgr->Release();

        if (SUCCEEDED(hr)) {
            OutputDebugStringA("[PinyinIME] TSF RegisterProfile OK\n");
        } else {
            OutputDebugStringA("[PinyinIME] TSF RegisterProfile FAILED\n");
        }
    } else {
        // 方案2: 回退到传统 ITfInputProcessorProfiles API (Windows 7 兼容)
        OutputDebugStringA("[PinyinIME] ITfInputProcessorProfileMgr not available, using legacy API\n");
        ITfInputProcessorProfiles* pProfiles = nullptr;
        hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
            IID_ITfInputProcessorProfiles, (void**)&pProfiles);
        if (SUCCEEDED(hr) && pProfiles) {
            hr = pProfiles->Register(CLSID_PinyinIME);
            if (SUCCEEDED(hr)) {
                hr = pProfiles->AddLanguageProfile(CLSID_PinyinIME, 0x0804, GUID_PinyinProfile,
                    L"极简拼音输入法", (ULONG)wcslen(L"极简拼音输入法"),
                    dllPath, (ULONG)wcslen(dllPath), 0);
            }
            pProfiles->Release();
        }
    }

    // 注册 TIP 类别 (与 API 方案无关, 始终需要)
    if (SUCCEEDED(hr)) {
        ITfCategoryMgr* pCategoryMgr = nullptr;
        hr = CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
            IID_ITfCategoryMgr, (void**)&pCategoryMgr);
        if (SUCCEEDED(hr) && pCategoryMgr) {
            pCategoryMgr->RegisterCategory(CLSID_PinyinIME,
                GUID_TFCAT_TIP_KEYBOARD, CLSID_PinyinIME);
            pCategoryMgr->RegisterCategory(CLSID_PinyinIME,
                GUID_TFCAT_TIPCAP_SECUREMODE, CLSID_PinyinIME);
            // Windows 8+: 声明对 Windows Store 应用 (沉浸模式) 的兼容性
            pCategoryMgr->RegisterCategory(CLSID_PinyinIME,
                GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT, CLSID_PinyinIME);
            // Windows 8+ Input Indicator / 系统托盘 IME 兼容声明。
            pCategoryMgr->RegisterCategory(CLSID_PinyinIME,
                GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT, CLSID_PinyinIME);
            // 支持 UIElement 模式
            pCategoryMgr->RegisterCategory(CLSID_PinyinIME,
                GUID_TFCAT_TIPCAP_UIELEMENTENABLED, CLSID_PinyinIME);
            // 支持无 COM 激活
            pCategoryMgr->RegisterCategory(CLSID_PinyinIME,
                GUID_TFCAT_TIPCAP_COMLESS, CLSID_PinyinIME);
            // 声明使用 TSF 输入模式 Compartment（中/英状态）
            pCategoryMgr->RegisterCategory(CLSID_PinyinIME,
                GUID_TFCAT_TIPCAP_INPUTMODECOMPARTMENT, CLSID_PinyinIME);
            pCategoryMgr->Release();
        }
    }

    if (coInit) CoUninitialize();
    return hr;
}

// ==================== COM 注册 / 注销 ====================
inline HRESULT RegisterComServer(const wchar_t* dllPath) {
    HMODULE module = LoadLibraryW(dllPath);
    if (!module) return HRESULT_FROM_WIN32(GetLastError());
    using DllRegisterServerFn = HRESULT(STDAPICALLTYPE*)();
    auto registerServer = reinterpret_cast<DllRegisterServerFn>(
        GetProcAddress(module, "DllRegisterServer"));
    HRESULT hr = registerServer ? registerServer() : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    FreeLibrary(module);
    return hr;
}

inline HRESULT UnregisterComServer(const wchar_t* dllPath) {
    HMODULE module = LoadLibraryW(dllPath);
    if (!module) {
        module = LoadLibraryExW(dllPath, nullptr, DONT_RESOLVE_DLL_REFERENCES);
    }
    if (!module) return HRESULT_FROM_WIN32(GetLastError());
    using DllUnregisterServerFn = HRESULT(STDAPICALLTYPE*)();
    auto unregisterServer = reinterpret_cast<DllUnregisterServerFn>(
        GetProcAddress(module, "DllUnregisterServer"));
    HRESULT hr = unregisterServer ? unregisterServer() : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    FreeLibrary(module);
    return hr;
}

// ==================== TSF Profile 注销 ====================
inline HRESULT UnregisterTSFProfile() {
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool coInit = SUCCEEDED(init);
    HRESULT hr = S_OK;

    ITfInputProcessorProfileMgr* profileMgr = nullptr;
    HRESULT create = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr,
        CLSCTX_INPROC_SERVER, IID_ITfInputProcessorProfileMgr,
        reinterpret_cast<void**>(&profileMgr));
    if (SUCCEEDED(create) && profileMgr) {
        profileMgr->UnregisterProfile(CLSID_PinyinIME, 0x0804, GUID_PinyinProfile, 0);
        profileMgr->Release();
    }

    ITfInputProcessorProfiles* profiles = nullptr;
    create = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr,
        CLSCTX_INPROC_SERVER, IID_ITfInputProcessorProfiles,
        reinterpret_cast<void**>(&profiles));
    if (SUCCEEDED(create) && profiles) {
        profiles->RemoveLanguageProfile(CLSID_PinyinIME, 0x0804, GUID_PinyinProfile);
        hr = profiles->Unregister(CLSID_PinyinIME);
        profiles->Release();
    }

    ITfCategoryMgr* categories = nullptr;
    create = CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfCategoryMgr, reinterpret_cast<void**>(&categories));
    if (SUCCEEDED(create) && categories) {
        const GUID* categoryIds[] = {
            &GUID_TFCAT_TIP_KEYBOARD,
            &GUID_TFCAT_TIPCAP_SECUREMODE,
            &GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT,
            &GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT,
            &GUID_TFCAT_TIPCAP_UIELEMENTENABLED,
            &GUID_TFCAT_TIPCAP_COMLESS,
            &GUID_TFCAT_TIPCAP_INPUTMODECOMPARTMENT
        };
        for (const GUID* category : categoryIds) {
            categories->UnregisterCategory(CLSID_PinyinIME, *category, CLSID_PinyinIME);
        }
        categories->Release();
    }

    for (int i = 0; i < 5; ++i) {
        CoFreeUnusedLibrariesEx(0, 0);
        Sleep(100);
    }
    if (coInit) CoUninitialize();
    return hr;
}
