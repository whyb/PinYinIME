#pragma once
// installer/installer_common.h - small shared helpers for installer UI and
// uninstaller executable plumbing. Transaction/file logic lives in
// install_transaction.h and shared/file_operations.h.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <knownfolders.h>

#include <algorithm>
#include <string>
#include <vector>

#include "pinyin_version.h"
#include "../shared/runtime_paths.h"
#include "../shared/windows_architecture.h"

#pragma comment(lib, "Advapi32.lib")
#pragma comment(lib, "Shell32.lib")

namespace installer {

inline const wchar_t* VersionString() { return PINYINIME_VERSION; }

inline const wchar_t* UninstallKeyPath() {
    return L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PinyinIME";
}

inline std::wstring Lower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](wchar_t ch) {
                       return static_cast<wchar_t>(towlower(ch));
                   });
    return value;
}

inline std::wstring NormalizeDir(std::wstring path) {
    while (path.size() > 3 &&
           (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    return path;
}

inline std::wstring FileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

inline std::wstring ParentDirectory(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

inline bool FileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool DirectoryExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

inline bool IsUserAdmin() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation = {};
    DWORD bytes = 0;
    BOOL elevated = FALSE;
    if (GetTokenInformation(token, TokenElevation, &elevation,
                            sizeof(elevation), &bytes)) {
        elevated = elevation.TokenIsElevated;
    }
    CloseHandle(token);
    return elevated != FALSE;
}

inline bool RelaunchElevated(HINSTANCE instance, const std::wstring& arguments) {
    wchar_t path[MAX_PATH] = {};
    if (GetModuleFileNameW(instance, path, MAX_PATH) == 0) return false;
    SHELLEXECUTEINFOW info = { sizeof(info) };
    info.lpVerb = L"runas";
    info.lpFile = path;
    info.lpParameters = arguments.empty() ? nullptr : arguments.c_str();
    info.nShow = SW_SHOWNORMAL;
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    if (!ShellExecuteExW(&info)) return false;
    if (info.hProcess != nullptr) CloseHandle(info.hProcess);
    return true;
}

inline std::wstring FormatError(DWORD error) {
    wchar_t* text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                       FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, error, 0, reinterpret_cast<wchar_t*>(&text), 0,
                   nullptr);
    std::wstring result = text != nullptr ? text : L"未知错误";
    if (text != nullptr) LocalFree(text);
    while (!result.empty() &&
           (result.back() == L'\r' || result.back() == L'\n')) {
        result.pop_back();
    }
    return result;
}

inline bool EnsureDirectory(const std::wstring& path) {
    return pinyin_paths::EnsureDirectoryW(path);
}

inline REGSAM UninstallRegistryViewFlags() {
    return pinyin_platform::CurrentPlatform().native_architecture ==
                   pinyin_platform::Architecture::X86
        ? 0
        : KEY_WOW64_64KEY;
}

inline std::wstring ReadRegistryString(HKEY root,
                                       const wchar_t* subkey,
                                       const wchar_t* name) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0,
                      KEY_READ | UninstallRegistryViewFlags(), &key) !=
        ERROR_SUCCESS) {
        return {};
    }
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) !=
            ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ) ||
        bytes < sizeof(wchar_t)) {
        RegCloseKey(key);
        return {};
    }
    std::vector<wchar_t> value(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD actual = bytes;
    if (RegQueryValueExW(key, name, nullptr, &type,
                         reinterpret_cast<BYTE*>(value.data()), &actual) !=
        ERROR_SUCCESS) {
        RegCloseKey(key);
        return {};
    }
    RegCloseKey(key);
    value.back() = L'\0';
    return std::wstring(value.data());
}

inline std::wstring InstalledLocation() {
    std::wstring path = ReadRegistryString(
        HKEY_LOCAL_MACHINE, UninstallKeyPath(), L"InstallLocation");
    return path.empty() ? pinyin_paths::GetPinyinInstallRootW()
                        : NormalizeDir(path);
}

inline std::wstring InstalledVersion() {
    return ReadRegistryString(
        HKEY_LOCAL_MACHINE, UninstallKeyPath(), L"DisplayVersion");
}

inline std::wstring InstalledVersionDirectory() {
    std::wstring path = ReadRegistryString(
        HKEY_LOCAL_MACHINE, UninstallKeyPath(), L"CurrentVersionDir");
    if (path.empty()) path = InstalledLocation();
    return NormalizeDir(path);
}

inline void LaunchSettings(const std::wstring& versionDirectory) {
    if (versionDirectory.empty()) return;
    const std::wstring exe =
        pinyin_paths::JoinPath(NormalizeDir(versionDirectory), L"PinyinIME.exe");
    if (!FileExists(exe)) return;
    ShellExecuteW(nullptr, L"open", exe.c_str(), L"--tray", nullptr,
                  SW_SHOWNORMAL);
}

}  // namespace installer
