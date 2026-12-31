// exe/registration.h — architecture-aware TSF/COM registration orchestration.
#pragma once

#include <windows.h>
#include <initializer_list>
#include <string>

#include "../shared/runtime_paths.h"
#include "../shared/tsf_registration.h"
#include "../shared/windows_architecture.h"

struct TsfRegistrationResult {
    HRESULT primary = S_OK;
    HRESULT wow32 = S_OK;
    HRESULT legacy = S_OK;
    bool primaryRequired = false;
    bool wow32Required = false;
    bool legacyRequired = false;
};

inline bool TsfRegistrationFailed(const TsfRegistrationResult& result) {
    return (result.primaryRequired && FAILED(result.primary)) ||
           (result.wow32Required && FAILED(result.wow32)) ||
           (result.legacyRequired && FAILED(result.legacy));
}

inline std::wstring TsfRegistrationSummary(const TsfRegistrationResult& result) {
    return L"primary=" + std::to_wstring((unsigned long)result.primary) +
           L", wow32=" + std::to_wstring((unsigned long)result.wow32) +
           L", legacy=" + std::to_wstring((unsigned long)result.legacy);
}

namespace pinyin_registration_detail {

inline bool FileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

inline std::wstring ResolveExisting(
    const std::wstring& installDirectory,
    std::initializer_list<const wchar_t*> names) {
    for (const wchar_t* name : names) {
        const std::wstring path = pinyin_paths::JoinPath(installDirectory, name);
        if (FileExists(path)) return path;
    }
    return {};
}

inline HRESULT RegisterTsfView(const std::wstring& dllPath, bool wow64) {
    if (dllPath.empty() || !FileExists(dllPath)) {
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    HRESULT result = wow64
        ? pinyin_tsf::InvokeSysWow64Regsvr32(dllPath, false)
        : pinyin_tsf::RegisterTextServiceSelf(dllPath.c_str());
    if (SUCCEEDED(result)) {
        result = pinyin_tsf::VerifyTsfRegistrationInView(dllPath, wow64);
    }
    return result;
}

}  // namespace pinyin_registration_detail

// Register only the TSF views applicable to the native Windows architecture:
//   x86 Windows  : x86 DLL in the sole native view
//   x64 Windows  : x64 DLL in the 64-bit view + x86 DLL in the WOW64 view
//   Windows 10   : ARM64 DLL in the 64-bit view + x86 DLL in the WOW64 view
//   Windows 11   : ARM64X hybrid in the shared 64-bit view + x86 WOW64 DLL
inline TsfRegistrationResult RegisterTsfInstallationMachineOnly(
    const std::wstring& installDirectory) {
    TsfRegistrationResult result;
    const auto& platform = pinyin_platform::CurrentPlatform();
    const std::wstring ime = pinyin_registration_detail::ResolveExisting(
        installDirectory, {pinyin_platform::kImeX86, pinyin_platform::kLegacyIme32});
    result.legacyRequired = false;

    if (platform.native_architecture == pinyin_platform::Architecture::X86) {
        const std::wstring dll = pinyin_registration_detail::ResolveExisting(
            installDirectory,
            {pinyin_platform::kTsfDllX86, pinyin_platform::kLegacyTsfDll32});
        result.primaryRequired = true;
        result.primary = pinyin_registration_detail::RegisterTsfView(dll, false);
        result.wow32 = S_FALSE;
    } else {
        const std::wstring primaryDll = pinyin_paths::JoinPath(
            installDirectory, pinyin_platform::PrimaryTsfDllName(platform));
        const std::wstring x86Dll = pinyin_registration_detail::ResolveExisting(
            installDirectory,
            {pinyin_platform::kTsfDllX86, pinyin_platform::kLegacyTsfDll32});
        result.primaryRequired = true;
        result.wow32Required = true;
        result.primary = pinyin_registration_detail::RegisterTsfView(primaryDll, false);
        result.wow32 = pinyin_registration_detail::RegisterTsfView(x86Dll, true);
    }

    if (ime.empty()) {
        result.legacy = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    } else {
        result.legacy = pinyin_registration_detail::FileExists(pinyin_tsf::LegacyImeInstalledPath())
            ? S_OK : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    return result;
}

// Update COM InprocServer32 paths for an already-registered installation
// without unregistering the TSF profile, categories or keyboard layout. Used
// on upgrade/repair/rollback; a missing profile is repaired only if needed.
inline TsfRegistrationResult UpdateTsfRegistrationPaths(
        const std::wstring& versionDirectory) {
    TsfRegistrationResult result;
    const auto& platform = pinyin_platform::CurrentPlatform();
    const std::wstring primaryDll = pinyin_paths::JoinPath(
        versionDirectory, pinyin_platform::PrimaryTsfDllName(platform));
    result.primaryRequired = true;
    HRESULT update = pinyin_tsf::SetComServerClassPathInView(
        primaryDll.c_str(), false);
    if (SUCCEEDED(update)) {
        update = pinyin_tsf::VerifyTsfRegistrationInView(primaryDll, false);
    }
    if (FAILED(update)) {
        update = pinyin_registration_detail::RegisterTsfView(primaryDll, false);
    }
    result.primary = update;

    if (platform.native_architecture == pinyin_platform::Architecture::X86) {
        result.wow32 = S_FALSE;
    } else {
        result.wow32Required = true;
        const std::wstring x86Dll = pinyin_registration_detail::ResolveExisting(
            versionDirectory,
            {pinyin_platform::kTsfDllX86, pinyin_platform::kLegacyTsfDll32});
        HRESULT update32 = x86Dll.empty()
            ? HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)
            : pinyin_tsf::SetComServerClassPathInView(x86Dll.c_str(), true);
        if (SUCCEEDED(update32)) {
            update32 = pinyin_tsf::VerifyTsfRegistrationInView(x86Dll, true);
        }
        if (FAILED(update32) && !x86Dll.empty()) {
            update32 = pinyin_registration_detail::RegisterTsfView(x86Dll, true);
        }
        result.wow32 = update32;
    }

    const std::wstring ime = pinyin_registration_detail::ResolveExisting(
        versionDirectory, {pinyin_platform::kImeX86, pinyin_platform::kLegacyIme32});
    result.legacy = (!ime.empty() &&
                     pinyin_registration_detail::FileExists(
                         pinyin_tsf::LegacyImeInstalledPath()))
        ? S_OK : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    return result;
}
// Unregister the native view through the current process and the x86 view
// through the WOW64 registration host. Cleanup is attempted even if a newer
// name has replaced an older installed DLL name.
inline TsfRegistrationResult UnregisterTsfInstallation(
    const std::wstring& installDirectory,
    bool include_legacy_user_state = true) {
    TsfRegistrationResult result;
    const auto& platform = pinyin_platform::CurrentPlatform();
    const std::wstring ime = pinyin_registration_detail::ResolveExisting(
        installDirectory, {pinyin_platform::kImeX86, pinyin_platform::kLegacyIme32});
    result.legacyRequired = true;

    result.primaryRequired = true;
    result.primary = pinyin_tsf::UnregisterTextServiceSelf();
    const HRESULT cleanCom64 = pinyin_tsf::UnregisterComServerClassInView(false);
    const HRESULT cleanTip64 =
        pinyin_tsf::UnregisterTsfProfileAndCategoriesInRegistryView(false);
    if (FAILED(cleanCom64) && SUCCEEDED(result.primary)) result.primary = cleanCom64;
    if (FAILED(cleanTip64) && SUCCEEDED(result.primary)) result.primary = cleanTip64;

    if (platform.native_architecture != pinyin_platform::Architecture::X86) {
        result.wow32Required = true;
        const std::wstring x86Dll = pinyin_registration_detail::ResolveExisting(
            installDirectory,
            {pinyin_platform::kTsfDllX86, pinyin_platform::kLegacyTsfDll32});
        if (!x86Dll.empty()) {
            result.wow32 = pinyin_tsf::InvokeSysWow64Regsvr32(x86Dll, true);
        } else {
            result.wow32 = S_FALSE;
        }
        const HRESULT cleanCom32 = pinyin_tsf::UnregisterComServerClassInView(true);
        const HRESULT cleanTip32 =
            pinyin_tsf::UnregisterTsfProfileAndCategoriesInRegistryView(true);
        if (FAILED(cleanCom32) && SUCCEEDED(result.wow32)) result.wow32 = cleanCom32;
        if (FAILED(cleanTip32) && SUCCEEDED(result.wow32)) result.wow32 = cleanTip32;
    } else {
        result.wow32 = S_FALSE;
    }

    result.legacy = pinyin_tsf::UnregisterLegacyIme32(ime, include_legacy_user_state);
    return result;
}

// Compatibility wrappers for callers that still manage one view directly.
inline HRESULT RegisterTSFProfile(const wchar_t* dllPath) {
    return pinyin_tsf::RegisterTsfProfileAndCategories(dllPath);
}

inline HRESULT RegisterComServer(const wchar_t* dllPath) {
    if (dllPath == nullptr || *dllPath == L'\0') return E_INVALIDARG;
    return pinyin_tsf::RegisterTextServiceSelf(dllPath);
}

inline HRESULT UnregisterComServer(const wchar_t* /*dllPath*/) {
    return pinyin_tsf::UnregisterTextServiceSelf();
}

inline HRESULT UnregisterTSFProfile() {
    return pinyin_tsf::UnregisterTsfProfileAndCategories();
}
