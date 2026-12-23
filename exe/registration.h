// exe/registration.h — dual-bitness TSF/COM registration orchestration.
#pragma once

#include <windows.h>
#include <string>

#include "../shared/runtime_paths.h"
#include "../shared/tsf_registration.h"

struct TsfRegistrationResult {
    HRESULT x64 = S_OK;
    HRESULT x86 = S_OK;
    HRESULT legacy = S_OK;
};

namespace pinyin_registration_detail {

inline bool FileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

} // namespace pinyin_registration_detail

// Register the x64 DLL in-process (DllRegisterServer now owns COM + TSF
// profile/category registration) and the x86 DLL through the 32-bit regsvr32
// host. Both registry views are verified before reporting success.
inline TsfRegistrationResult RegisterTsfInstallation(
    const std::wstring& installDirectory) {
    TsfRegistrationResult result;
    const std::wstring dll64 = pinyin_paths::JoinPath(
        installDirectory, pinyin_tsf::kDllName64);
    const std::wstring dll32 = pinyin_paths::JoinPath(
        installDirectory, pinyin_tsf::kDllName32);
    const std::wstring ime32 = pinyin_paths::JoinPath(
        installDirectory, pinyin_tsf::kLegacyImeFileName);

    if (!pinyin_registration_detail::FileExists(dll64)) {
        result.x64 = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    } else {
        result.x64 = pinyin_tsf::InvokeDllRegisterServer(dll64);
        if (SUCCEEDED(result.x64)) {
            result.x64 = pinyin_tsf::VerifyTsfRegistrationInView(dll64, false);
        }
    }

    if (!pinyin_registration_detail::FileExists(dll32)) {
        result.x86 = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    } else {
        result.x86 = pinyin_tsf::InvokeSysWow64Regsvr32(dll32, false);
        if (SUCCEEDED(result.x86)) {
            result.x86 = pinyin_tsf::VerifyTsfRegistrationInView(dll32, true);
        }
    }

    if (!pinyin_registration_detail::FileExists(ime32)) {
        result.legacy = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    } else {
        result.legacy = pinyin_tsf::RegisterLegacyIme32(ime32);
        if (SUCCEEDED(result.legacy)) {
            result.legacy = pinyin_tsf::VerifyLegacyIme32(ime32);
        }
    }
    return result;
}

// Unregister both DLLs through their own bitness and then sweep both COM class
// views so stale keys from older single-bitness installs cannot survive.
inline TsfRegistrationResult UnregisterTsfInstallation(
    const std::wstring& installDirectory) {
    TsfRegistrationResult result;
    const std::wstring dll64 = pinyin_paths::JoinPath(
        installDirectory, pinyin_tsf::kDllName64);
    const std::wstring dll32 = pinyin_paths::JoinPath(
        installDirectory, pinyin_tsf::kDllName32);
    const std::wstring ime32 = pinyin_paths::JoinPath(
        installDirectory, pinyin_tsf::kLegacyImeFileName);

    if (pinyin_registration_detail::FileExists(dll64)) {
        result.x64 = pinyin_tsf::InvokeDllUnregisterServer(dll64);
    } else {
        const HRESULT cleanup = pinyin_tsf::UnregisterTextServiceSelf();
        result.x64 = SUCCEEDED(cleanup) ? S_FALSE : cleanup;
    }

    if (pinyin_registration_detail::FileExists(dll32)) {
        result.x86 = pinyin_tsf::InvokeSysWow64Regsvr32(dll32, true);
    } else {
        result.x86 = S_FALSE;
    }

    const HRESULT clean64 = pinyin_tsf::UnregisterComServerClassInView(false);
    if (FAILED(clean64) && SUCCEEDED(result.x64)) result.x64 = clean64;
    const HRESULT clean32 = pinyin_tsf::UnregisterComServerClassInView(true);
    if (FAILED(clean32) && SUCCEEDED(result.x86)) result.x86 = clean32;
    result.legacy = pinyin_tsf::UnregisterLegacyIme32(ime32);
    return result;
}

// Compatibility wrappers for callers that still manage one bitness directly.
inline HRESULT RegisterTSFProfile(const wchar_t* dllPath) {
    return pinyin_tsf::RegisterTsfProfileAndCategories(dllPath);
}

inline HRESULT RegisterComServer(const wchar_t* dllPath) {
    if (dllPath == nullptr || *dllPath == L'\0') return E_INVALIDARG;
    return pinyin_tsf::InvokeDllRegisterServer(dllPath);
}

inline HRESULT UnregisterComServer(const wchar_t* dllPath) {
    if (dllPath == nullptr || *dllPath == L'\0') return E_INVALIDARG;
    return pinyin_tsf::InvokeDllUnregisterServer(dllPath);
}

inline HRESULT UnregisterTSFProfile() {
    return pinyin_tsf::UnregisterTsfProfileAndCategories();
}
