// shared/tsf_registration.h — self-contained COM/TSF registration for one process view.
//
// TSF COM/Profile/Category registration is process-view aware. On 64-bit
// Windows the x86 DLL is still registered through SysWOW64\regsvr32.exe so
// the 32-bit CTF implementation writes the WOW6432Node view.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <msctf.h>
#include <immdev.h>
#include <combaseapi.h>
#include <array>
#include <cwchar>
#include <iterator>
#include <string>
#include <vector>

#include "tsf_guids.h"
#include "windows_architecture.h"

namespace pinyin_tsf {

inline constexpr wchar_t kTextServiceDescription[] = L"极简拼音输入法 TSF 文本服务";
inline constexpr wchar_t kProfileDescription[] = L"极简拼音输入法";
inline constexpr LANGID kLanguageId = 0x0804;

// Select an explicit registry view instead of relying on literal WOW6432Node
// paths. On 32-bit Windows there is only one native view.
inline REGSAM RegistryViewFlags(bool wow64) {
    const auto& platform = pinyin_platform::CurrentPlatform();
    if (platform.native_architecture == pinyin_platform::Architecture::X86) {
        return 0;
    }
    if (!wow64) return KEY_WOW64_64KEY;
    return platform.is_process_64_bit ? KEY_WOW64_32KEY : 0;
}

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

// Remove the CTF TIP profile/category subtree for this CLSID in an explicit
// registry view. This is a fallback for x86 installer/maintenance processes
// that cannot call the native 64-bit CTF COM cleanup APIs directly.
inline HRESULT UnregisterTsfProfileAndCategoriesInRegistryView(bool wow64) {
    const std::wstring clsid = GuidToString(CLSID_PinyinIME);
    if (clsid.empty()) return E_UNEXPECTED;
    const REGSAM viewFlags = RegistryViewFlags(wow64);
    HKEY tipRoot = nullptr;
    LONG error = RegOpenKeyExW(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\CTF\\TIP", 0,
        KEY_ALL_ACCESS | viewFlags, &tipRoot);
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return S_OK;
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);

    error = RegDeleteTreeW(tipRoot, clsid.c_str());
    if (error == ERROR_SUCCESS || IsMissingRegistryError(error)) {
        error = RegDeleteKeyW(tipRoot, clsid.c_str());
    }
    RegCloseKey(tipRoot);
    if (error == ERROR_SUCCESS || IsMissingRegistryError(error)) return S_OK;
    return HRESULT_FROM_WIN32(error);
}

// Used by the native maintenance/uninstaller to clean an explicit view even
// when one of the DLLs is already missing.
inline HRESULT UnregisterComServerClassInView(bool wow64) {
    const std::wstring clsid = GuidToString(CLSID_PinyinIME);
    if (clsid.empty()) return E_UNEXPECTED;
    const REGSAM viewFlags = RegistryViewFlags(wow64);
    HKEY clsidRoot = nullptr;
    LONG error = RegOpenKeyExW(
        HKEY_CLASSES_ROOT, L"CLSID", 0, KEY_ALL_ACCESS | viewFlags, &clsidRoot);
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return S_OK;
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);

    error = RegDeleteTreeW(clsidRoot, clsid.c_str());
    if (error == ERROR_SUCCESS || IsMissingRegistryError(error)) {
        error = RegDeleteKeyW(clsidRoot, clsid.c_str());
    }
    RegCloseKey(clsidRoot);
    if (error == ERROR_SUCCESS || IsMissingRegistryError(error)) return S_OK;
    return HRESULT_FROM_WIN32(error);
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
                                          std::wstring* value,
                                          REGSAM viewFlags = 0) {
    if (value == nullptr) return E_POINTER;
    value->clear();

    HKEY key = nullptr;
    LONG error = RegOpenKeyExW(
        root, subKey.c_str(), 0, KEY_READ | viewFlags, &key);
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
                                        const std::wstring& subKey,
                                        REGSAM viewFlags = 0) {
    HKEY key = nullptr;
    LONG error = RegOpenKeyExW(
        root, subKey.c_str(), 0, KEY_READ | viewFlags, &key);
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

// Verification uses explicit registry view flags so it works from native
// x64, ARM64, and x86 maintenance processes alike.
inline HRESULT VerifyTsfRegistrationInView(const std::wstring& dllPath,
                                           bool wow64) {
    const std::wstring clsid = GuidToString(CLSID_PinyinIME);
    const std::wstring profileGuid = GuidToString(GUID_PinyinProfile);
    if (clsid.empty() || profileGuid.empty()) return E_UNEXPECTED;
    const REGSAM viewFlags = RegistryViewFlags(wow64);

    const std::wstring classRoot = L"CLSID\\" + clsid;
    std::wstring registeredPath;
    HRESULT result = QueryRegistryDefaultString(
        HKEY_CLASSES_ROOT, classRoot + L"\\InprocServer32",
        &registeredPath, viewFlags);
    if (FAILED(result)) return result;
    if (_wcsicmp(registeredPath.c_str(), dllPath.c_str()) != 0) return E_FAIL;

    const std::wstring tipRoot = L"SOFTWARE\\Microsoft\\CTF\\TIP\\" + clsid;
    result = QueryRegistryEnableValue(
        HKEY_LOCAL_MACHINE,
        tipRoot + L"\\LanguageProfile\\0x00000804\\" + profileGuid,
        viewFlags);
    if (FAILED(result)) return result;

    for (const GUID* category : TsfCategoryIds()) {
        const std::wstring categoryGuid = GuidToString(*category);
        if (categoryGuid.empty()) return E_UNEXPECTED;
        HKEY categoryKey = nullptr;
        const LONG error = RegOpenKeyExW(
            HKEY_LOCAL_MACHINE,
            (tipRoot + L"\\Category\\Category\\" + categoryGuid + L"\\" + clsid).c_str(),
            0, KEY_READ | viewFlags, &categoryKey);
        if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);
        RegCloseKey(categoryKey);
    }
    return S_OK;
}

// ---------------------------------------------------------------------------
// Standalone 32-bit IMM32 IME registration (PinyinIMEIMMx86.ime)
// ---------------------------------------------------------------------------
//
// This is deliberately separate from TSF COM/Profile/Category registration.
// The x86 .ime is copied to System32 on x86 Windows or SysWOW64 on 64-bit
// Windows and registered as a traditional keyboard layout under
// HKLM\SYSTEM\CurrentControlSet\Control\Keyboard Layouts. The existing
// default input method and unrelated KLIDs are never modified.

inline constexpr wchar_t kLegacyImeDescription[] =
    L"极简拼音输入法（IMM32 32位）";
inline constexpr const wchar_t* kLegacyImeFileName =
    pinyin_platform::kImeX86;
inline constexpr wchar_t kLegacyImeMarkerValue[] = L"PinyinIMEIMM32";
inline constexpr wchar_t kLegacyImeInstalledFileValue[] =
    L"PinyinIMEIMM32InstalledFile";
inline constexpr wchar_t kLegacyImeOldMarkerValue[] = L"PinyinIMELegacyIme";
inline constexpr wchar_t kLegacyImeMigrationValue[] =
    L"PinyinIMEIMMMigration";
inline constexpr DWORD kLegacyImeMigrationGeneration = 2;
inline constexpr wchar_t kKeyboardLayoutsKey[] =
    L"SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts";
inline constexpr wchar_t kKeyboardPreloadKey[] = L"Keyboard Layout\\Preload";
inline constexpr wchar_t kLegacyImeUserProfileKey[] =
    L"Control Panel\\International\\User Profile";
inline constexpr wchar_t kLegacyImeOverrideValue[] = L"InputMethodOverride";
// E020-E02A are the first legacy-IME slots. On the affected Windows 11
// 26300 session those low slots retained invalid IMM state after repeated
// reinstall/testing (E020 returned dwProperty=0 / ImmLoadIME=0). Keep new
// registrations at a stable slot above that range and clean stale loaded
// HKLs so a reinstall cannot add another duplicate input-switcher entry.
inline constexpr DWORD kLegacyImeFirstSafeKlid = 0xE02B0804u;
// Earlier releases used E02D0804 with PinyinIMEIMM32.ime. Never allocate that
// slot for a new registration again: an old uninstaller may remove its registry
// entries while the current Windows session still caches the old file mapping.
inline constexpr DWORD kLegacyImeRetiredKlid = 0xE02D0804u;
inline constexpr DWORD kLegacyImePreferredKlid = 0xE02E0804u;
inline constexpr DWORD kLegacyImeLastKlid = 0xE0FF0804u;
inline constexpr DWORD kIlotUninstall = 0x00000001u;

inline std::wstring BaseNameOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

inline bool LegacyImeUsesCurrentFile(const std::wstring& imeFile) {
    return _wcsicmp(BaseNameOf(imeFile).c_str(), kLegacyImeFileName) == 0;
}

inline std::wstring DirectoryOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

inline bool SamePathNoCase(const std::wstring& left, const std::wstring& right) {
    return _wcsicmp(left.c_str(), right.c_str()) == 0;
}

inline bool QueryRegistryStringValue(HKEY root, const std::wstring& subKey,
                                     const wchar_t* valueName,
                                     std::wstring* value) {
    if (!value) return false;
    value->clear();
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD bytes = 0;
    LONG error = RegQueryValueExW(key, valueName, nullptr, &type, nullptr, &bytes);
    if (error != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) ||
        bytes < sizeof(wchar_t)) {
        RegCloseKey(key);
        return false;
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 1, L'\0');
    error = RegQueryValueExW(key, valueName, nullptr, &type,
                             reinterpret_cast<BYTE*>(buffer.data()), &bytes);
    RegCloseKey(key);
    if (error != ERROR_SUCCESS) return false;
    value->assign(buffer.data(), bytes / sizeof(wchar_t));
    while (!value->empty() && value->back() == L'\0') value->pop_back();
    return true;
}

inline bool QueryRegistryDwordValue(HKEY root, const std::wstring& subKey,
                                    const wchar_t* valueName, DWORD* value) {
    if (!value) return false;
    *value = 0;
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD bytes = sizeof(*value);
    const LONG error = RegQueryValueExW(
        key, valueName, nullptr, &type, reinterpret_cast<BYTE*>(value), &bytes);
    RegCloseKey(key);
    return error == ERROR_SUCCESS && type == REG_DWORD && bytes == sizeof(*value);
}

inline HRESULT WriteRegistryStringValue(HKEY root, const wchar_t* subKey,
                                        const wchar_t* valueName,
                                        const std::wstring& value) {
    HKEY key = nullptr;
    LONG error = RegCreateKeyExW(root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
                                 KEY_WRITE, nullptr, &key, nullptr);
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);
    error = RegSetValueExW(
        key, valueName, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error);
}

inline HRESULT WriteRegistryDwordValue(HKEY root, const wchar_t* subKey,
                                       const wchar_t* valueName, DWORD value) {
    HKEY key = nullptr;
    LONG error = RegCreateKeyExW(root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
                                 KEY_WRITE, nullptr, &key, nullptr);
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);
    error = RegSetValueExW(key, valueName, 0, REG_DWORD,
                           reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    return error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error);
}

inline bool PreloadContains(const std::wstring& klid) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kKeyboardPreloadKey, 0, KEY_READ, &key) !=
        ERROR_SUCCESS) {
        return false;
    }
    bool found = false;
    for (DWORD index = 0; !found; ++index) {
        wchar_t name[64] = {};
        DWORD nameLength = static_cast<DWORD>(std::size(name));
        wchar_t data[64] = {};
        DWORD dataBytes = sizeof(data);
        DWORD type = 0;
        const LONG error = RegEnumValueW(
            key, index, name, &nameLength, nullptr, &type,
            reinterpret_cast<BYTE*>(data), &dataBytes);
        if (error == ERROR_NO_MORE_ITEMS) break;
        if (error != ERROR_SUCCESS) continue;
        if ((type == REG_SZ || type == REG_EXPAND_SZ) && dataBytes >= sizeof(wchar_t)) {
            data[std::size(data) - 1] = L'\0';
            if (_wcsicmp(data, klid.c_str()) == 0) found = true;
        }
    }
    RegCloseKey(key);
    return found;
}

inline HRESULT EnsurePreloadEntry(const std::wstring& klid) {
    if (PreloadContains(klid)) return S_OK;
    HKEY key = nullptr;
    LONG error = RegCreateKeyExW(HKEY_CURRENT_USER, kKeyboardPreloadKey, 0, nullptr,
                                 REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE,
                                 nullptr, &key, nullptr);
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);

    DWORD highest = 0;
    for (DWORD index = 0;; ++index) {
        wchar_t name[64] = {};
        DWORD nameLength = static_cast<DWORD>(std::size(name));
        DWORD type = 0;
        BYTE data[512] = {};
        DWORD bytes = sizeof(data);
        error = RegEnumValueW(key, index, name, &nameLength, nullptr, &type,
                              data, &bytes);
        if (error == ERROR_NO_MORE_ITEMS) break;
        if (error != ERROR_SUCCESS) continue;

        DWORD number = 0;
        bool numeric = name[0] != L'\0';
        for (const wchar_t* cursor = name; numeric && *cursor; ++cursor) {
            if (*cursor < L'0' || *cursor > L'9') {
                numeric = false;
                break;
            }
            number = number * 10 + static_cast<DWORD>(*cursor - L'0');
            if (number > 4095) {
                numeric = false;
                break;
            }
        }
        if (numeric && number > highest) highest = number;
    }
    if (highest >= 4095) {
        RegCloseKey(key);
        return E_FAIL;
    }
    const std::wstring chosen = std::to_wstring(highest + 1);
    error = RegSetValueExW(
        key, chosen.c_str(), 0, REG_SZ,
        reinterpret_cast<const BYTE*>(klid.c_str()),
        static_cast<DWORD>((klid.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error);
}

inline void RemovePreloadEntry(const std::wstring& klid) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kKeyboardPreloadKey, 0,
                      KEY_READ | KEY_WRITE, &key) != ERROR_SUCCESS) {
        return;
    }
    std::vector<std::wstring> matches;
    for (DWORD index = 0;; ++index) {
        wchar_t name[64] = {};
        DWORD nameLength = static_cast<DWORD>(std::size(name));
        wchar_t data[64] = {};
        DWORD bytes = sizeof(data);
        DWORD type = 0;
        const LONG error = RegEnumValueW(
            key, index, name, &nameLength, nullptr, &type,
            reinterpret_cast<BYTE*>(data), &bytes);
        if (error == ERROR_NO_MORE_ITEMS) break;
        if (error != ERROR_SUCCESS) continue;
        if ((type == REG_SZ || type == REG_EXPAND_SZ) && bytes >= sizeof(wchar_t)) {
            data[std::size(data) - 1] = L'\0';
            if (_wcsicmp(data, klid.c_str()) == 0) matches.emplace_back(name);
        }
    }
    for (const std::wstring& name : matches) {
        RegDeleteValueW(key, name.c_str());
    }
    RegCloseKey(key);
}

inline std::wstring FormatLegacyImeKlid(DWORD value) {
    wchar_t buffer[16] = {};
    swprintf_s(buffer, L"%08X", static_cast<unsigned long>(value));
    return buffer;
}

inline bool ParseLegacyImeKlid(const std::wstring& klid, DWORD* value) {
    if (!value || klid.size() != 8) return false;
    DWORD parsed = 0;
    for (wchar_t ch : klid) {
        unsigned digit = 0;
        if (ch >= L'0' && ch <= L'9') {
            digit = static_cast<unsigned>(ch - L'0');
        } else if (ch >= L'a' && ch <= L'f') {
            digit = static_cast<unsigned>(10 + ch - L'a');
        } else if (ch >= L'A' && ch <= L'F') {
            digit = static_cast<unsigned>(10 + ch - L'A');
        } else {
            return false;
        }
        parsed = (parsed << 4) | digit;
    }
    *value = parsed;
    return true;
}

inline bool IsSafeLegacyImeKlid(const std::wstring& klid) {
    DWORD value = 0;
    return ParseLegacyImeKlid(klid, &value) &&
           value >= kLegacyImeFirstSafeKlid &&
           value <= kLegacyImeLastKlid;
}

struct LegacyImeRegistrationState {
    std::wstring klid;
    std::wstring ime_file;
    bool current_migration_generation = false;
    bool runtime_file_matches_current = false;
};

inline std::wstring SelectReusableLegacyImeKlid(
        const std::vector<LegacyImeRegistrationState>& states) {
    const std::wstring preferred = FormatLegacyImeKlid(kLegacyImePreferredKlid);
    std::wstring fallback;
    for (const LegacyImeRegistrationState& state : states) {
        if (!IsSafeLegacyImeKlid(state.klid) ||
            !state.current_migration_generation ||
            !LegacyImeUsesCurrentFile(state.ime_file) ||
            !state.runtime_file_matches_current) {
            continue;
        }
        if (_wcsicmp(state.klid.c_str(), preferred.c_str()) == 0) {
            return preferred;
        }
        if (fallback.empty()) fallback = state.klid;
    }
    return fallback;
}

inline std::wstring LegacyImeUserValueName(const std::wstring& klid) {
    return L"0804:" + klid;
}

inline bool InputMethodOverrideMatchesKlid(const std::wstring& value,
                                           const std::wstring& klid) {
    const size_t separator = value.find_last_of(L':');
    std::wstring candidate = separator == std::wstring::npos
        ? value : value.substr(separator + 1);
    if (candidate.size() > 2 && candidate[0] == L'0' &&
        (candidate[1] == L'x' || candidate[1] == L'X')) {
        candidate.erase(0, 2);
    }
    return _wcsicmp(candidate.c_str(), klid.c_str()) == 0;
}

inline bool QueryInputMethodOverride(std::wstring* value) {
    return QueryRegistryStringValue(HKEY_CURRENT_USER, kLegacyImeUserProfileKey,
                                    kLegacyImeOverrideValue, value);
}

inline void ClearInputMethodOverrideIfMatches(const std::wstring& klid) {
    std::wstring value;
    if (!QueryInputMethodOverride(&value) ||
        !InputMethodOverrideMatchesKlid(value, klid)) {
        return;
    }
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyImeUserProfileKey, 0,
                      KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, kLegacyImeOverrideValue);
        RegCloseKey(key);
    }
}

inline void RemoveLegacyImeUserProfileEntry(const std::wstring& klid) {
    if (klid.empty()) return;
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyImeUserProfileKey, 0,
                      KEY_READ | KEY_WRITE, &root) != ERROR_SUCCESS) {
        return;
    }
    const std::wstring valueName = LegacyImeUserValueName(klid);
    for (DWORD index = 0;; ++index) {
        wchar_t name[128] = {};
        DWORD nameLength = static_cast<DWORD>(std::size(name));
        const LONG error = RegEnumKeyExW(root, index, name, &nameLength, nullptr,
                                         nullptr, nullptr, nullptr);
        if (error == ERROR_NO_MORE_ITEMS) break;
        if (error != ERROR_SUCCESS) continue;
        HKEY profile = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_SET_VALUE, &profile) !=
            ERROR_SUCCESS) {
            continue;
        }
        RegDeleteValueW(profile, valueName.c_str());
        RegCloseKey(profile);
    }
    RegCloseKey(root);
}

inline bool UserProfileContainsLegacyLayout(const std::wstring& klid) {
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyImeUserProfileKey, 0,
                      KEY_READ, &root) != ERROR_SUCCESS) {
        return false;
    }
    const std::wstring valueName = LegacyImeUserValueName(klid);
    bool found = false;
    for (DWORD index = 0; !found; ++index) {
        wchar_t name[128] = {};
        DWORD nameLength = static_cast<DWORD>(std::size(name));
        const LONG error = RegEnumKeyExW(root, index, name, &nameLength,
                                         nullptr, nullptr, nullptr, nullptr);
        if (error == ERROR_NO_MORE_ITEMS) break;
        if (error != ERROR_SUCCESS) continue;
        HKEY profile = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ, &profile) != ERROR_SUCCESS) {
            continue;
        }
        DWORD type = 0;
        DWORD value = 0;
        DWORD bytes = sizeof(value);
        if (RegQueryValueExW(profile, valueName.c_str(), nullptr, &type,
                             reinterpret_cast<BYTE*>(&value), &bytes) ==
                ERROR_SUCCESS &&
            type == REG_DWORD && value != 0) {
            found = true;
        }
        RegCloseKey(profile);
    }
    RegCloseKey(root);
    return found;
}

inline std::wstring FindLegacyImeUserProfileSubkey(
        const std::wstring& klid) {
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyImeUserProfileKey, 0,
                      KEY_READ, &root) != ERROR_SUCCESS) {
        return {};
    }
    const std::wstring valueName = LegacyImeUserValueName(klid);
    std::wstring found;
    for (DWORD index = 0; found.empty(); ++index) {
        wchar_t name[128] = {};
        DWORD nameLength = static_cast<DWORD>(std::size(name));
        const LONG error = RegEnumKeyExW(root, index, name, &nameLength,
                                         nullptr, nullptr, nullptr, nullptr);
        if (error == ERROR_NO_MORE_ITEMS) break;
        if (error != ERROR_SUCCESS) continue;
        HKEY profile = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ, &profile) != ERROR_SUCCESS) {
            continue;
        }
        DWORD type = 0;
        DWORD value = 0;
        DWORD bytes = sizeof(value);
        if (RegQueryValueExW(profile, valueName.c_str(), nullptr, &type,
                             reinterpret_cast<BYTE*>(&value), &bytes) ==
                ERROR_SUCCESS &&
            type == REG_DWORD && value != 0) {
            found = name;
        }
        RegCloseKey(profile);
    }
    RegCloseKey(root);
    return found;
}

inline bool PromoteLegacyImeUserProfile(const std::wstring& klid) {
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyImeUserProfileKey, 0,
                      KEY_READ | KEY_WRITE, &root) != ERROR_SUCCESS) {
        return false;
    }

    // The Chinese input-method switcher reads zh-Hans-CN. InvokeInstallLayoutOrTip
    // may add a brand-new KLID to another profile first (or only after a delay),
    // so explicitly target zh-Hans-CN and create the value there if necessary.
    std::wstring subkey = L"zh-Hans-CN";
    HKEY key = nullptr;
    LONG openError = RegOpenKeyExW(
        root, subkey.c_str(), 0, KEY_READ | KEY_SET_VALUE, &key);
    if (openError != ERROR_SUCCESS) {
        key = nullptr;
        subkey = FindLegacyImeUserProfileSubkey(klid);
        if (!subkey.empty()) {
            openError = RegOpenKeyExW(
                root, subkey.c_str(), 0, KEY_READ | KEY_SET_VALUE, &key);
        }
    }
    if (!key) {
        // Fall back to the first existing language profile; if there is none,
        // try creating zh-Hans-CN directly.
        wchar_t firstName[128] = {};
        DWORD firstNameLength = static_cast<DWORD>(std::size(firstName));
        if (RegEnumKeyExW(root, 0, firstName, &firstNameLength, nullptr, nullptr,
                          nullptr, nullptr) == ERROR_SUCCESS) {
            subkey.assign(firstName, firstNameLength);
        } else {
            subkey = L"zh-Hans-CN";
        }
        openError = RegCreateKeyExW(
            root, subkey.c_str(), 0, nullptr, 0, KEY_READ | KEY_SET_VALUE,
            nullptr, &key, nullptr);
        if (openError != ERROR_SUCCESS || !key) {
            RegCloseKey(root);
            return false;
        }
    }
    RegCloseKey(root);

    const std::wstring ourName = LegacyImeUserValueName(klid);
    DWORD ourType = 0;
    DWORD ourValue = 0;
    DWORD ourBytes = sizeof(ourValue);
    const bool hasOurEntry =
        RegQueryValueExW(key, ourName.c_str(), nullptr, &ourType,
                         reinterpret_cast<BYTE*>(&ourValue), &ourBytes) ==
            ERROR_SUCCESS &&
        ourType == REG_DWORD && ourValue != 0;
    if (hasOurEntry && ourValue == 1) {
        RegCloseKey(key);
        return true;
    }

    std::vector<std::pair<std::wstring, DWORD>> updates;
    for (DWORD index = 0;; ++index) {
        wchar_t name[512] = {};
        DWORD nameLength = static_cast<DWORD>(std::size(name));
        DWORD type = 0;
        BYTE data[2048] = {};
        DWORD bytes = sizeof(data);
        const LONG error = RegEnumValueW(key, index, name, &nameLength, nullptr,
                                         &type, data, &bytes);
        if (error == ERROR_NO_MORE_ITEMS) break;
        if (error != ERROR_SUCCESS || type != REG_DWORD ||
            bytes < sizeof(DWORD)) {
            continue;
        }
        if (_wcsnicmp(name, L"0804:", 5) != 0 ||
            _wcsicmp(name, ourName.c_str()) == 0) {
            continue;
        }
        const DWORD current = *reinterpret_cast<const DWORD*>(data);
        if (current == 0) continue;
        if (!hasOurEntry || current < ourValue) {
            updates.emplace_back(name, current + 1);
        }
    }
    for (const auto& update : updates) {
        (void)RegSetValueExW(
            key, update.first.c_str(), 0, REG_DWORD,
            reinterpret_cast<const BYTE*>(&update.second), sizeof(DWORD));
    }
    const DWORD one = 1;
    const LONG setError = RegSetValueExW(
        key, ourName.c_str(), 0, REG_DWORD,
        reinterpret_cast<const BYTE*>(&one), sizeof(one));
    RegCloseKey(key);
    return setError == ERROR_SUCCESS;
}

inline bool SetLegacyImeAsUserDefault(const std::wstring& klid) {
    const bool promoted = PromoteLegacyImeUserProfile(klid);
    const HRESULT overrideResult = WriteRegistryStringValue(
        HKEY_CURRENT_USER, kLegacyImeUserProfileKey, kLegacyImeOverrideValue,
        LegacyImeUserValueName(klid));
    return promoted && SUCCEEDED(overrideResult);
}

inline std::wstring LegacyImeSystemDirectory() {
    const auto& platform = pinyin_platform::CurrentPlatform();
    if (platform.native_architecture == pinyin_platform::Architecture::X86) {
        wchar_t system[MAX_PATH] = {};
        const UINT length = GetSystemDirectoryW(
            system, static_cast<UINT>(std::size(system)));
        if (length > 0 && length < std::size(system)) {
            return std::wstring(system, length);
        }
    } else {
        wchar_t buffer[MAX_PATH] = {};
        const UINT length = GetSystemWow64DirectoryW(
            buffer, static_cast<UINT>(std::size(buffer)));
        if (length > 0 && length < std::size(buffer)) {
            return std::wstring(buffer, length);
        }
    }
    wchar_t windows[MAX_PATH] = {};
    const UINT windowsLength = GetWindowsDirectoryW(
        windows, static_cast<UINT>(std::size(windows)));
    if (windowsLength > 0 && windowsLength < std::size(windows)) {
        return std::wstring(windows, windowsLength) +
               (platform.native_architecture == pinyin_platform::Architecture::X86
                    ? L"\\System32" : L"\\SysWOW64");
    }
    return platform.native_architecture == pinyin_platform::Architecture::X86
        ? L"C:\\Windows\\System32" : L"C:\\Windows\\SysWOW64";
}

inline std::wstring LegacyImeInstalledPath() {
    return LegacyImeSystemDirectory() + L"\\" + kLegacyImeFileName;
}

inline bool IsLegacyImeFileValue(const std::wstring& imeFile) {
    const std::wstring base = BaseNameOf(imeFile);
    if (_wcsicmp(base.c_str(), kLegacyImeFileName) == 0) return true;
    // Recognize old names so upgrades can replace the legacy registration.
    return _wcsicmp(base.c_str(), pinyin_platform::kOlderIme32) == 0 ||
           _wcsicmp(base.c_str(), pinyin_platform::kLegacyIme32) == 0 ||
           _wcsicmp(base.c_str(), pinyin_platform::kLegacyTsfDll32) == 0;
}

inline bool QueryLegacyImeFile(const std::wstring& klid,
                               std::wstring* imeFile) {
    if (!imeFile) return false;
    const std::wstring keyPath =
        std::wstring(kKeyboardLayoutsKey) + L"\\" + klid;
    return QueryRegistryStringValue(HKEY_LOCAL_MACHINE, keyPath, L"Ime File",
                                    imeFile);
}

inline bool IsOurLegacyImeKey(const std::wstring& klid) {
    const std::wstring keyPath = std::wstring(kKeyboardLayoutsKey) + L"\\" + klid;
    DWORD marker = 0;
    if (QueryRegistryDwordValue(HKEY_LOCAL_MACHINE, keyPath,
                                kLegacyImeMarkerValue, &marker) &&
        marker != 0) {
        return true;
    }
    if (QueryRegistryDwordValue(HKEY_LOCAL_MACHINE, keyPath,
                                kLegacyImeOldMarkerValue, &marker) &&
        marker != 0) {
        return true;
    }
    std::wstring imeFile;
    if (!QueryLegacyImeFile(klid, &imeFile)) {
        return false;
    }
    return IsLegacyImeFileValue(imeFile);
}

inline std::vector<std::wstring> FindLegacyImeKeys() {
    std::vector<std::wstring> result;
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kKeyboardLayoutsKey, 0, KEY_READ, &root) !=
        ERROR_SUCCESS) {
        return result;
    }
    for (DWORD index = 0;; ++index) {
        wchar_t name[128] = {};
        DWORD nameLength = static_cast<DWORD>(std::size(name));
        const LONG error = RegEnumKeyExW(root, index, name, &nameLength, nullptr,
                                         nullptr, nullptr, nullptr);
        if (error == ERROR_NO_MORE_ITEMS) break;
        if (error != ERROR_SUCCESS) continue;
        const std::wstring klid(name);
        if (IsOurLegacyImeKey(klid)) result.push_back(klid);
    }
    RegCloseKey(root);
    return result;
}

inline HRESULT InvokeInstallLayoutOrTip(const std::wstring& klid, DWORD flags) {
    HMODULE input = LoadLibraryW(L"input.dll");
    if (!input) return HRESULT_FROM_WIN32(GetLastError());
    using InstallFn = BOOL (WINAPI*)(LPCWSTR, DWORD);
    auto fn = reinterpret_cast<InstallFn>(
        GetProcAddress(input, "InstallLayoutOrTip"));
    if (!fn) {
        const DWORD error = GetLastError();
        FreeLibrary(input);
        return HRESULT_FROM_WIN32(error != ERROR_SUCCESS ? error
                                                         : ERROR_PROC_NOT_FOUND);
    }
    const std::wstring value = LegacyImeUserValueName(klid);
    SetLastError(ERROR_SUCCESS);
    const BOOL installed = fn(value.c_str(), flags);
    const DWORD error = GetLastError();
    FreeLibrary(input);
    if (installed) return S_OK;
    return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
}

inline std::vector<HKL> LoadedLegacyImeLayouts() {
    std::vector<HKL> result;
    const int count = GetKeyboardLayoutList(0, nullptr);
    if (count <= 0) return result;
    std::vector<HKL> layouts(static_cast<size_t>(count), nullptr);
    const int actual = GetKeyboardLayoutList(count, layouts.data());
    if (actual <= 0) return result;
    for (int index = 0; index < actual; ++index) {
        wchar_t file[MAX_PATH] = {};
        if (ImmGetIMEFileNameW(layouts[index], file,
                               static_cast<UINT>(std::size(file))) == 0) {
            continue;
        }
        if (IsLegacyImeFileValue(file)) result.push_back(layouts[index]);
    }
    return result;
}

inline std::vector<std::wstring> FindLoadedLegacyImeKlids() {
    std::vector<std::wstring> result;
    for (HKL hkl : LoadedLegacyImeLayouts()) {
        const DWORD value = static_cast<DWORD>(
            reinterpret_cast<ULONG_PTR>(hkl) & 0xFFFFFFFFu);
        const std::wstring klid = FormatLegacyImeKlid(value);
        bool seen = false;
        for (const auto& existing : result) {
            if (_wcsicmp(existing.c_str(), klid.c_str()) == 0) {
                seen = true;
                break;
            }
        }
        if (!seen) result.push_back(klid);
    }
    return result;
}

inline bool QueryLoadedLegacyImeFile(HKL hkl, std::wstring* imeFile) {
    if (!hkl || !imeFile) return false;
    wchar_t buffer[MAX_PATH] = {};
    const UINT length = ImmGetIMEFileNameW(
        hkl, buffer, static_cast<UINT>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) return false;
    *imeFile = buffer;
    return true;
}

inline HKL FindLoadedKeyboardLayoutByKlid(const std::wstring& klid) {
    DWORD target = 0;
    if (!ParseLegacyImeKlid(klid, &target)) return nullptr;
    const int count = GetKeyboardLayoutList(0, nullptr);
    if (count <= 0) return nullptr;
    std::vector<HKL> layouts(static_cast<size_t>(count), nullptr);
    const int actual = GetKeyboardLayoutList(count, layouts.data());
    if (actual <= 0) return nullptr;
    for (int index = 0; index < actual; ++index) {
        const DWORD value = static_cast<DWORD>(
            reinterpret_cast<ULONG_PTR>(layouts[index]) & 0xFFFFFFFFu);
        if (value == target) return layouts[index];
    }
    return nullptr;
}

inline bool QueryLegacyImeRuntimeFile(const std::wstring& klid,
                                      std::wstring* imeFile) {
    if (!imeFile) return false;
    imeFile->clear();
    const HKL existing = FindLoadedKeyboardLayoutByKlid(klid);
    if (existing) return QueryLoadedLegacyImeFile(existing, imeFile);
    const HKL hkl = LoadKeyboardLayoutW(klid.c_str(), 0);
    if (!hkl) return false;
    const bool ok = QueryLoadedLegacyImeFile(hkl, imeFile);
    (void)UnloadKeyboardLayout(hkl);
    return ok;
}

inline LegacyImeRegistrationState QueryLegacyImeRegistrationState(
        const std::wstring& klid) {
    LegacyImeRegistrationState state;
    state.klid = klid;
    DWORD generation = 0;
    const std::wstring keyPath =
        std::wstring(kKeyboardLayoutsKey) + L"\\" + klid;
    state.current_migration_generation =
        QueryRegistryDwordValue(HKEY_LOCAL_MACHINE, keyPath,
                                kLegacyImeMigrationValue, &generation) &&
        generation >= kLegacyImeMigrationGeneration;
    if (!QueryLegacyImeFile(klid, &state.ime_file) ||
        !LegacyImeUsesCurrentFile(state.ime_file)) {
        return state;
    }
    std::wstring runtimeFile;
    state.runtime_file_matches_current =
        QueryLegacyImeRuntimeFile(klid, &runtimeFile) &&
        LegacyImeUsesCurrentFile(runtimeFile);
    return state;
}

inline bool IsReusableLegacyImeKey(const std::wstring& klid) {
    return !SelectReusableLegacyImeKlid(
                {QueryLegacyImeRegistrationState(klid)}).empty();
}

inline HRESULT VerifyLegacyImeRuntimeMapping(const std::wstring& klid) {
    std::wstring runtimeFile;
    if (!QueryLegacyImeRuntimeFile(klid, &runtimeFile) ||
        !LegacyImeUsesCurrentFile(runtimeFile)) {
        return E_FAIL;
    }
    return S_OK;
}

inline HRESULT ActivateLegacyImeForCurrentSession(
        HWND owner, std::wstring* activatedKlid = nullptr) {
    const auto keys = FindLegacyImeKeys();
    std::vector<LegacyImeRegistrationState> states;
    for (const auto& key : keys) {
        states.push_back(QueryLegacyImeRegistrationState(key));
    }
    std::wstring klid = SelectReusableLegacyImeKlid(states);
    if (klid.empty()) {
        for (const auto& key : keys) {
            if (!IsSafeLegacyImeKlid(key)) continue;
            std::wstring imeFile;
            if (QueryLegacyImeFile(key, &imeFile) &&
                LegacyImeUsesCurrentFile(imeFile)) {
                klid = key;
                break;
            }
        }
    }
    if (klid.empty()) return E_FAIL;
    if (owner && IsWindow(owner)) {
        SetForegroundWindow(owner);
    }
    const HKL hkl = LoadKeyboardLayoutW(
        klid.c_str(), KLF_ACTIVATE | KLF_SUBSTITUTE_OK | KLF_REORDER);
    if (!hkl) return HRESULT_FROM_WIN32(GetLastError());
    std::wstring runtimeFile;
    if (!QueryLoadedLegacyImeFile(hkl, &runtimeFile) ||
        !LegacyImeUsesCurrentFile(runtimeFile)) {
        (void)UnloadKeyboardLayout(hkl);
        return E_FAIL;
    }
    if (activatedKlid) *activatedKlid = klid;
    return S_OK;
}

inline void UnloadLoadedLegacyImeLayout(const std::wstring& klid) {
    DWORD target = 0;
    if (!ParseLegacyImeKlid(klid, &target)) return;
    for (HKL hkl : LoadedLegacyImeLayouts()) {
        const DWORD loaded = static_cast<DWORD>(
            reinterpret_cast<ULONG_PTR>(hkl) & 0xFFFFFFFFu);
        if (loaded == target) {
            (void)UnloadKeyboardLayout(hkl);
        }
    }
}

inline bool LegacyImeKlidInList(const std::vector<std::wstring>& values,
                                const std::wstring& candidate) {
    for (const std::wstring& value : values) {
        if (_wcsicmp(value.c_str(), candidate.c_str()) == 0) return true;
    }
    return false;
}

inline bool NormalizeLegacyImeKlidValue(const std::wstring& value,
                                        std::wstring* normalized) {
    if (!normalized) return false;
    std::wstring candidate = value;
    const size_t separator = candidate.find_last_of(L':');
    if (separator != std::wstring::npos) {
        candidate.erase(0, separator + 1);
    }
    if (candidate.size() > 2 && candidate[0] == L'0' &&
        (candidate[1] == L'x' || candidate[1] == L'X')) {
        candidate.erase(0, 2);
    }
    DWORD parsed = 0;
    if (!ParseLegacyImeKlid(candidate, &parsed)) return false;
    *normalized = FormatLegacyImeKlid(parsed);
    return true;
}

inline void AddReservedLegacyImeKlid(std::vector<std::wstring>* reserved,
                                     const std::wstring& value) {
    if (!reserved) return;
    std::wstring normalized;
    if (!NormalizeLegacyImeKlidValue(value, &normalized)) return;
    if (!LegacyImeKlidInList(*reserved, normalized)) {
        reserved->push_back(normalized);
    }
}

inline std::vector<std::wstring> CollectReservedLegacyImeKlids() {
    std::vector<std::wstring> reserved;
    const int count = GetKeyboardLayoutList(0, nullptr);
    if (count > 0) {
        std::vector<HKL> layouts(static_cast<size_t>(count), nullptr);
        const int actual = GetKeyboardLayoutList(count, layouts.data());
        for (int index = 0; index < actual; ++index) {
            const DWORD value = static_cast<DWORD>(
                reinterpret_cast<ULONG_PTR>(layouts[index]) & 0xFFFFFFFFu);
            AddReservedLegacyImeKlid(&reserved, FormatLegacyImeKlid(value));
        }
    }

    HKEY preload = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kKeyboardPreloadKey, 0, KEY_READ,
                      &preload) == ERROR_SUCCESS) {
        for (DWORD index = 0;; ++index) {
            wchar_t name[64] = {};
            DWORD nameLength = static_cast<DWORD>(std::size(name));
            wchar_t data[64] = {};
            DWORD dataBytes = sizeof(data);
            DWORD type = 0;
            const LONG error = RegEnumValueW(
                preload, index, name, &nameLength, nullptr, &type,
                reinterpret_cast<BYTE*>(data), &dataBytes);
            if (error == ERROR_NO_MORE_ITEMS) break;
            if (error != ERROR_SUCCESS ||
                (type != REG_SZ && type != REG_EXPAND_SZ) ||
                dataBytes < sizeof(wchar_t)) {
                continue;
            }
            data[std::size(data) - 1] = L'\0';
            AddReservedLegacyImeKlid(&reserved, data);
        }
        RegCloseKey(preload);
    }

    HKEY profileRoot = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyImeUserProfileKey, 0, KEY_READ,
                      &profileRoot) == ERROR_SUCCESS) {
        for (DWORD subkeyIndex = 0;; ++subkeyIndex) {
            wchar_t subkey[128] = {};
            DWORD subkeyLength = static_cast<DWORD>(std::size(subkey));
            const LONG subkeyError = RegEnumKeyExW(
                profileRoot, subkeyIndex, subkey, &subkeyLength, nullptr, nullptr,
                nullptr, nullptr);
            if (subkeyError == ERROR_NO_MORE_ITEMS) break;
            if (subkeyError != ERROR_SUCCESS) continue;
            HKEY profile = nullptr;
            if (RegOpenKeyExW(profileRoot, subkey, 0, KEY_READ, &profile) !=
                ERROR_SUCCESS) {
                continue;
            }
            for (DWORD valueIndex = 0;; ++valueIndex) {
                wchar_t name[256] = {};
                DWORD nameLength = static_cast<DWORD>(std::size(name));
                DWORD type = 0;
                BYTE data[64] = {};
                DWORD dataBytes = sizeof(data);
                const LONG valueError = RegEnumValueW(
                    profile, valueIndex, name, &nameLength, nullptr, &type,
                    data, &dataBytes);
                if (valueError == ERROR_NO_MORE_ITEMS) break;
                if (valueError != ERROR_SUCCESS) continue;
                if (_wcsnicmp(name, L"0804:", 5) == 0) {
                    AddReservedLegacyImeKlid(&reserved, name);
                }
            }
            RegCloseKey(profile);
        }
        RegCloseKey(profileRoot);
    }

    std::wstring overrideValue;
    if (QueryInputMethodOverride(&overrideValue)) {
        AddReservedLegacyImeKlid(&reserved, overrideValue);
    }
    return reserved;
}

inline std::wstring SelectLegacyImeKlid(
        const std::vector<std::wstring>& unavailable) {
    const std::wstring preferred = FormatLegacyImeKlid(kLegacyImePreferredKlid);
    const std::wstring retired = FormatLegacyImeKlid(kLegacyImeRetiredKlid);
    if (!LegacyImeKlidInList(unavailable, preferred)) return preferred;
    for (DWORD number = kLegacyImeFirstSafeKlid;
         number <= kLegacyImeLastKlid; number += 0x10000u) {
        if (number == kLegacyImePreferredKlid ||
            number == kLegacyImeRetiredKlid) {
            continue;
        }
        const std::wstring candidate = FormatLegacyImeKlid(number);
        if (!LegacyImeKlidInList(unavailable, candidate)) return candidate;
    }
    return {};
}

inline std::wstring AllocateLegacyImeKlid(
        const std::vector<std::wstring>& reserved) {
    std::vector<std::wstring> unavailable = reserved;
    for (const std::wstring& value : CollectReservedLegacyImeKlids()) {
        if (!LegacyImeKlidInList(unavailable, value)) {
            unavailable.push_back(value);
        }
    }
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kKeyboardLayoutsKey, 0,
                      KEY_READ, &root) != ERROR_SUCCESS) {
        return {};
    }
    for (DWORD index = 0;; ++index) {
        wchar_t name[128] = {};
        DWORD nameLength = static_cast<DWORD>(std::size(name));
        const LONG error = RegEnumKeyExW(root, index, name, &nameLength, nullptr,
                                         nullptr, nullptr, nullptr);
        if (error == ERROR_NO_MORE_ITEMS) break;
        if (error != ERROR_SUCCESS) continue;
        unavailable.emplace_back(name);
    }
    RegCloseKey(root);
    return SelectLegacyImeKlid(unavailable);
}

inline void RemoveLegacyImeRegistration(const std::wstring& klid,
                                        bool requireOwnership = true) {
    if (klid.empty()) return;
    bool owned = !requireOwnership || IsOurLegacyImeKey(klid);
    if (requireOwnership && !owned) {
        for (const std::wstring& loaded : FindLoadedLegacyImeKlids()) {
            if (_wcsicmp(loaded.c_str(), klid.c_str()) == 0) {
                owned = true;
                break;
            }
        }
    }
    if (requireOwnership && !owned) return;
    RemovePreloadEntry(klid);
    UnloadLoadedLegacyImeLayout(klid);
    (void)InvokeInstallLayoutOrTip(klid, kIlotUninstall);
    RemoveLegacyImeUserProfileEntry(klid);
    ClearInputMethodOverrideIfMatches(klid);
    const std::wstring keyPath =
        std::wstring(kKeyboardLayoutsKey) + L"\\" + klid;
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, keyPath.c_str());
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, keyPath.c_str());
}

inline std::wstring LegacyImeSourcePathFor(const std::wstring& path) {
    if (path.empty()) return {};
    const std::wstring base = BaseNameOf(path);
    if (_wcsicmp(base.c_str(), kLegacyImeFileName) == 0) return path;
    return DirectoryOf(path) + L"\\" + kLegacyImeFileName;
}

// Copy the legacy IMM32 image into System32/SysWOW64 when needed. A sharing
// violation leaves an already-installed copy in place and returns S_FALSE so
// callers can decide whether an existing copy is acceptable.
inline HRESULT EnsureLegacyImeFileInstalled(const std::wstring& imePathOrDirectory) {
    const std::wstring sourcePath = LegacyImeSourcePathFor(imePathOrDirectory);
    if (sourcePath.empty() ||
        GetFileAttributesW(sourcePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }

    const std::wstring installedPath = LegacyImeInstalledPath();
    if (SamePathNoCase(sourcePath, installedPath)) return S_OK;
    if (CopyFileW(sourcePath.c_str(), installedPath.c_str(), FALSE)) return S_OK;
    const DWORD error = GetLastError();
    if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION ||
        error == ERROR_ACCESS_DENIED) {
        const DWORD attributes = GetFileAttributesW(installedPath.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            return S_FALSE;
        }
    }
    return HRESULT_FROM_WIN32(error);
}

inline HRESULT RegisterLegacyIme32(const std::wstring& imePathOrDirectory) {
    const HRESULT fileResult = EnsureLegacyImeFileInstalled(imePathOrDirectory);
    if (FAILED(fileResult)) return fileResult;
    const std::wstring installedPath = LegacyImeInstalledPath();

    const auto existing = FindLegacyImeKeys();
    const auto loadedBefore = FindLoadedLegacyImeKlids();
    std::vector<LegacyImeRegistrationState> states;
    for (const auto& key : existing) {
        states.push_back(QueryLegacyImeRegistrationState(key));
    }
    std::wstring klid = SelectReusableLegacyImeKlid(states);
    struct NewKlidRollback {
        bool armed = false;
        std::wstring klid;
        ~NewKlidRollback() {
            if (armed && !klid.empty()) {
                RemoveLegacyImeRegistration(klid, false);
            }
        }
    } rollback;
    if (klid.empty()) {
        std::vector<std::wstring> reserved = existing;
        for (const auto& loaded : loadedBefore) {
            if (!LegacyImeKlidInList(reserved, loaded)) {
                reserved.push_back(loaded);
            }
        }
        klid = AllocateLegacyImeKlid(reserved);
        if (klid.empty()) return E_FAIL;
        rollback.klid = klid;
        rollback.armed = true;
    }

    const std::wstring keyPath =
        std::wstring(kKeyboardLayoutsKey) + L"\\" + klid;
    HRESULT result = WriteRegistryStringValue(
        HKEY_LOCAL_MACHINE, keyPath.c_str(), L"Ime File", kLegacyImeFileName);
    if (FAILED(result)) return result;
    result = WriteRegistryStringValue(
        HKEY_LOCAL_MACHINE, keyPath.c_str(), L"Layout File", L"KBDUS.DLL");
    if (FAILED(result)) return result;
    result = WriteRegistryStringValue(
        HKEY_LOCAL_MACHINE, keyPath.c_str(), L"Layout Text", kLegacyImeDescription);
    if (FAILED(result)) return result;
    result = WriteRegistryStringValue(
        HKEY_LOCAL_MACHINE, keyPath.c_str(), L"Layout Display Name",
        kLegacyImeDescription);
    if (FAILED(result)) return result;
    result = WriteRegistryDwordValue(
        HKEY_LOCAL_MACHINE, keyPath.c_str(), kLegacyImeMarkerValue, 1);
    if (FAILED(result)) return result;
    result = WriteRegistryDwordValue(
        HKEY_LOCAL_MACHINE, keyPath.c_str(), kLegacyImeMigrationValue,
        kLegacyImeMigrationGeneration);
    if (FAILED(result)) return result;
    result = WriteRegistryStringValue(
        HKEY_LOCAL_MACHINE, keyPath.c_str(), kLegacyImeInstalledFileValue,
        installedPath);
    if (FAILED(result)) return result;

    result = EnsurePreloadEntry(klid);
    if (FAILED(result)) return result;
    // Add the layout to the current user's input-method list. Windows 11 may
    // not persist its profile priority here, so SetLegacyImeAsUserDefault
    // below restores the v0.1.5 promotion/override behavior.
    result = InvokeInstallLayoutOrTip(klid, 0u);
    if (FAILED(result)) return result;
    for (int attempt = 0;
         attempt < 20 && !UserProfileContainsLegacyLayout(klid); ++attempt) {
        Sleep(100);
    }
    if (!UserProfileContainsLegacyLayout(klid)) return E_FAIL;
    // The new KLID must resolve to the renamed IME at runtime before the old
    // registration is removed. This catches a stale IMM mapping without
    // deleting the previous working entry.
    if (FAILED(VerifyLegacyImeRuntimeMapping(klid))) return E_FAIL;
    // Restore the v0.1.5 behavior required for the IMM32 32-bit entry to show
    // up in the Windows input-method switcher: promote it in the current
    // user's zh-CN profile and persist InputMethodOverride.
    if (!SetLegacyImeAsUserDefault(klid)) return E_FAIL;
    // The first pass above notifies before the explicit zh-Hans-CN promotion.
    // Re-install/re-promote and broadcast after the direct write so the language
    // bar and ctfmon see the promoted entry immediately on the first install.
    (void)InvokeInstallLayoutOrTip(klid, 0u);
    if (!SetLegacyImeAsUserDefault(klid)) return E_FAIL;
    SendMessageTimeoutW(
        HWND_BROADCAST, WM_SETTINGCHANGE, 0,
        reinterpret_cast<LPARAM>(L"InputMethod"),
        SMTO_ABORTIFHUNG, 1000, nullptr);
    rollback.armed = false;

    std::vector<std::wstring> obsolete;
    auto addObsolete = [&](const std::wstring& id) {
        if (id.empty() || _wcsicmp(id.c_str(), klid.c_str()) == 0) return;
        for (const auto& seen : obsolete) {
            if (_wcsicmp(seen.c_str(), id.c_str()) == 0) return;
        }
        obsolete.push_back(id);
    };
    for (const auto& id : existing) addObsolete(id);
    for (const auto& id : loadedBefore) addObsolete(id);
    for (const auto& id : obsolete) RemoveLegacyImeRegistration(id);
    return S_OK;
}

inline HRESULT VerifyLegacyIme32(const std::wstring& imePathOrDirectory) {
    const std::wstring sourcePath = LegacyImeSourcePathFor(imePathOrDirectory);
    const std::wstring installedPath = LegacyImeInstalledPath();
    if (sourcePath.empty() ||
        GetFileAttributesW(sourcePath.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(installedPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    const auto keys = FindLegacyImeKeys();
    if (keys.size() != 1 || !IsSafeLegacyImeKlid(keys.front())) return E_FAIL;
    const std::wstring keyPath =
        std::wstring(kKeyboardLayoutsKey) + L"\\" + keys.front();
    std::wstring imeFile;
    if (!QueryLegacyImeFile(keys.front(), &imeFile)) {
        return E_FAIL;
    }
    if (!LegacyImeUsesCurrentFile(imeFile)) {
        return E_FAIL;
    }
    DWORD marker = 0;
    if (!QueryRegistryDwordValue(HKEY_LOCAL_MACHINE, keyPath,
                                 kLegacyImeMarkerValue, &marker) ||
        marker == 0) {
        return E_FAIL;
    }
    if (!PreloadContains(keys.front())) return E_FAIL;
    if (!UserProfileContainsLegacyLayout(keys.front())) return E_FAIL;
    if (FAILED(VerifyLegacyImeRuntimeMapping(keys.front()))) return E_FAIL;
    return S_OK;
}

inline HRESULT UnregisterLegacyIme32(const std::wstring& /*imePathOrDirectory*/) {
    std::vector<std::wstring> ids = FindLegacyImeKeys();
    for (const auto& loaded : FindLoadedLegacyImeKlids()) {
        bool seen = false;
        for (const auto& id : ids) {
            if (_wcsicmp(id.c_str(), loaded.c_str()) == 0) {
                seen = true;
                break;
            }
        }
        if (!seen) ids.push_back(loaded);
    }
    for (const auto& klid : ids) RemoveLegacyImeRegistration(klid);

    const std::wstring systemDirectory = LegacyImeSystemDirectory();
    const wchar_t* installedNames[] = {
        kLegacyImeFileName,
        pinyin_platform::kLegacyIme32,
        pinyin_platform::kOlderIme32,
    };
    for (const wchar_t* name : installedNames) {
        const std::wstring installedPath = systemDirectory + L"\\" + name;
        if (DeleteFileW(installedPath.c_str())) continue;
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            continue;
        }
        // Rename first so a delayed delete can never race with a newly
        // installed file under the same name.
        wchar_t oldPath[MAX_PATH] = {};
        swprintf_s(oldPath, L"%s.old.%lu", installedPath.c_str(),
                   static_cast<unsigned long>(GetCurrentProcessId()));
        if (MoveFileExW(installedPath.c_str(), oldPath,
                        MOVEFILE_REPLACE_EXISTING)) {
            MoveFileExW(oldPath, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        } else {
            MoveFileExW(installedPath.c_str(), nullptr,
                        MOVEFILE_DELAY_UNTIL_REBOOT);
        }
    }
    return S_OK;
}

} // namespace pinyin_tsf
