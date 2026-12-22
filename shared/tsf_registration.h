// shared/tsf_registration.h — self-contained COM/TSF registration for one process bitness.
//
// A 32-bit TSF DLL must be registered from a 32-bit process so HKCR\CLSID and
// the CTF profile/category store are written to the WOW6432Node view. The same
// helper is compiled into both DLLs and into the x64 maintenance/uninstaller
// code, which invokes the x86 DLL through SysWOW64\regsvr32.exe.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <msctf.h>
#include <combaseapi.h>
#include <array>
#include <cwchar>
#include <iterator>
#include <string>
#include <vector>

#include "tsf_guids.h"

namespace pinyin_tsf {

inline constexpr wchar_t kTextServiceDescription[] = L"极简拼音输入法 TSF 文本服务";
inline constexpr wchar_t kProfileDescription[] = L"极简拼音输入法";
inline constexpr LANGID kLanguageId = 0x0804;
inline constexpr wchar_t kDllName64[] = L"PinyinIMETSF.dll";
inline constexpr wchar_t kDllName32[] = L"PinyinIMETSF32.dll";

struct ComInitScope {
    ComInitScope() {
        result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        owns = SUCCEEDED(result);
    }

    ~ComInitScope() {
        if (owns) CoUninitialize();
    }

    bool usable() const {
        return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE;
    }

    HRESULT result = E_FAIL;
    bool owns = false;
};

inline std::wstring GuidToString(REFGUID guid) {
    wchar_t buffer[64] = {};
    if (StringFromGUID2(guid, buffer, static_cast<int>(std::size(buffer))) == 0) {
        return {};
    }
    return buffer;
}

inline bool IsMissingRegistryError(LONG error) {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

inline const std::array<const GUID*, 7>& TsfCategoryIds() {
    static const std::array<const GUID*, 7> ids = {
        &GUID_TFCAT_TIP_KEYBOARD,
        &GUID_TFCAT_TIPCAP_SECUREMODE,
        &GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT,
        &GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT,
        &GUID_TFCAT_TIPCAP_UIELEMENTENABLED,
        &GUID_TFCAT_TIPCAP_COMLESS,
        &GUID_TFCAT_TIPCAP_INPUTMODECOMPARTMENT
    };
    return ids;
}

inline HRESULT RegisterComServerClass(const wchar_t* dllPath) {
    if (dllPath == nullptr || *dllPath == L'\0') return E_INVALIDARG;

    const std::wstring clsid = GuidToString(CLSID_PinyinIME);
    if (clsid.empty()) return E_UNEXPECTED;
    const std::wstring clsidPath = L"CLSID\\" + clsid;

    HKEY clsidKey = nullptr;
    LONG error = RegCreateKeyExW(HKEY_CLASSES_ROOT, clsidPath.c_str(), 0, nullptr,
                                 REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr,
                                 &clsidKey, nullptr);
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);

    error = RegSetValueExW(
        clsidKey, nullptr, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(kTextServiceDescription),
        static_cast<DWORD>(sizeof(kTextServiceDescription)));
    if (error == ERROR_SUCCESS) {
        HKEY inprocKey = nullptr;
        error = RegCreateKeyExW(clsidKey, L"InprocServer32", 0, nullptr,
                                REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr,
                                &inprocKey, nullptr);
        if (error == ERROR_SUCCESS) {
            const DWORD pathBytes = static_cast<DWORD>(
                (std::wcslen(dllPath) + 1) * sizeof(wchar_t));
            error = RegSetValueExW(inprocKey, nullptr, 0, REG_SZ,
                                   reinterpret_cast<const BYTE*>(dllPath),
                                   pathBytes);
            if (error == ERROR_SUCCESS) {
                static constexpr wchar_t kThreadingModel[] = L"Apartment";
                error = RegSetValueExW(
                    inprocKey, L"ThreadingModel", 0, REG_SZ,
                    reinterpret_cast<const BYTE*>(kThreadingModel),
                    static_cast<DWORD>(sizeof(kThreadingModel)));
            }
            RegCloseKey(inprocKey);
        }
    }
    RegCloseKey(clsidKey);
    return error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error);
}

inline HRESULT DeleteComServerClassPath(const std::wstring& path) {
    LONG error = RegDeleteTreeW(HKEY_CLASSES_ROOT, path.c_str());
    if (error != ERROR_SUCCESS && !IsMissingRegistryError(error)) {
        return HRESULT_FROM_WIN32(error);
    }
    error = RegDeleteKeyW(HKEY_CLASSES_ROOT, path.c_str());
    if (error == ERROR_SUCCESS || IsMissingRegistryError(error)) return S_OK;
    return HRESULT_FROM_WIN32(error);
}

// Used by DllUnregisterServer. The registry redirector selects the current
// process bitness automatically (x64 -> HKCR\CLSID, x86 -> WOW6432Node\CLSID).
inline HRESULT UnregisterComServerClassInCurrentView() {
    const std::wstring clsid = GuidToString(CLSID_PinyinIME);
    if (clsid.empty()) return E_UNEXPECTED;
    return DeleteComServerClassPath(L"CLSID\\" + clsid);
}

// Used by the x64 maintenance/uninstaller to clean both physical views even
// when one of the DLLs is already missing.
inline HRESULT UnregisterComServerClassInView(bool wow64) {
    const std::wstring clsid = GuidToString(CLSID_PinyinIME);
    if (clsid.empty()) return E_UNEXPECTED;
    const std::wstring path = (wow64 ? L"WOW6432Node\\CLSID\\" : L"CLSID\\") + clsid;
    return DeleteComServerClassPath(path);
}

inline HRESULT RegisterTsfProfileAndCategories(const wchar_t* dllPath) {
    if (dllPath == nullptr || *dllPath == L'\0') return E_INVALIDARG;

    ComInitScope com;
    if (!com.usable()) return com.result;

    const ULONG descriptionLength = static_cast<ULONG>(std::wcslen(kProfileDescription));
    const ULONG pathLength = static_cast<ULONG>(std::wcslen(dllPath));

    HRESULT profileResult = E_FAIL;
    HRESULT modernCreate = E_FAIL;
    ITfInputProcessorProfileMgr* profileManager = nullptr;
    modernCreate = CoCreateInstance(
        CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfInputProcessorProfileMgr, reinterpret_cast<void**>(&profileManager));
    if (SUCCEEDED(modernCreate) && profileManager != nullptr) {
        profileResult = profileManager->RegisterProfile(
            CLSID_PinyinIME, kLanguageId, GUID_PinyinProfile,
            kProfileDescription, descriptionLength,
            dllPath, pathLength, 0, nullptr, 0, TRUE, 0);
        if (profileResult == TF_E_ALREADY_EXISTS) profileResult = S_OK;
        profileManager->Release();
    }

    if (FAILED(profileResult)) {
        HRESULT legacyCreate = E_FAIL;
        ITfInputProcessorProfiles* profiles = nullptr;
        legacyCreate = CoCreateInstance(
            CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
            IID_ITfInputProcessorProfiles, reinterpret_cast<void**>(&profiles));
        if (SUCCEEDED(legacyCreate) && profiles != nullptr) {
            HRESULT result = profiles->Register(CLSID_PinyinIME);
            if (FAILED(result) && result != TF_E_ALREADY_EXISTS) {
                profileResult = result;
            } else {
                result = profiles->AddLanguageProfile(
                    CLSID_PinyinIME, kLanguageId, GUID_PinyinProfile,
                    kProfileDescription, descriptionLength,
                    dllPath, pathLength, 0);
                if (result == TF_E_ALREADY_EXISTS) result = S_OK;
                profileResult = result;
            }
            profiles->Release();
        } else if (FAILED(legacyCreate)) {
            profileResult = FAILED(modernCreate) ? modernCreate : legacyCreate;
        }
    }

    if (FAILED(profileResult)) return profileResult;

    ITfCategoryMgr* categoryManager = nullptr;
    const HRESULT categoryCreate = CoCreateInstance(
        CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfCategoryMgr, reinterpret_cast<void**>(&categoryManager));
    if (FAILED(categoryCreate) || categoryManager == nullptr) {
        return FAILED(categoryCreate) ? categoryCreate : E_NOINTERFACE;
    }

    HRESULT categoryResult = S_OK;
    for (const GUID* category : TsfCategoryIds()) {
        HRESULT result = categoryManager->RegisterCategory(
            CLSID_PinyinIME, *category, CLSID_PinyinIME);
        if (result == TF_E_ALREADY_EXISTS) result = S_OK;
        if (FAILED(result) && SUCCEEDED(categoryResult)) categoryResult = result;
    }
    categoryManager->Release();
    return categoryResult;
}

inline HRESULT UnregisterTsfProfileAndCategories() {
    ComInitScope com;
    if (!com.usable()) return com.result;

    HRESULT firstFailure = S_OK;

    ITfInputProcessorProfileMgr* profileManager = nullptr;
    HRESULT create = CoCreateInstance(
        CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfInputProcessorProfileMgr, reinterpret_cast<void**>(&profileManager));
    if (SUCCEEDED(create) && profileManager != nullptr) {
        const HRESULT result = profileManager->UnregisterProfile(
            CLSID_PinyinIME, kLanguageId, GUID_PinyinProfile, 0);
        if (FAILED(result) && result != TF_E_NOPROVIDER) firstFailure = result;
        profileManager->Release();
    }

    // Also run the legacy cleanup so profiles created by older builds or by
    // the Windows 7 fallback path do not survive an upgrade/uninstall.
    ITfInputProcessorProfiles* profiles = nullptr;
    create = CoCreateInstance(
        CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfInputProcessorProfiles, reinterpret_cast<void**>(&profiles));
    if (SUCCEEDED(create) && profiles != nullptr) {
        profiles->RemoveLanguageProfile(
            CLSID_PinyinIME, kLanguageId, GUID_PinyinProfile);
        const HRESULT result = profiles->Unregister(CLSID_PinyinIME);
        if (FAILED(result) && result != TF_E_NOPROVIDER &&
            SUCCEEDED(firstFailure)) {
            firstFailure = result;
        }
        profiles->Release();
    }

    ITfCategoryMgr* categoryManager = nullptr;
    create = CoCreateInstance(
        CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfCategoryMgr, reinterpret_cast<void**>(&categoryManager));
    if (SUCCEEDED(create) && categoryManager != nullptr) {
        for (const GUID* category : TsfCategoryIds()) {
            const HRESULT result = categoryManager->UnregisterCategory(
                CLSID_PinyinIME, *category, CLSID_PinyinIME);
            if (FAILED(result) && result != TF_E_NOPROVIDER &&
                SUCCEEDED(firstFailure)) {
                firstFailure = result;
            }
        }
        categoryManager->Release();
    }

    return firstFailure;
}

// Self-contained DllRegisterServer implementation. Running in a 32-bit
// process writes the COM class to WOW6432Node and registers the 32-bit CTF
// profile/category data through the 32-bit msctf implementation.
inline HRESULT RegisterTextServiceSelf(const wchar_t* dllPath) {
    const HRESULT comResult = RegisterComServerClass(dllPath);
    if (FAILED(comResult)) return comResult;
    return RegisterTsfProfileAndCategories(dllPath);
}

inline HRESULT UnregisterTextServiceSelf() {
    const HRESULT profileResult = UnregisterTsfProfileAndCategories();
    const HRESULT comResult = UnregisterComServerClassInCurrentView();
    return FAILED(profileResult) ? profileResult : comResult;
}

inline std::wstring GetModuleFilePath(HMODULE module) {
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        const DWORD length = GetModuleFileNameW(
            module, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size() - 1) {
            return std::wstring(buffer.data(), length);
        }
        if (buffer.size() >= 32768) return {};
        buffer.resize(buffer.size() * 2);
    }
}

template <typename Function>
inline HRESULT InvokeDllServerExport(const std::wstring& dllPath,
                                     const char* exportName,
                                     bool allowDontResolveFallback) {
    HMODULE module = LoadLibraryW(dllPath.c_str());
    if (module == nullptr && allowDontResolveFallback) {
        module = LoadLibraryExW(dllPath.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    }
    if (module == nullptr) return HRESULT_FROM_WIN32(GetLastError());

    auto function = reinterpret_cast<Function>(GetProcAddress(module, exportName));
    const HRESULT result = function != nullptr
        ? function()
        : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    FreeLibrary(module);
    return result;
}

inline HRESULT InvokeDllRegisterServer(const std::wstring& dllPath) {
    using RegisterFunction = HRESULT (STDAPICALLTYPE*)();
    return InvokeDllServerExport<RegisterFunction>(
        dllPath, "DllRegisterServer", false);
}

inline HRESULT InvokeDllUnregisterServer(const std::wstring& dllPath) {
    using UnregisterFunction = HRESULT (STDAPICALLTYPE*)();
    return InvokeDllServerExport<UnregisterFunction>(
        dllPath, "DllUnregisterServer", true);
}

inline std::wstring GetSysWow64Regsvr32Path() {
    wchar_t windowsDirectory[MAX_PATH] = {};
    const UINT length = GetWindowsDirectoryW(
        windowsDirectory, static_cast<UINT>(std::size(windowsDirectory)));
    if (length == 0 || length >= std::size(windowsDirectory)) return {};

    std::wstring path(windowsDirectory, length);
    path += L"\\SysWOW64\\regsvr32.exe";
    return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES
        ? std::wstring()
        : path;
}

inline bool RunProcessAndWait(const std::wstring& executable,
                              std::wstring commandLine,
                              DWORD timeoutMs,
                              DWORD* processExitCode) {
    if (processExitCode != nullptr) *processExitCode = ERROR_GEN_FAILURE;

    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    std::vector<wchar_t> mutableCommandLine(
        commandLine.begin(), commandLine.end());
    mutableCommandLine.push_back(L'\0');

    if (!CreateProcessW(executable.c_str(), mutableCommandLine.data(),
                        nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &process)) {
        return false;
    }

    const DWORD waitResult = WaitForSingleObject(process.hProcess, timeoutMs);
    bool completed = false;
    if (waitResult == WAIT_OBJECT_0) {
        DWORD exitCode = 0;
        if (GetExitCodeProcess(process.hProcess, &exitCode)) {
            if (processExitCode != nullptr) *processExitCode = exitCode;
            completed = true;
        }
    } else {
        SetLastError(waitResult == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError());
        TerminateProcess(process.hProcess, ERROR_TIMEOUT);
        WaitForSingleObject(process.hProcess, 5000);
    }

    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return completed;
}

inline HRESULT InvokeSysWow64Regsvr32(const std::wstring& dllPath,
                                      bool unregister,
                                      DWORD* processExitCode = nullptr) {
    if (dllPath.empty()) return E_INVALIDARG;
    const std::wstring regsvr32 = GetSysWow64Regsvr32Path();
    if (regsvr32.empty()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

    std::wstring commandLine = L"\"" + regsvr32 + L"\" /s";
    if (unregister) commandLine += L" /u";
    commandLine += L" \"" + dllPath + L"\"";

    DWORD exitCode = 0;
    if (!RunProcessAndWait(regsvr32, commandLine, 30000, &exitCode)) {
        const DWORD error = GetLastError();
        return HRESULT_FROM_WIN32(error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE);
    }
    if (processExitCode != nullptr) *processExitCode = exitCode;
    return exitCode == 0 ? S_OK : E_FAIL;
}

inline HRESULT QueryRegistryDefaultString(HKEY root,
                                          const std::wstring& subKey,
                                          std::wstring* value) {
    if (value == nullptr) return E_POINTER;
    value->clear();

    HKEY key = nullptr;
    LONG error = RegOpenKeyExW(root, subKey.c_str(), 0, KEY_READ, &key);
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);

    DWORD type = 0;
    DWORD bytes = 0;
    error = RegQueryValueExW(key, nullptr, nullptr, &type, nullptr, &bytes);
    if (error != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) ||
        bytes < sizeof(wchar_t)) {
        RegCloseKey(key);
        return error == ERROR_SUCCESS ? E_FAIL : HRESULT_FROM_WIN32(error);
    }

    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 1, L'\0');
    error = RegQueryValueExW(key, nullptr, nullptr, &type,
                             reinterpret_cast<BYTE*>(buffer.data()), &bytes);
    RegCloseKey(key);
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);

    value->assign(buffer.data(), bytes / sizeof(wchar_t));
    while (!value->empty() && value->back() == L'\0') value->pop_back();
    return S_OK;
}

inline HRESULT QueryRegistryEnableValue(HKEY root,
                                        const std::wstring& subKey) {
    HKEY key = nullptr;
    LONG error = RegOpenKeyExW(root, subKey.c_str(), 0, KEY_READ, &key);
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);

    DWORD value = 0;
    DWORD type = 0;
    DWORD bytes = sizeof(value);
    error = RegQueryValueExW(key, L"Enable", nullptr, &type,
                             reinterpret_cast<BYTE*>(&value), &bytes);
    RegCloseKey(key);
    if (error == ERROR_FILE_NOT_FOUND) return S_OK;
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);
    return (type == REG_DWORD && value != 0) ? S_OK : E_FAIL;
}

// Verification always runs in the x64 maintenance/uninstaller process, so the
// physical WOW6432Node paths are used instead of relying on registry redirector
// behavior in a 32-bit child process.
inline HRESULT VerifyTsfRegistrationInView(const std::wstring& dllPath,
                                           bool wow64) {
    const std::wstring clsid = GuidToString(CLSID_PinyinIME);
    const std::wstring profileGuid = GuidToString(GUID_PinyinProfile);
    if (clsid.empty() || profileGuid.empty()) return E_UNEXPECTED;

    const std::wstring classRoot = wow64
        ? L"WOW6432Node\\CLSID\\" + clsid
        : L"CLSID\\" + clsid;
    std::wstring registeredPath;
    HRESULT result = QueryRegistryDefaultString(
        HKEY_CLASSES_ROOT, classRoot + L"\\InprocServer32", &registeredPath);
    if (FAILED(result)) return result;
    if (_wcsicmp(registeredPath.c_str(), dllPath.c_str()) != 0) return E_FAIL;

    const std::wstring tipRoot = wow64
        ? L"SOFTWARE\\WOW6432Node\\Microsoft\\CTF\\TIP\\" + clsid
        : L"SOFTWARE\\Microsoft\\CTF\\TIP\\" + clsid;
    result = QueryRegistryEnableValue(
        HKEY_LOCAL_MACHINE,
        tipRoot + L"\\LanguageProfile\\0x00000804\\" + profileGuid);
    if (FAILED(result)) return result;

    for (const GUID* category : TsfCategoryIds()) {
        const std::wstring categoryGuid = GuidToString(*category);
        if (categoryGuid.empty()) return E_UNEXPECTED;
        HKEY categoryKey = nullptr;
        const LONG error = RegOpenKeyExW(
            HKEY_LOCAL_MACHINE,
            (tipRoot + L"\\Category\\Category\\" + categoryGuid + L"\\" + clsid).c_str(),
            0, KEY_READ, &categoryKey);
        if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);
        RegCloseKey(categoryKey);
    }
    return S_OK;
}

} // namespace pinyin_tsf
