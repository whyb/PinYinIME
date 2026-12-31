#pragma once
// installer/shortcuts.h - common/user shell shortcut helpers.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <knownfolders.h>

#include <string>

#include "../shared/runtime_paths.h"

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace installer_shortcuts {

inline constexpr wchar_t kAppShortcutName[] = L"极简拼音输入法.lnk";
inline constexpr wchar_t kUninstallShortcutName[] = L"卸载极简拼音输入法.lnk";

inline std::wstring KnownFolder(REFKNOWNFOLDERID folder) {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(folder, KF_FLAG_CREATE, nullptr, &raw)) ||
        raw == nullptr) {
        return {};
    }
    std::wstring result(raw);
    CoTaskMemFree(raw);
    return result;
}

inline bool WriteShortcut(const std::wstring& linkPath,
                          const std::wstring& targetPath,
                          const std::wstring& workingDirectory,
                          const std::wstring& description,
                          std::wstring* error = nullptr) {
    if (linkPath.empty() || targetPath.empty()) {
        if (error != nullptr) *error = L"快捷方式路径无效";
        return false;
    }
    HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool ownsCom = SUCCEEDED(comResult);
    if (FAILED(comResult) && comResult != RPC_E_CHANGED_MODE) {
        if (error != nullptr) *error = L"无法初始化快捷方式 COM";
        return false;
    }
    IShellLinkW* shellLink = nullptr;
    IPersistFile* persist = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IShellLinkW,
                                  reinterpret_cast<void**>(&shellLink));
    if (SUCCEEDED(hr) && shellLink != nullptr) {
        shellLink->SetPath(targetPath.c_str());
        if (!workingDirectory.empty()) {
            shellLink->SetWorkingDirectory(workingDirectory.c_str());
        }
        shellLink->SetIconLocation(targetPath.c_str(), 0);
        shellLink->SetDescription(description.c_str());
        hr = shellLink->QueryInterface(IID_IPersistFile,
                                       reinterpret_cast<void**>(&persist));
        if (SUCCEEDED(hr) && persist != nullptr) {
            hr = persist->Save(linkPath.c_str(), TRUE);
        }
    }
    if (persist != nullptr) persist->Release();
    if (shellLink != nullptr) shellLink->Release();
    if (ownsCom) CoUninitialize();
    if (FAILED(hr)) {
        if (error != nullptr) *error = L"写入快捷方式失败: " + linkPath;
        return false;
    }
    return true;
}

inline void RemoveShortcutIfPresent(const std::wstring& path) {
    if (path.empty()) return;
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(path.c_str());
}

inline bool CreateFolderShortcuts(const std::wstring& startMenuDir,
                                  const std::wstring& desktopDir,
                                  const std::wstring& versionDirectory,
                                  const std::wstring& installRoot,
                                  bool createStartMenu,
                                  bool createDesktop,
                                  std::wstring* error = nullptr) {
    const std::wstring app = pinyin_paths::JoinPath(versionDirectory, L"PinyinIME.exe");
    const std::wstring uninstaller =
        pinyin_paths::JoinPath(installRoot, L"uninstaller.exe");
    bool ok = true;
    if (createStartMenu && !startMenuDir.empty()) {
        ok = WriteShortcut(pinyin_paths::JoinPath(startMenuDir, kAppShortcutName),
                           app, versionDirectory, L"极简拼音输入法", error) && ok;
        ok = WriteShortcut(pinyin_paths::JoinPath(startMenuDir, kUninstallShortcutName),
                           uninstaller, installRoot, L"卸载极简拼音输入法", error) && ok;
    }
    if (createDesktop && !desktopDir.empty()) {
        ok = WriteShortcut(pinyin_paths::JoinPath(desktopDir, kAppShortcutName),
                           app, versionDirectory, L"极简拼音输入法", error) && ok;
    }
    return ok;
}

inline bool CreateCommonShortcuts(const std::wstring& versionDirectory,
                                  const std::wstring& installRoot,
                                  bool createStartMenu,
                                  bool createDesktop,
                                  std::wstring* error = nullptr) {
    const std::wstring programs = KnownFolder(FOLDERID_CommonPrograms);
    const std::wstring desktop = KnownFolder(FOLDERID_PublicDesktop);
    if ((createStartMenu && programs.empty()) || (createDesktop && desktop.empty())) {
        if (error != nullptr) *error = L"无法定位公共快捷方式目录";
        return false;
    }
    return CreateFolderShortcuts(programs, desktop, versionDirectory,
                                 installRoot, createStartMenu, createDesktop,
                                 error);
}

inline bool CreateCurrentUserShortcuts(const std::wstring& versionDirectory,
                                       const std::wstring& installRoot,
                                       bool createStartMenu,
                                       bool createDesktop,
                                       std::wstring* error = nullptr) {
    const std::wstring programs = KnownFolder(FOLDERID_Programs);
    const std::wstring desktop = KnownFolder(FOLDERID_Desktop);
    if ((createStartMenu && programs.empty()) || (createDesktop && desktop.empty())) {
        if (error != nullptr) *error = L"无法定位当前用户快捷方式目录";
        return false;
    }
    return CreateFolderShortcuts(programs, desktop, versionDirectory,
                                 installRoot, createStartMenu, createDesktop,
                                 error);
}

inline void RemoveShortcutsFromFolders(const std::wstring& startMenuDir,
                                       const std::wstring& desktopDir) {
    if (!startMenuDir.empty()) {
        RemoveShortcutIfPresent(pinyin_paths::JoinPath(startMenuDir, kAppShortcutName));
        RemoveShortcutIfPresent(pinyin_paths::JoinPath(startMenuDir, kUninstallShortcutName));
    }
    if (!desktopDir.empty()) {
        RemoveShortcutIfPresent(pinyin_paths::JoinPath(desktopDir, kAppShortcutName));
    }
}

inline void RemoveCommonShortcuts() {
    RemoveShortcutsFromFolders(KnownFolder(FOLDERID_CommonPrograms),
                               KnownFolder(FOLDERID_PublicDesktop));
}

inline void RemoveCurrentUserShortcuts() {
    RemoveShortcutsFromFolders(KnownFolder(FOLDERID_Programs),
                               KnownFolder(FOLDERID_Desktop));
}

}  // namespace installer_shortcuts
