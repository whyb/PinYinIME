#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <restartmanager.h>
#include <sddl.h>
#include <tlhelp32.h>
#include <userenv.h>
#include <string>
#include <vector>
#include <set>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <fstream>
#include <functional>
#include <utility>

#include "../shared/runtime_paths.h"
#include "../shared/windows_architecture.h"
#include "../shared/pinyin_settings.h"
#include "../shared/install_state.h"
#include "../shared/unique_handle.h"
#include "pinyin_version.h"

#pragma comment(lib, "Rstrtmgr.lib")
#pragma comment(lib, "Advapi32.lib")
#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "Userenv.lib")

namespace installer {

inline const wchar_t* VersionString() { return PINYINIME_VERSION; }
inline const wchar_t* UninstallKeyPath() {
    return L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PinyinIME";
}

inline std::wstring Lower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(),
        [](wchar_t c) { return (wchar_t)towlower(c); });
    return value;
}

inline std::wstring NormalizeDir(std::wstring path) {
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    return path;
}

struct DeferredInstallerOptions {
    bool requested = false;
    DWORD waitPid = 0;
    std::wstring installDir;
    bool createStartMenu = true;
    bool createDesktop = true;
};

inline std::wstring BuildDeferredInstallerCommandLine(
        const std::wstring& executable,
        DWORD waitPid,
        const std::wstring& installDir,
        bool createStartMenu,
        bool createDesktop) {
    std::wstring command = pinyin_paths::QuoteCommandLineArgument(executable);
    command += L" --deferred-replace --wait-pid ";
    command += std::to_wstring(waitPid);
    command += L" --install-dir ";
    command += pinyin_paths::QuoteCommandLineArgument(NormalizeDir(installDir));
    command += createStartMenu ? L" --start-menu 1" : L" --start-menu 0";
    command += createDesktop ? L" --desktop 1" : L" --desktop 0";
    return command;
}

inline bool ParseDeferredInstallerCommandLine(
        const std::wstring& commandLine,
        DeferredInstallerOptions* options,
        std::wstring* error = nullptr) {
    if (!options) return false;
    *options = DeferredInstallerOptions{};
    if (error) error->clear();
    if (commandLine.empty()) return true;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(commandLine.c_str(), &argc);
    if (!argv) {
        if (error) *error = L"无法解析更新进程命令行";
        return false;
    }

    auto parseBool = [](const std::wstring& value, bool* output) {
        if (!output) return false;
        if (value == L"1" || value == L"true" || value == L"yes") {
            *output = true;
            return true;
        }
        if (value == L"0" || value == L"false" || value == L"no") {
            *output = false;
            return true;
        }
        return false;
    };

    bool sawWaitPid = false;
    bool sawInstallDir = false;
    bool parseOk = true;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i] ? argv[i] : L"";
        if (arg == L"--deferred-replace") {
            options->requested = true;
        } else if (arg == L"--wait-pid" && i + 1 < argc) {
            const std::wstring value = argv[++i] ? argv[i] : L"";
            wchar_t* end = nullptr;
            const unsigned long long parsed = wcstoull(value.c_str(), &end, 10);
            if (value.empty() || end == value.c_str() || *end != L'\0' ||
                parsed == 0 || parsed > (std::numeric_limits<DWORD>::max)()) {
                parseOk = false;
                break;
            }
            options->waitPid = static_cast<DWORD>(parsed);
            sawWaitPid = true;
        } else if (arg == L"--install-dir" && i + 1 < argc) {
            options->installDir = NormalizeDir(argv[++i] ? argv[i] : L"");
            sawInstallDir = true;
        } else if (arg == L"--start-menu" && i + 1 < argc) {
            if (!parseBool(argv[++i] ? argv[i] : L"", &options->createStartMenu)) {
                parseOk = false;
                break;
            }
        } else if (arg == L"--desktop" && i + 1 < argc) {
            if (!parseBool(argv[++i] ? argv[i] : L"", &options->createDesktop)) {
                parseOk = false;
                break;
            }
        }
    }
    LocalFree(argv);

    if (!parseOk) {
        if (error) *error = L"后台更新进程参数无效";
        return false;
    }
    if (!options->requested) return true;
    if (!sawWaitPid || !sawInstallDir || options->installDir.empty() ||
        options->installDir.size() <= 3) {
        if (error) *error = L"后台更新进程缺少有效的等待进程号或安装目录";
        return false;
    }
    return true;
}

inline std::wstring FileName(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

inline std::wstring ParentDirectory(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

inline bool FileExists(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool DirectoryExists(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool IsUserAdmin() {
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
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
    return false;
}

inline bool RelaunchElevated(HINSTANCE instance, const std::wstring& arguments) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(instance, path, MAX_PATH);
    SHELLEXECUTEINFOW info = { sizeof(info) };
    info.lpVerb = L"runas";
    info.lpFile = path;
    info.lpParameters = arguments.empty() ? nullptr : arguments.c_str();
    info.nShow = SW_SHOWNORMAL;
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    if (!ShellExecuteExW(&info)) return false;
    if (info.hProcess) CloseHandle(info.hProcess);
    return true;
}

inline std::wstring FormatError(DWORD error) {
    wchar_t* text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                   FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0,
                   (wchar_t*)&text, 0, nullptr);
    std::wstring result = text ? text : L"未知错误";
    if (text) LocalFree(text);
    while (!result.empty() && (result.back() == L'\r' || result.back() == L'\n')) result.pop_back();
    return result;
}

inline bool EnsureDirectory(const std::wstring& path) {
    return pinyin_paths::EnsureDirectoryW(path);
}

inline bool ApplyProgramDataAcl(const std::wstring& path) {
    // SYSTEM/Administrators retain full control. Authenticated users and
    // AppContainer hosts (notably SearchHost) need access to settings and the
    // shared learning dictionary. A DACL alone is insufficient for Low
    // integrity hosts: an unlabeled object defaults to Medium integrity, so
    // also apply an inheritable Low mandatory label.
    PSECURITY_DESCRIPTOR sd = nullptr;
    const wchar_t* sddl =
        L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
        L"(A;OICI;0x1301bf;;;AU)(A;OICI;0x1301bf;;;AC)"
        L"S:(ML;OICI;NW;;;LW)";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl, SDDL_REVISION_1, &sd, nullptr)) return false;
    BOOL ok = SetFileSecurityW(
        path.c_str(), DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION, sd);
    LocalFree(sd);
    return ok != FALSE;
}

inline bool ApplyProgramDataFileAcl(const std::wstring& path) {
    // Existing files do not inherit a label applied later to their directory,
    // so relabel files that Low-integrity hosts may write explicitly as well.
    PSECURITY_DESCRIPTOR sd = nullptr;
    const wchar_t* sddl =
        L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1301bf;;;AU)(A;;0x1301bf;;;AC)"
        L"S:(ML;;NW;;;LW)";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl, SDDL_REVISION_1, &sd, nullptr)) return false;
    BOOL ok = SetFileSecurityW(
        path.c_str(), DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION, sd);
    LocalFree(sd);
    return ok != FALSE;
}

inline bool PrepareProgramData(std::wstring* detail = nullptr) {
    const std::wstring root = pinyin_paths::GetPinyinDataDirectoryW();
    if (!EnsureDirectory(root)) {
        if (detail) *detail = L"无法创建 ProgramData\\PinyinIME";
        return false;
    }
    if (!ApplyProgramDataAcl(root)) {
        if (detail) *detail = L"无法设置 ProgramData\\PinyinIME 目录权限";
        return false;
    }
    if (!pinyin_paths::EnsurePinyinDataDirectoriesW()) {
        if (detail) *detail = L"无法创建运行时数据子目录";
        return false;
    }
    if (!ApplyProgramDataAcl(pinyin_paths::GetPinyinLogsDirectoryW()) ||
        !ApplyProgramDataAcl(pinyin_paths::GetPinyinCacheDirectoryW())) {
        if (detail) *detail = L"无法设置运行时子目录权限";
        return false;
    }
    const std::wstring settings = pinyin_paths::GetPinyinSettingsPathW();
    if (FileExists(settings) && !ApplyProgramDataFileAcl(settings)) {
        if (detail) *detail = L"无法设置 settings.json 权限";
        return false;
    }
    const std::wstring userDict = pinyin_paths::GetPinyinUserDictPathW();
    if (FileExists(userDict) && !ApplyProgramDataFileAcl(userDict)) {
        if (detail) *detail = L"无法设置 user.dict 权限";
        return false;
    }
    const std::wstring userDictLock = pinyin_paths::JoinPath(root, L"user.dict.lock");
    if (FileExists(userDictLock) && !ApplyProgramDataFileAcl(userDictLock)) {
        if (detail) *detail = L"无法设置 user.dict.lock 权限";
        return false;
    }
    return true;
}

inline std::wstring KnownFolderPath(REFKNOWNFOLDERID folderId) {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(folderId, KF_FLAG_CREATE, nullptr, &path)) || !path) {
        return {};
    }
    std::wstring result(path);
    CoTaskMemFree(path);
    return result;
}

inline std::wstring CommonProgramsDirectory() {
    return KnownFolderPath(FOLDERID_CommonPrograms);
}

inline std::wstring PublicDesktopDirectory() {
    return KnownFolderPath(FOLDERID_PublicDesktop);
}

inline std::wstring CurrentUserProgramsDirectory() {
    return KnownFolderPath(FOLDERID_Programs);
}

inline std::wstring CurrentUserDesktopDirectory() {
    return KnownFolderPath(FOLDERID_Desktop);
}

inline void AppendShortcutError(std::wstring* detail, const std::wstring& message) {
    if (!detail) return;
    if (!detail->empty()) *detail += L"\r\n";
    *detail += message;
}

inline bool CreateShellShortcut(const std::wstring& linkPath,
                                const std::wstring& targetPath,
                                const std::wstring& workingDirectory,
                                const std::wstring& description,
                                std::wstring* detail = nullptr) {
    if (linkPath.empty() || targetPath.empty() || workingDirectory.empty()) {
        if (detail) *detail = L"快捷方式参数无效";
        return false;
    }
    const size_t separator = linkPath.find_last_of(L"\\/");
    const std::wstring linkDirectory = separator == std::wstring::npos
        ? std::wstring() : linkPath.substr(0, separator);
    if (linkDirectory.empty() || !DirectoryExists(linkDirectory)) {
        if (detail) *detail = L"快捷方式目录不存在: " + linkDirectory;
        return false;
    }
    if (!DirectoryExists(workingDirectory)) {
        if (detail) *detail = L"快捷方式工作目录不存在: " + workingDirectory;
        return false;
    }
    if (!FileExists(targetPath)) {
        if (detail) *detail = L"快捷方式目标不存在: " + targetPath;
        return false;
    }

    IShellLinkW* shellLink = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
        IID_IShellLinkW, reinterpret_cast<void**>(&shellLink));
    if (FAILED(hr) || !shellLink) {
        if (detail) *detail = L"无法创建 Shell Link COM 对象";
        return false;
    }

    hr = shellLink->SetPath(targetPath.c_str());
    if (SUCCEEDED(hr)) hr = shellLink->SetWorkingDirectory(workingDirectory.c_str());
    if (SUCCEEDED(hr)) hr = shellLink->SetDescription(description.c_str());
    if (SUCCEEDED(hr)) hr = shellLink->SetIconLocation(targetPath.c_str(), 0);

    IPersistFile* persistFile = nullptr;
    if (SUCCEEDED(hr)) {
        hr = shellLink->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&persistFile));
    }

    wchar_t temporaryName[96] = {};
    swprintf_s(temporaryName, L".shortcut-%lu-%llu.tmp",
               GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64()));
    const std::wstring temporaryPath = linkPath + temporaryName;

    if (SUCCEEDED(hr) && persistFile) {
        hr = persistFile->Save(temporaryPath.c_str(), TRUE);
    } else if (SUCCEEDED(hr)) {
        hr = E_NOINTERFACE;
    }
    if (persistFile) persistFile->Release();
    if (shellLink) shellLink->Release();

    if (SUCCEEDED(hr) && !FileExists(temporaryPath)) {
        hr = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    if (SUCCEEDED(hr)) {
        if (FileExists(linkPath)) SetFileAttributesW(linkPath.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!MoveFileExW(temporaryPath.c_str(), linkPath.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            hr = HRESULT_FROM_WIN32(GetLastError());
        }
    }
    DeleteFileW(temporaryPath.c_str());

    if (FAILED(hr) || !FileExists(linkPath)) {
        if (detail) {
            *detail = L"无法创建快捷方式: " + linkPath;
            if (FAILED(hr)) *detail += L"\r\n" + FormatError(static_cast<DWORD>(hr));
        }
        return false;
    }
    return true;
}

inline bool RemoveShortcutFile(const std::wstring& path, std::wstring* detail);

inline bool CreateApplicationShortcuts(const std::wstring& installDirectory,
                                       bool createStartMenu,
                                       bool createDesktop,
                                       std::wstring* detail = nullptr) {
    if (!createStartMenu && !createDesktop) return true;

    HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInitialized = SUCCEEDED(comResult);
    if (FAILED(comResult) && comResult != RPC_E_CHANGED_MODE) {
        if (detail) *detail = L"无法初始化快捷方式 COM 环境: " +
            FormatError(static_cast<DWORD>(comResult));
        return false;
    }

    const std::wstring installDir = NormalizeDir(installDirectory);
    const std::wstring appPath = pinyin_paths::JoinPath(installDir, L"PinyinIME.exe");
    const std::wstring uninstallerPath = pinyin_paths::JoinPath(installDir, L"uninstaller.exe");
    const std::wstring commonPrograms = CommonProgramsDirectory();
    const std::wstring userPrograms = CurrentUserProgramsDirectory();
    const std::wstring publicDesktop = PublicDesktopDirectory();
    const std::wstring userDesktop = CurrentUserDesktopDirectory();
    bool ok = true;
    std::wstring errors;

    auto createWithFallback = [&](const std::wstring& commonRoot,
                                  const std::wstring& userRoot,
                                  const wchar_t* fileName,
                                  const std::wstring& targetPath,
                                  const std::wstring& description) {
        if (commonRoot.empty() && userRoot.empty()) {
            AppendShortcutError(&errors, L"无法定位快捷方式目录: " + std::wstring(fileName));
            return false;
        }
        std::wstring attemptError;
        if (!commonRoot.empty() && CreateShellShortcut(
                pinyin_paths::JoinPath(commonRoot, fileName), targetPath,
                installDir, description, &attemptError)) {
            if (!userRoot.empty()) {
                std::wstring cleanupError;
                RemoveShortcutFile(pinyin_paths::JoinPath(userRoot, fileName), &cleanupError);
            }
            return true;
        }
        if (!attemptError.empty()) AppendShortcutError(&errors, attemptError);
        attemptError.clear();
        if (!userRoot.empty() && CreateShellShortcut(
                pinyin_paths::JoinPath(userRoot, fileName), targetPath,
                installDir, description, &attemptError)) {
            if (!commonRoot.empty()) {
                std::wstring cleanupError;
                RemoveShortcutFile(pinyin_paths::JoinPath(commonRoot, fileName), &cleanupError);
            }
            return true;
        }
        if (!attemptError.empty()) AppendShortcutError(&errors, attemptError);
        return false;
    };

    if (createStartMenu) {
        ok = createWithFallback(commonPrograms, userPrograms,
            L"极简拼音输入法.lnk", appPath, L"极简拼音输入法") && ok;
        ok = createWithFallback(commonPrograms, userPrograms,
            L"卸载极简拼音输入法.lnk", uninstallerPath, L"卸载极简拼音输入法") && ok;
    }
    if (createDesktop) {
        ok = createWithFallback(publicDesktop, userDesktop,
            L"极简拼音输入法.lnk", appPath, L"极简拼音输入法") && ok;
    }

    if (comInitialized) CoUninitialize();
    if (detail && !ok) *detail = errors;
    return ok;
}

inline bool RemoveShortcutFile(const std::wstring& path, std::wstring* detail = nullptr) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return true;
        if (detail) *detail = L"无法访问快捷方式: " + path + L"\r\n" + FormatError(error);
        return false;
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        if (detail) *detail = L"快捷方式路径不是文件: " + path;
        return false;
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(path.c_str())) return true;
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return true;
    if (detail) *detail = L"无法删除快捷方式: " + path + L"\r\n" + FormatError(error);
    return false;
}

inline bool RemoveApplicationShortcuts(std::wstring* detail = nullptr) {
    const std::wstring roots[] = {
        CommonProgramsDirectory(), CurrentUserProgramsDirectory(),
        PublicDesktopDirectory(), CurrentUserDesktopDirectory()
    };

    bool ok = true;
    std::wstring errors;
    std::set<std::wstring> visited;
    for (const std::wstring& root : roots) {
        if (root.empty() || !visited.insert(Lower(root)).second) continue;
        std::wstring attemptError;
        if (!RemoveShortcutFile(pinyin_paths::JoinPath(root, L"极简拼音输入法.lnk"),
                                &attemptError)) {
            ok = false;
            AppendShortcutError(&errors, attemptError);
        }
        attemptError.clear();
        if (!RemoveShortcutFile(pinyin_paths::JoinPath(root, L"卸载极简拼音输入法.lnk"),
                                &attemptError)) {
            ok = false;
            AppendShortcutError(&errors, attemptError);
        }
    }
    if (visited.empty()) {
        if (detail) *detail = L"无法定位开始菜单或桌面目录，快捷方式未清理";
        return false;
    }
    if (detail && !ok) *detail = errors;
    return ok;
}

inline bool CopyFileIfMissing(const std::wstring& source, const std::wstring& target) {
    if (FileExists(target)) return true;
    return CopyFileW(source.c_str(), target.c_str(), FALSE) != FALSE;
}

inline void MigrateLegacyData(const std::wstring& oldInstallDirectory,
                              const std::wstring& detailLog) {
    (void)detailLog;
    PrepareProgramData();
    const std::wstring oldDir = NormalizeDir(oldInstallDirectory);
    if (oldDir.empty()) return;
    const std::wstring oldIni = pinyin_paths::JoinPath(oldDir, L"pinyin_config.ini");
    const std::wstring oldJson = pinyin_paths::JoinPath(oldDir, L"settings.json");
    const std::wstring settings = pinyin_paths::GetPinyinSettingsPathW();
    bool settingsMigrated = FileExists(settings);
    if (!settingsMigrated) {
        if (FileExists(oldJson)) {
            settingsMigrated = CopyFileW(oldJson.c_str(), settings.c_str(), FALSE) != FALSE;
        } else if (FileExists(oldIni)) {
            PinyinSettings migrated;
            if (migrated.loadFromFile(pinyin_paths::Utf8FromWide(oldIni))) {
                settingsMigrated = migrated.saveToFile(pinyin_paths::Utf8FromWide(settings));
            }
        }
    }
    if (settingsMigrated) {
        DeleteFileW(oldIni.c_str());
        DeleteFileW(oldJson.c_str());
    }

    const std::wstring oldUserDict = pinyin_paths::JoinPath(oldDir, L"user.dict");
    if (FileExists(oldUserDict) &&
        CopyFileIfMissing(oldUserDict, pinyin_paths::GetPinyinUserDictPathW())) {
        DeleteFileW(oldUserDict.c_str());
    }
    DeleteFileW(pinyin_paths::JoinPath(oldDir, L"dict.bin").c_str());
    DeleteFileW(pinyin_paths::JoinPath(oldDir, L"dict_hotwords.bin").c_str());
}

inline REGSAM UninstallRegistryViewFlags() {
    return pinyin_platform::CurrentPlatform().native_architecture ==
                   pinyin_platform::Architecture::X86
        ? 0
        : KEY_WOW64_64KEY;
}

inline std::wstring ReadRegistryString(HKEY root, const wchar_t* subkey,
                                       const wchar_t* name) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0,
                      KEY_READ | UninstallRegistryViewFlags(), &key) != ERROR_SUCCESS)
        return {};
    DWORD type = 0, bytes = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(wchar_t)) {
        RegCloseKey(key);
        return {};
    }
    std::vector<wchar_t> value(bytes / sizeof(wchar_t) + 1);
    if (RegQueryValueExW(key, name, nullptr, &type, (BYTE*)value.data(), &bytes) != ERROR_SUCCESS) {
        RegCloseKey(key);
        return {};
    }
    RegCloseKey(key);
    value[bytes / sizeof(wchar_t)] = L'\0';
    return std::wstring(value.data());
}

inline std::wstring InstalledLocation() {
    std::wstring path = ReadRegistryString(HKEY_LOCAL_MACHINE, UninstallKeyPath(), L"InstallLocation");
    return path.empty() ? pinyin_paths::GetPinyinInstallDirectoryW() : NormalizeDir(path);
}

inline std::wstring InstalledVersion() {
    return ReadRegistryString(HKEY_LOCAL_MACHINE, UninstallKeyPath(), L"DisplayVersion");
}

inline std::wstring InstalledVersionDirectory() {
    std::wstring path = ReadRegistryString(
        HKEY_LOCAL_MACHINE, UninstallKeyPath(), L"CurrentVersionDir");
    if (path.empty()) path = InstalledLocation();
    return NormalizeDir(path);
}

inline bool WriteRegistryString(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*)value.c_str(),
        (DWORD)((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

inline uint64_t FileSizeBytes(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
    return ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
}

inline DWORD DirectorySizeKB(const std::wstring& directory) {
    uint64_t total = 0;
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return 0;
    do {
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
        const std::wstring child = pinyin_paths::JoinPath(directory, data.cFileName);
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            total += (uint64_t)DirectorySizeKB(child) * 1024;
        } else {
            total += ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return (DWORD)((total + 1023) / 1024);
}

inline bool WriteUninstallEntry(const std::wstring& installDirectory,
                                const std::wstring& uninstallerPath,
                                const std::wstring& versionDirectory = {},
                                const std::wstring& displayVersion = {}) {
    HKEY key = nullptr;
    DWORD disposition = 0;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, UninstallKeyPath(), 0, nullptr,
            REG_OPTION_NON_VOLATILE, KEY_WRITE | UninstallRegistryViewFlags(),
            nullptr, &key, &disposition) != ERROR_SUCCESS) return false;

    const std::wstring installDir = NormalizeDir(installDirectory);
    const std::wstring versionDir =
        versionDirectory.empty() ? installDir : NormalizeDir(versionDirectory);
    const std::wstring appExe =
        pinyin_paths::JoinPath(versionDir, L"PinyinIME.exe");
    const std::wstring quotedUninstaller = L"\"" + uninstallerPath + L"\"";
    const std::wstring version =
        displayVersion.empty() ? std::wstring(VersionString()) : displayVersion;
    bool ok = true;
    ok &= WriteRegistryString(key, L"DisplayName", L"极简拼音输入法");
    ok &= WriteRegistryString(key, L"Publisher", L"PinyinIME Project");
    ok &= WriteRegistryString(key, L"DisplayVersion", version);
    ok &= WriteRegistryString(key, L"InstallLocation", installDir);
    ok &= WriteRegistryString(key, L"CurrentVersionDir", versionDir);
    ok &= WriteRegistryString(key, L"DisplayIcon", appExe);
    ok &= WriteRegistryString(key, L"UninstallString", quotedUninstaller);
    ok &= WriteRegistryString(key, L"QuietUninstallString", quotedUninstaller + L" /S");
    ok &= WriteRegistryString(key, L"URLInfoAbout", L"https://github.com/whyb/PinYinIME");
    DWORD estimated = DirectorySizeKB(installDir) + DirectorySizeKB(pinyin_paths::GetPinyinDataDirectoryW());
    RegSetValueExW(key, L"EstimatedSize", 0, REG_DWORD, (const BYTE*)&estimated, sizeof(estimated));
    DWORD one = 1;
    RegSetValueExW(key, L"NoModify", 0, REG_DWORD, (const BYTE*)&one, sizeof(one));
    RegSetValueExW(key, L"NoRepair", 0, REG_DWORD, (const BYTE*)&one, sizeof(one));
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    wchar_t date[16];
    swprintf_s(date, L"%04u%02u%02u", now.wYear, now.wMonth, now.wDay);
    WriteRegistryString(key, L"InstallDate", date);
    RegCloseKey(key);
    return ok;
}

inline void DeleteUninstallEntry() {
    const REGSAM viewFlags = UninstallRegistryViewFlags();
    HKEY parent = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
            0, KEY_ALL_ACCESS | viewFlags, &parent) != ERROR_SUCCESS) {
        return;
    }
    RegDeleteTreeW(parent, L"PinyinIME");
    RegDeleteKeyW(parent, L"PinyinIME");
    RegCloseKey(parent);
}

struct ProcessRunResult {
    bool started = false;
    bool timedOut = false;
    DWORD exitCode = 1;
};

inline ProcessRunResult RunHiddenAndWait(const std::wstring& executable,
                                         const std::wstring& arguments,
                                         const std::wstring& workingDirectory,
                                         DWORD timeoutMs) {
    ProcessRunResult result;
    std::wstring command = L"\"" + executable + L"\"";
    if (!arguments.empty()) command += L" " + arguments;
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');
    STARTUPINFOW si = { sizeof(si) };
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    result.started = CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr,
        workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &si, &pi) != FALSE;
    if (!result.started) return result;
    CloseHandle(pi.hThread);
    DWORD wait = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (wait == WAIT_TIMEOUT) {
        result.timedOut = true;
        TerminateProcess(pi.hProcess, 124);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    GetExitCodeProcess(pi.hProcess, &result.exitCode);
    CloseHandle(pi.hProcess);
    return result;
}

inline std::wstring ReadFileTailUtf8(const std::wstring& path, size_t maxBytes = 8192) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0) {
        CloseHandle(file);
        return {};
    }
    const uint64_t bytes = (uint64_t)size.QuadPart > maxBytes
        ? maxBytes : (uint64_t)size.QuadPart;
    LARGE_INTEGER start = {};
    start.QuadPart = size.QuadPart - (LONGLONG)bytes;
    if (!SetFilePointerEx(file, start, nullptr, FILE_BEGIN)) {
        CloseHandle(file);
        return {};
    }
    std::string utf8((size_t)bytes, '\0');
    DWORD read = 0;
    BOOL ok = ReadFile(file, utf8.data(), (DWORD)utf8.size(), &read, nullptr);
    CloseHandle(file);
    if (!ok) return {};
    utf8.resize(read);
    return utf8ToWide(utf8);
}

inline void SignalServiceStopEvent() {
    HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Global\\PinyinIME_EvtStop");
    if (!stop) stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\PinyinIME_EvtStop");
    if (stop) {
        SetEvent(stop);
        CloseHandle(stop);
    }
}

// Defined after the process/path helpers below so it can verify that the
// dictionary service actually exited and terminate only our own service image.
inline bool StopServiceBestEffort(const std::wstring& installDirectory);

inline bool StartHiddenProcess(const std::wstring& executable,
                               const std::wstring& arguments,
                               const std::wstring& workingDirectory) {
    if (!FileExists(executable)) return false;
    std::wstring command = L"\"" + executable + L"\"";
    if (!arguments.empty()) {
        command += L" ";
        command += arguments;
    }
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');
    STARTUPINFOW si = { sizeof(si) };
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    const BOOL started = CreateProcessW(executable.c_str(), buffer.data(), nullptr, nullptr,
        FALSE, CREATE_NO_WINDOW, nullptr,
        workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &si, &pi);
    if (!started) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

inline void ResetServiceStopEvent() {
    HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Global\\PinyinIME_EvtStop");
    if (!stop) stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\PinyinIME_EvtStop");
    if (stop) {
        ResetEvent(stop);
        CloseHandle(stop);
    }
}

inline void StartDictionaryServiceBestEffort(const std::wstring& installDirectory) {
    const std::wstring dir = NormalizeDir(installDirectory);
    if (dir.empty()) return;
    HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE,
        L"Global\\PinyinIME_DictService_SingleInstance");
    if (mutex) {
        CloseHandle(mutex);
        return;
    }
    // The service resets this event during Start(), but clearing it here avoids
    // a race between a freshly started service and the previous stop signal.
    ResetServiceStopEvent();
    StartHiddenProcess(pinyin_paths::JoinPath(dir, L"PinyinIMEDictService.exe"),
                       L"", dir);
}

inline std::wstring TrimProcessText(std::wstring value) {
    const auto notSpace = [](wchar_t c) {
        return c != L' ' && c != L'\t' && c != L'\r' && c != L'\n';
    };
    const auto first = std::find_if(value.begin(), value.end(), notSpace);
    if (first == value.end()) return {};
    const auto last = std::find_if(value.rbegin(), value.rend(), notSpace).base();
    return std::wstring(first, last);
}

inline bool IsZeroFileTime(const FILETIME& value) {
    return value.dwLowDateTime == 0 && value.dwHighDateTime == 0;
}

enum class ProcessIdentityState { Gone, Alive, Unknown };

// Restart Manager reports a PID and its process creation time. Verifying both
// closes the PID-reuse window and also filters entries that exited after the
// last RmGetList call but before the user pressed a button.
inline ProcessIdentityState QueryProcessIdentity(DWORD processId,
                                                const FILETIME& expectedStartTime) {
    if (processId == 0) return ProcessIdentityState::Gone;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                                 FALSE, processId);
    if (!process) {
        const DWORD error = GetLastError();
        if (error == ERROR_INVALID_PARAMETER || error == ERROR_NOT_FOUND) {
            return ProcessIdentityState::Gone;
        }
        return ProcessIdentityState::Unknown;
    }

    FILETIME creation = {}, exitTime = {}, kernel = {}, user = {};
    if (!GetProcessTimes(process, &creation, &exitTime, &kernel, &user)) {
        const DWORD error = GetLastError();
        CloseHandle(process);
        if (error == ERROR_INVALID_PARAMETER || error == ERROR_NOT_FOUND) {
            return ProcessIdentityState::Gone;
        }
        return ProcessIdentityState::Unknown;
    }
    if (!IsZeroFileTime(expectedStartTime) &&
        CompareFileTime(&creation, &expectedStartTime) != 0) {
        CloseHandle(process);
        return ProcessIdentityState::Gone;
    }
    const DWORD wait = WaitForSingleObject(process, 0);
    CloseHandle(process);
    return wait == WAIT_OBJECT_0 ? ProcessIdentityState::Gone
                                 : ProcessIdentityState::Alive;
}

inline std::wstring ExecutablePathForProcess(DWORD processId) {
    if (processId == 0) return {};
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return {};
    std::vector<wchar_t> path(32768);
    DWORD length = static_cast<DWORD>(path.size());
    std::wstring result;
    if (QueryFullProcessImageNameW(process, 0, path.data(), &length)) {
        result.assign(path.data(), length);
    }
    CloseHandle(process);
    return result;
}

inline std::wstring ExecutableNameForProcess(DWORD processId) {
    return FileName(ExecutablePathForProcess(processId));
}

inline bool IsPathSameOrWithinDirectory(const std::wstring& path,
                                        const std::wstring& directory) {
    if (path.empty() || directory.empty()) return false;
    const std::wstring normalizedPath = Lower(NormalizeDir(path));
    const std::wstring normalizedDirectory = Lower(NormalizeDir(directory));
    if (normalizedPath.size() <= normalizedDirectory.size()) return false;
    if (normalizedPath.compare(0, normalizedDirectory.size(),
                               normalizedDirectory) != 0) {
        return false;
    }
    const wchar_t next = normalizedPath[normalizedDirectory.size()];
    return next == L'\\' || next == L'/';
}


inline bool IsOwnImeExecutableName(const std::wstring& name) {
    return _wcsicmp(name.c_str(), L"PinyinIME.exe") == 0 ||
           _wcsicmp(name.c_str(), L"PinyinIMEDictService.exe") == 0 ||
           _wcsicmp(name.c_str(), L"dict_compiler.exe") == 0 ||
           _wcsicmp(name.c_str(), L"uninstaller.exe") == 0;
}

inline bool IsOwnImeProcessPath(const std::wstring& imagePath,
                                const std::vector<std::wstring>& directories) {
    if (!IsOwnImeExecutableName(FileName(imagePath))) return false;
    for (const auto& directory : directories) {
        if (IsPathSameOrWithinDirectory(imagePath, directory)) return true;
    }
    return false;
}

inline void EnablePrivilegeBestEffort(LPCWSTR privilegeName) {
    if (!privilegeName || !*privilegeName) return;
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
            TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return;
    }
    LUID luid = {};
    if (LookupPrivilegeValueW(nullptr, privilegeName, &luid)) {
        TOKEN_PRIVILEGES privileges = {};
        privileges.PrivilegeCount = 1;
        privileges.Privileges[0].Luid = luid;
        privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(token, FALSE, &privileges, sizeof(privileges), nullptr, nullptr);
    }
    CloseHandle(token);
}

inline void EnableDebugPrivilegeBestEffort() {
    EnablePrivilegeBestEffort(SE_DEBUG_NAME);
}

inline void EnableRestartExplorerPrivilegesBestEffort() {
    // CreateProcessAsUser/CreateProcessWithToken run with the captured
    // explorer token. Elevated administrators normally need SeImpersonate;
    // other privileges are enabled when the account has them.
    EnablePrivilegeBestEffort(SE_DEBUG_NAME);
    EnablePrivilegeBestEffort(SE_IMPERSONATE_NAME);
    EnablePrivilegeBestEffort(SE_ASSIGNPRIMARYTOKEN_NAME);
    EnablePrivilegeBestEffort(SE_INCREASE_QUOTA_NAME);
}

inline bool IsExplorerProcessInfo(const RM_PROCESS_INFO& process) {
    const std::wstring imagePath = ExecutablePathForProcess(process.Process.dwProcessId);
    if (!imagePath.empty()) {
        return _wcsicmp(FileName(imagePath).c_str(), L"explorer.exe") == 0;
    }
    const std::wstring appName = TrimProcessText(process.strAppName);
    return _wcsicmp(FileName(appName).c_str(), L"explorer.exe") == 0;
}

inline bool ContainsExplorerProcess(const std::vector<RM_PROCESS_INFO>& processes) {
    for (const auto& process : processes) {
        if (IsExplorerProcessInfo(process)) return true;
    }
    return false;
}

inline std::wstring WindowsExplorerExecutablePath() {
    std::vector<wchar_t> windowsDirectory(32768);
    const UINT length = GetWindowsDirectoryW(
        windowsDirectory.data(), static_cast<UINT>(windowsDirectory.size()));
    if (length == 0 || length >= windowsDirectory.size()) return {};
    const std::wstring path = pinyin_paths::JoinPath(
        std::wstring(windowsDirectory.data(), length), L"explorer.exe");
    return FileExists(path) ? path : std::wstring();
}

inline std::wstring FindExplorerExecutablePath(const RM_PROCESS_INFO& process) {
    std::wstring imagePath = ExecutablePathForProcess(process.Process.dwProcessId);
    if (!imagePath.empty() &&
        _wcsicmp(FileName(imagePath).c_str(), L"explorer.exe") == 0 &&
        FileExists(imagePath)) {
        return imagePath;
    }

    imagePath = TrimProcessText(process.strAppName);
    if (!imagePath.empty() &&
        _wcsicmp(FileName(imagePath).c_str(), L"explorer.exe") == 0 &&
        FileExists(imagePath)) {
        return imagePath;
    }

    // Never assume the Windows drive is C:. Resolve the live executable path
    // first and only use the Windows API result as a non-hardcoded fallback.
    return WindowsExplorerExecutablePath();
}

struct ExplorerRestartTarget {
    std::wstring executablePath;
    unique_handle token;
    DWORD sessionId = 0;
    DWORD sourceProcessId = 0;
    FILETIME sourceStartTime = {};

    ExplorerRestartTarget() = default;
    ExplorerRestartTarget(const ExplorerRestartTarget&) = delete;
    ExplorerRestartTarget& operator=(const ExplorerRestartTarget&) = delete;
    ExplorerRestartTarget(ExplorerRestartTarget&&) noexcept = default;
    ExplorerRestartTarget& operator=(ExplorerRestartTarget&&) noexcept = default;
};

inline unique_handle CapturePrimaryTokenForProcess(DWORD processId) {
    unique_handle process(OpenProcess(
        PROCESS_QUERY_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION,
        FALSE, processId));
    if (!process.valid()) return unique_handle();

    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(process.get(),
            TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY,
            &rawToken)) {
        return unique_handle();
    }
    unique_handle processToken(rawToken);

    HANDLE rawPrimaryToken = nullptr;
    if (!DuplicateTokenEx(processToken.get(), MAXIMUM_ALLOWED, nullptr,
            SecurityImpersonation, TokenPrimary, &rawPrimaryToken)) {
        return unique_handle();
    }
    return unique_handle(rawPrimaryToken);
}

inline bool CaptureExplorerRestartTargets(
        const std::vector<RM_PROCESS_INFO>& processes,
        std::vector<RM_PROCESS_INFO>* explorerProcesses,
        std::vector<ExplorerRestartTarget>* restartTargets,
        std::wstring* error) {
    explorerProcesses->clear();
    restartTargets->clear();

    std::set<DWORD> seenProcessIds;
    std::set<DWORD> seenSessionIds;
    for (const auto& process : processes) {
        if (!IsExplorerProcessInfo(process)) continue;
        const DWORD processId = process.Process.dwProcessId;
        if (processId == 0 || !seenProcessIds.insert(processId).second) continue;

        explorerProcesses->push_back(process);
        ExplorerRestartTarget target;
        target.sourceProcessId = processId;
        target.sourceStartTime = process.Process.ProcessStartTime;
        target.executablePath = FindExplorerExecutablePath(process);
        if (target.executablePath.empty()) {
            if (error) {
                *error = L"无法获取 explorer.exe 的可执行文件路径，已取消强制结束。";
            }
            explorerProcesses->clear();
            restartTargets->clear();
            return false;
        }

        target.token = CapturePrimaryTokenForProcess(processId);
        if (!target.token.valid()) {
            if (error) {
                *error = L"无法保存 explorer.exe 的原用户启动令牌，已取消强制结束。";
            }
            explorerProcesses->clear();
            restartTargets->clear();
            return false;
        }

        if (!ProcessIdToSessionId(processId, &target.sessionId)) {
            DWORD bytes = 0;
            if (!GetTokenInformation(target.token.get(), TokenSessionId,
                    &target.sessionId, sizeof(target.sessionId), &bytes)) {
                target.sessionId = 0;
            }
        }

        // explorer.exe is normally one shell per session. Keep one captured
        // identity per session while still terminating every matching shell.
        if (target.sessionId != 0 &&
            !seenSessionIds.insert(target.sessionId).second) {
            continue;
        }
        restartTargets->push_back(std::move(target));
    }
    return true;
}

inline bool IsExplorerRunningInSession(DWORD sessionId) {
    if (sessionId == 0) return false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"explorer.exe") != 0) continue;
            DWORD processSessionId = 0;
            if (ProcessIdToSessionId(entry.th32ProcessID, &processSessionId) &&
                processSessionId == sessionId) {
                found = true;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

inline bool StopExplorerProcessesInSession(DWORD sessionId) {
    if (sessionId == 0) return true;
    for (int attempt = 0; attempt < 3; ++attempt) {
        std::vector<DWORD> processIds;
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W entry = {};
            entry.dwSize = sizeof(entry);
            if (Process32FirstW(snapshot, &entry)) {
                do {
                    if (_wcsicmp(entry.szExeFile, L"explorer.exe") != 0 ||
                        entry.th32ProcessID == GetCurrentProcessId()) {
                        continue;
                    }
                    DWORD processSessionId = 0;
                    if (ProcessIdToSessionId(entry.th32ProcessID, &processSessionId) &&
                        processSessionId == sessionId) {
                        processIds.push_back(entry.th32ProcessID);
                    }
                } while (Process32NextW(snapshot, &entry));
            }
            CloseHandle(snapshot);
        }
        if (processIds.empty()) return true;

        bool requested = false;
        for (DWORD processId : processIds) {
            unique_handle process(OpenProcess(
                PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                FALSE, processId));
            if (!process.valid()) continue;
            if (TerminateProcess(process.get(), 1)) {
                requested = true;
                WaitForSingleObject(process.get(), 3000);
            }
        }
        if (!requested) return false;
        Sleep(200);
    }
    return !IsExplorerRunningInSession(sessionId);
}

inline bool LaunchCapturedExplorer(const ExplorerRestartTarget& target,
                                   std::wstring* error = nullptr) {
    if (target.executablePath.empty() || !target.token.valid()) {
        if (error) *error = L"缺少 explorer.exe 的路径或原用户令牌。";
        return false;
    }

    EnableRestartExplorerPrivilegesBestEffort();

    LPVOID environment = nullptr;
    DWORD creationFlags = CREATE_NEW_PROCESS_GROUP;
    if (CreateEnvironmentBlock(&environment, target.token.get(), FALSE)) {
        creationFlags |= CREATE_UNICODE_ENVIRONMENT;
    }

    const std::wstring commandLine = L"\"" + target.executablePath + L"\"";
    auto makeCommandBuffer = [&commandLine]() {
        std::vector<wchar_t> buffer(commandLine.begin(), commandLine.end());
        buffer.push_back(L'\0');
        return buffer;
    };

    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    startup.lpDesktop = const_cast<LPWSTR>(L"winsta0\\default");
    PROCESS_INFORMATION processInfo = {};
    const std::wstring workingDirectory = ParentDirectory(target.executablePath);
    const wchar_t* workingDirectoryPtr =
        workingDirectory.empty() ? nullptr : workingDirectory.c_str();

    std::vector<wchar_t> commandBuffer = makeCommandBuffer();
    BOOL launched = CreateProcessAsUserW(
        target.token.get(), target.executablePath.c_str(), commandBuffer.data(),
        nullptr, nullptr, FALSE, creationFlags, environment,
        workingDirectoryPtr, &startup, &processInfo);
    DWORD launchError = launched ? ERROR_SUCCESS : GetLastError();

    DWORD currentSessionId = 0;
    const bool haveCurrentSession =
        ProcessIdToSessionId(GetCurrentProcessId(), &currentSessionId) != FALSE;
    const bool canFallbackToWithToken =
        target.sessionId == 0 || !haveCurrentSession ||
        target.sessionId == currentSessionId;
    if (!launched) {
        if (!canFallbackToWithToken) {
            if (environment) DestroyEnvironmentBlock(environment);
            if (error) *error = FormatError(launchError);
            return false;
        }
        commandBuffer = makeCommandBuffer();
        ZeroMemory(&processInfo, sizeof(processInfo));
        launched = CreateProcessWithTokenW(
            target.token.get(), LOGON_WITH_PROFILE,
            target.executablePath.c_str(), commandBuffer.data(),
            creationFlags, environment, workingDirectoryPtr,
            &startup, &processInfo);
        if (!launched) launchError = GetLastError();
    }

    if (environment) DestroyEnvironmentBlock(environment);
    if (!launched) {
        if (error) *error = FormatError(launchError);
        return false;
    }
    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    return true;
}

// Pure formatting helper used by the occupancy dialog.
inline std::wstring FormatProcessDisplayName(
        const std::wstring& appName,
        const std::wstring& executableName,
        const std::vector<std::wstring>& serviceNames = {}) {
    std::wstring friendly = TrimProcessText(appName);
    const std::wstring executable = FileName(TrimProcessText(executableName));

    // Some RM providers put the image path in strAppName. Do not show the same
    // executable twice when that path is the only "friendly" value available.
    if (!friendly.empty() && !executable.empty() &&
        _wcsicmp(FileName(friendly).c_str(), executable.c_str()) == 0) {
        friendly = executable;
    }
    if (friendly.empty()) friendly = executable;
    if (friendly.empty()) friendly = L"未知程序";

    std::wstring details;
    if (!executable.empty() && _wcsicmp(friendly.c_str(), executable.c_str()) != 0) {
        details = executable;
    }

    std::set<std::wstring> serviceKeys;
    std::vector<std::wstring> services;
    for (const auto& rawService : serviceNames) {
        const std::wstring service = TrimProcessText(rawService);
        if (service.empty()) continue;
        if (serviceKeys.insert(Lower(service)).second) services.push_back(service);
    }
    if (!services.empty()) {
        if (!details.empty()) details += L"；";
        details += L"服务: ";
        for (size_t i = 0; i < services.size(); ++i) {
            if (i != 0) details += L", ";
            details += services[i];
        }
    }
    return details.empty() ? friendly : friendly + L"（" + details + L"）";
}

inline std::wstring BuildOccupiedProcessList(
        const std::vector<RM_PROCESS_INFO>& processes) {
    struct DisplayGroup {
        std::wstring key;
        std::wstring friendlyName;
        std::wstring executableName;
        std::set<std::wstring> serviceKeys;
        std::set<std::wstring> services;
    };

    std::vector<DisplayGroup> groups;
    for (const auto& process : processes) {
        const std::wstring appName = TrimProcessText(process.strAppName);
        const std::wstring executable =
            ExecutableNameForProcess(process.Process.dwProcessId);
        const std::wstring service = TrimProcessText(process.strServiceShortName);
        const std::wstring rawKey = !executable.empty()
            ? L"exe:" + Lower(executable)
            : !appName.empty() ? L"app:" + Lower(FileName(appName))
                               : L"service:" + Lower(service);
        const std::wstring key = rawKey.empty() ? L"unknown" : rawKey;

        auto group = std::find_if(groups.begin(), groups.end(),
            [&](const DisplayGroup& item) {
                return _wcsicmp(item.key.c_str(), key.c_str()) == 0;
            });
        if (group == groups.end()) {
            DisplayGroup item;
            item.key = key;
            item.friendlyName = appName;
            item.executableName = executable;
            groups.push_back(std::move(item));
            group = groups.end() - 1;
        }
        if (group->friendlyName.empty() && !appName.empty()) {
            group->friendlyName = appName;
        }
        if (group->executableName.empty() && !executable.empty()) {
            group->executableName = executable;
        }
        if (!service.empty() &&
            group->serviceKeys.insert(Lower(service)).second) {
            group->services.insert(service);
        }
    }

    std::wstring list;
    for (const auto& group : groups) {
        const std::vector<std::wstring> services(
            group.services.begin(), group.services.end());
        list += L"• " + FormatProcessDisplayName(
            group.friendlyName, group.executableName, services) + L"\n";
    }
    return list;
}

struct ProcessTerminationResult {
    size_t terminated = 0;
    size_t alreadyExited = 0;
    size_t failed = 0;
};

enum class ProcessTerminationOutcome { Terminated, AlreadyExited, Failed };

inline ProcessTerminationOutcome TerminateRestartManagerProcess(
        const RM_PROCESS_INFO& processInfo) {
    const DWORD processId = processInfo.Process.dwProcessId;
    if (processId == 0) {
        return ProcessTerminationOutcome::AlreadyExited;
    }
    // A live protected process (normally the installer itself) must never be
    // reported as already exited. Callers that reach this point should fall
    // back to the reboot path instead of spinning forever.
    if (processId == GetCurrentProcessId()) {
        return ProcessTerminationOutcome::Failed;
    }

    HANDLE process = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION |
                                 SYNCHRONIZE, FALSE, processId);
    if (!process) {
        return QueryProcessIdentity(processId, processInfo.Process.ProcessStartTime) ==
                       ProcessIdentityState::Gone
            ? ProcessTerminationOutcome::AlreadyExited
            : ProcessTerminationOutcome::Failed;
    }

    FILETIME creation = {}, exitTime = {}, kernel = {}, user = {};
    if (!GetProcessTimes(process, &creation, &exitTime, &kernel, &user)) {
        const DWORD error = GetLastError();
        CloseHandle(process);
        return error == ERROR_INVALID_PARAMETER || error == ERROR_NOT_FOUND
            ? ProcessTerminationOutcome::AlreadyExited
            : ProcessTerminationOutcome::Failed;
    }
    if (!IsZeroFileTime(processInfo.Process.ProcessStartTime) &&
        CompareFileTime(&creation, &processInfo.Process.ProcessStartTime) != 0) {
        CloseHandle(process);
        return ProcessTerminationOutcome::AlreadyExited;
    }
    if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
        CloseHandle(process);
        return ProcessTerminationOutcome::AlreadyExited;
    }

    const BOOL requested = TerminateProcess(process, 1);
    const DWORD wait = WaitForSingleObject(process, requested ? 5000 : 500);
    CloseHandle(process);
    if (wait == WAIT_OBJECT_0) {
        return requested ? ProcessTerminationOutcome::Terminated
                         : ProcessTerminationOutcome::AlreadyExited;
    }
    return ProcessTerminationOutcome::Failed;
}

inline ProcessTerminationResult ForceTerminateOccupiedProcesses(
        const std::vector<RM_PROCESS_INFO>& processes) {
    ProcessTerminationResult result;
    for (const auto& process : processes) {
        switch (TerminateRestartManagerProcess(process)) {
        case ProcessTerminationOutcome::Terminated:
            ++result.terminated;
            break;
        case ProcessTerminationOutcome::AlreadyExited:
            ++result.alreadyExited;
            break;
        case ProcessTerminationOutcome::Failed:
            ++result.failed;
            break;
        }
    }
    return result;
}

inline bool IsProductInstallerProcessPath(const std::wstring& path) {
    if (path.empty()) return false;
    const std::wstring name = Lower(FileName(path));
    return name == L"installer.exe" || name == L"uninstaller.exe" ||
           name.rfind(L"pinyinime-setup-", 0) == 0 ||
           name.rfind(L"pinyinime-uninstall", 0) == 0;
}

inline std::set<DWORD> CollectProtectedRestartManagerProcessIds() {
    std::set<DWORD> protectedIds;
    const DWORD currentId = GetCurrentProcessId();
    protectedIds.insert(currentId);

    std::wstring currentImage;
    std::vector<wchar_t> currentBuffer(MAX_PATH);
    for (;;) {
        const DWORD length = GetModuleFileNameW(
            nullptr, currentBuffer.data(), static_cast<DWORD>(currentBuffer.size()));
        if (length == 0) break;
        if (length < currentBuffer.size() - 1) {
            currentImage.assign(currentBuffer.data(), length);
            break;
        }
        currentBuffer.resize(currentBuffer.size() * 2);
    }

    std::vector<std::pair<DWORD, DWORD>> parents;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry = {};
        entry.dwSize = sizeof(entry);
        if (Process32FirstW(snapshot, &entry)) {
            do {
                parents.emplace_back(entry.th32ProcessID, entry.th32ParentProcessID);
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
    }

    // Protect other live copies of this exact setup executable.
    if (!currentImage.empty()) {
        for (const auto& item : parents) {
            if (item.first == currentId) continue;
            const std::wstring image = ExecutablePathForProcess(item.first);
            if (!image.empty() && _wcsicmp(image.c_str(), currentImage.c_str()) == 0) {
                protectedIds.insert(item.first);
            }
        }
    }

    // Protect a setup/uninstaller parent chain, but never treat explorer.exe
    // (the normal interactive parent) as protected.
    DWORD cursor = currentId;
    for (int depth = 0; depth < 16; ++depth) {
        DWORD parent = 0;
        for (const auto& item : parents) {
            if (item.first == cursor) {
                parent = item.second;
                break;
            }
        }
        if (parent == 0 || parent == cursor || protectedIds.count(parent) != 0) break;
        const std::wstring image = ExecutablePathForProcess(parent);
        if (IsProductInstallerProcessPath(image)) protectedIds.insert(parent);
        cursor = parent;
    }
    return protectedIds;
}

enum class OwnProcessKind { None, DictionaryService, OtherImeExecutable };

struct OwnProcessTerminationResult {
    size_t matched = 0;
    size_t handled = 0;
};

// Classifies a Restart Manager entry using its image path when available and
// the known service short name as a fallback.
inline OwnProcessKind ClassifyOwnProcessMetadata(
        const std::wstring& imagePath,
        const std::wstring& serviceShortName,
        const std::vector<std::wstring>& directories) {
    if (!imagePath.empty()) {
        if (!IsOwnImeProcessPath(imagePath, directories)) {
            return OwnProcessKind::None;
        }
        const std::wstring fileName = FileName(imagePath);
        if (_wcsicmp(fileName.c_str(), L"PinyinIMEDictService.exe") == 0 ||
            _wcsicmp(TrimProcessText(serviceShortName).c_str(),
                     L"PinyinIME Dict Service") == 0) {
            return OwnProcessKind::DictionaryService;
        }
        return OwnProcessKind::OtherImeExecutable;
    }
    return OwnProcessKind::None;
}

inline OwnProcessKind ClassifyOwnProcess(
        const RM_PROCESS_INFO& process,
        const std::vector<std::wstring>& directories,
        std::wstring* imagePath) {
    *imagePath = ExecutablePathForProcess(process.Process.dwProcessId);
    return ClassifyOwnProcessMetadata(*imagePath,
                                      TrimProcessText(process.strServiceShortName),
                                      directories);
}

inline DWORD FindServiceProcessId() {
    DWORD processId = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"PinyinIMEDictService.exe") == 0) {
                processId = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return processId;
}

inline std::wstring PreferDirectoryForProcess(
        DWORD processId,
        const std::vector<std::wstring>& directories) {
    if (processId == 0) return {};
    const std::wstring imagePath = ExecutablePathForProcess(processId);
    for (const auto& directory : directories) {
        if (IsPathSameOrWithinDirectory(imagePath, directory)) return directory;
    }
    return {};
}

inline bool IsDictionaryServiceRunning() {
    HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE,
        L"Global\\PinyinIME_DictService_SingleInstance");
    if (mutex) {
        CloseHandle(mutex);
        return true;
    }
    return false;
}

// Mirror the uninstaller shutdown path, but confirm the service is gone. If the
// old build lacks a working stop event or runs as SYSTEM, terminate only the
// PinyinIMEDictService.exe image that lives under this install directory.
inline bool StopServiceBestEffort(const std::wstring& installDirectory) {
    const std::wstring dir = NormalizeDir(installDirectory);
    if (dir.empty()) return !IsDictionaryServiceRunning();
    EnableDebugPrivilegeBestEffort();
    const std::wstring pinyinExe = pinyin_paths::JoinPath(dir, L"PinyinIME.exe");
    if (FileExists(pinyinExe)) {
        RunHiddenAndWait(pinyinExe,
            L"--maintenance-stop-service --install-dir " + pinyin_paths::QuoteCommandLineArgument(dir),
            dir, 12000);
    }
    SignalServiceStopEvent();
    auto waitStopped = [](DWORD timeoutMs) {
        const ULONGLONG start = GetTickCount64();
        while (GetTickCount64() - start < timeoutMs) {
            if (!IsDictionaryServiceRunning()) return true;
            Sleep(200);
        }
        return !IsDictionaryServiceRunning();
    };
    if (waitStopped(8000)) return true;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry = {};
        entry.dwSize = sizeof(entry);
        if (Process32FirstW(snapshot, &entry)) {
            do {
                if (_wcsicmp(entry.szExeFile, L"PinyinIMEDictService.exe") != 0) {
                    continue;
                }
                const std::wstring imagePath = ExecutablePathForProcess(entry.th32ProcessID);
                if (!IsPathSameOrWithinDirectory(imagePath, dir)) continue;
                HANDLE process = OpenProcess(
                    PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                    FALSE, entry.th32ProcessID);
                if (!process) continue;
                TerminateProcess(process, 0);
                WaitForSingleObject(process, 3000);
                CloseHandle(process);
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
    }
    SignalServiceStopEvent();
    return waitStopped(5000);
}

// Terminates only this product's own executables. Dictionary-service processes
// are first shut down through the same maintenance-stop path used by the
// uninstaller; remaining own executables are terminated directly. Any non-product
// process is left untouched so the caller can show the existing dialog.
inline OwnProcessTerminationResult TerminateOwnProcesses(
        const std::vector<RM_PROCESS_INFO>& processes,
        const std::vector<std::wstring>& directories,
        std::set<std::wstring>& failedPaths) {
    OwnProcessTerminationResult result;
    std::vector<RM_PROCESS_INFO> ownProcesses;
    std::wstring serviceDirectory;
    bool dictionaryServiceOccupied = false;

    // Required to query and terminate the machine-wide dictionary service,
    // which normally runs as SYSTEM.
    EnableDebugPrivilegeBestEffort();

    for (const auto& process : processes) {
        std::wstring imagePath;
        const OwnProcessKind kind = ClassifyOwnProcess(process, directories, &imagePath);
        if (kind == OwnProcessKind::None) continue;

        const std::wstring key = imagePath.empty()
            ? Lower(L"service:" + TrimProcessText(process.strServiceShortName))
            : Lower(imagePath);
        if (failedPaths.find(key) != failedPaths.end()) continue;

        if (kind == OwnProcessKind::DictionaryService) {
            dictionaryServiceOccupied = true;
            if (!imagePath.empty()) serviceDirectory = ParentDirectory(imagePath);
        }
        ownProcesses.push_back(process);
    }

    if (!dictionaryServiceOccupied) serviceDirectory.clear();
    if (dictionaryServiceOccupied && serviceDirectory.empty()) {
        for (const auto& directory : directories) {
            if (FileExists(pinyin_paths::JoinPath(directory, L"PinyinIMEDictService.exe"))) {
                serviceDirectory = directory;
                break;
            }
        }
    }

    if (!serviceDirectory.empty()) {
        SignalServiceStopEvent();
        StopServiceBestEffort(serviceDirectory);
        SignalServiceStopEvent();
    }

    result.matched = ownProcesses.size();
    if (ownProcesses.empty()) return result;

    const ProcessTerminationResult termination =
        ForceTerminateOccupiedProcesses(ownProcesses);
    result.handled = termination.terminated + termination.alreadyExited;

    for (const auto& process : ownProcesses) {
        if (QueryProcessIdentity(process.Process.dwProcessId,
                process.Process.ProcessStartTime) != ProcessIdentityState::Alive) {
            continue;
        }
        const std::wstring imagePath =
            ExecutablePathForProcess(process.Process.dwProcessId);
        failedPaths.insert(imagePath.empty()
            ? Lower(L"service:" + TrimProcessText(process.strServiceShortName))
            : Lower(imagePath));
    }
    return result;
}

inline std::wstring BuildForceEndFailureNotice(
        const ProcessTerminationResult& result) {
    if (result.failed == 0) return {};
    std::wstring notice = result.terminated > 0
        ? L"部分占用进程未能强制结束。"
        : L"占用进程未能强制结束。";
    notice += L"\n有 " + std::to_wstring(result.failed) +
              L" 个占用进程仍未能结束，正在重新检查当前占用。\n\n";
    return notice;
}

inline bool OpenRestartManagerSession(const std::vector<std::wstring>& files,
                                      DWORD* session) {
    *session = 0;
    wchar_t key[CCH_RM_SESSION_KEY + 1] = {};
    DWORD newSession = 0;
    if (RmStartSession(&newSession, 0, key) != ERROR_SUCCESS) return false;

    std::vector<LPCWSTR> paths;
    paths.reserve(files.size());
    for (const auto& file : files) paths.push_back(file.c_str());
    if (RmRegisterResources(newSession, static_cast<UINT>(paths.size()), paths.data(),
                            0, nullptr, 0, nullptr) != ERROR_SUCCESS) {
        RmEndSession(newSession);
        return false;
    }
    *session = newSession;
    return true;
}

inline void CloseRestartManagerSession(DWORD& session) {
    if (session != 0) {
        RmEndSession(session);
        session = 0;
    }
}

inline bool QueryRestartManagerProcesses(DWORD session,
                                         std::vector<RM_PROCESS_INFO>* processes) {
    processes->clear();
    for (;;) {
        UINT needed = 0;
        UINT count = 0;
        DWORD reason = 0;
        DWORD result = RmGetList(session, &needed, &count, nullptr, &reason);
        if (result == ERROR_SUCCESS && needed == 0) return true;
        if (result != ERROR_MORE_DATA && result != ERROR_SUCCESS) return false;
        if (needed == 0) return true;

        std::vector<RM_PROCESS_INFO> buffer(needed);
        count = needed;
        result = RmGetList(session, &needed, &count, buffer.data(), &reason);
        if (result == ERROR_MORE_DATA) continue;
        if (result != ERROR_SUCCESS) return false;
        buffer.resize(count);
        *processes = std::move(buffer);
        return true;
    }
}

class RestartManagerSession {
public:
    RestartManagerSession() = default;
    ~RestartManagerSession() { RestartApplications(); End(); }
    RestartManagerSession(const RestartManagerSession&) = delete;
    RestartManagerSession& operator=(const RestartManagerSession&) = delete;

    bool Open(const std::vector<std::wstring>& files) {
        registeredFiles_.clear();
        for (const auto& file : files) {
            if (FileExists(file)) registeredFiles_.push_back(file);
        }
        if (registeredFiles_.empty()) return true;

        // Validate that Restart Manager is available up front, but do not keep
        // this session for occupancy checks. Every check below uses a new one.
        DWORD probe = 0;
        if (!OpenRestartManagerSession(registeredFiles_, &probe)) return false;
        CloseRestartManagerSession(probe);
        return true;
    }

    enum class Resolution {
        Proceed,
        ContinueWithPendingReboot,
        DeferredReplacementRequired,
        RebootCleanup,
        Cancelled,
        Failed
    };

    struct AutoCloseOptions {
        std::vector<std::wstring> directories;
    };

    Resolution Resolve(HWND owner, const wchar_t* actionName = L"安装",
                       bool uninstallMode = false,
                       const AutoCloseOptions* autoClose = nullptr,
                       bool replacementMode = false,
                       bool silentForce = false) {
        if (registeredFiles_.empty()) return Resolution::Proceed;

        std::wstring forceFailureNotice;
        int silentForceFailures = 0;
        bool forceReplacementApproved = false;
        for (;;) {
            DWORD session = 0;
            std::vector<RM_PROCESS_INFO> processes;
            if (!OpenRestartManagerSession(registeredFiles_, &session) ||
                !QueryRestartManagerProcesses(session, &processes)) {
                CloseRestartManagerSession(session);
                return Resolution::Failed;
            }

            const std::set<DWORD> protectedIds =
                CollectProtectedRestartManagerProcessIds();
            std::vector<RM_PROCESS_INFO> relevant;
            bool selfProtectedOccupied = false;
            bool protectedProcessOccupied = false;
            for (const auto& process : processes) {
                // The running uninstaller always owns its own executable. It must
                // never block the UI; its file is scheduled for reboot cleanup by
                // the normal delete fallback after this process exits.
                if (uninstallMode &&
                    process.Process.dwProcessId == GetCurrentProcessId()) {
                    continue;
                }
                // RmGetList can contain a process that has exited since the call.
                // Skip only entries whose PID and creation time prove they are
                // gone; access-denied entries remain visible rather than clearing
                // the lock warning incorrectly.
                if (QueryProcessIdentity(process.Process.dwProcessId,
                        process.Process.ProcessStartTime) == ProcessIdentityState::Gone) {
                    continue;
                }
                if (protectedIds.count(process.Process.dwProcessId) != 0) {
                    // The current process can never terminate itself. In normal
                    // UI mode hand off to a headless installer; in headless
                    // silentForce mode a stale copy of the setup can be treated
                    // like any other occupying process, exactly as the v0.1.5
                    // force-close flow did.
                    if (process.Process.dwProcessId == GetCurrentProcessId()) {
                        selfProtectedOccupied = true;
                        continue;
                    }
                    if (silentForce) {
                        relevant.push_back(process);
                        continue;
                    }
                    protectedProcessOccupied = true;
                    continue;
                }
                relevant.push_back(process);
            }
            if (selfProtectedOccupied || protectedProcessOccupied) {
                CloseRestartManagerSession(session);
                return uninstallMode
                    ? Resolution::RebootCleanup
                    : Resolution::DeferredReplacementRequired;
            }
            if (!uninstallMode && autoClose && !autoClose->directories.empty()) {
                const OwnProcessTerminationResult own =
                    TerminateOwnProcesses(relevant, autoClose->directories,
                                          autoCloseFailedPaths_);
                if (own.matched > 0) {
                    CloseRestartManagerSession(session);
                    Sleep(own.handled > 0 ? 800 : 200);
                    continue;
                }
            }

            if (relevant.empty()) {
                CloseRestartManagerSession(session);
                return Resolution::Proceed;
            }

            const bool explorerPresent = ContainsExplorerProcess(relevant);
            const std::wstring list = BuildOccupiedProcessList(relevant);

            // Replacement installation always performs a real uninstall before
            // copying the new tree. Never enter the legacy mixed-file pending
            // reboot path from here.
            if (silentForce || replacementMode) {
                std::wstring content =
                    L"以下程序正在使用旧版本的极简拼音输入法：\n\n" + list;
                if (!forceFailureNotice.empty()) {
                    content = forceFailureNotice + content;
                    forceFailureNotice.clear();
                }
                content +=
                    L"\n\n替换安装会先显式卸载旧版本，再在干净目录中安装新版本；\n"
                    L"settings.json 和 user.dict 会自动保留。\n\n"
                    L"关闭占用程序并卸载后安装(无需重启)：\n"
                    L"立即强制关闭上述程序；点击前请先保存并处理好所有尚未保存的内容，\n"
                    L"未保存的数据可能丢失。\n"
                    L"取消：保持当前安装不变。";
                if (explorerPresent) {
                    content +=
                        L"\n若占用列表包含 explorer.exe，文件清理完成后会按原用户重新启动。";
                }

                if (silentForce || (replacementMode && forceReplacementApproved)) {
                    std::vector<RM_PROCESS_INFO> explorerProcesses;
                    std::vector<ExplorerRestartTarget> capturedTargets;
                    std::wstring captureError;
                    if (explorerPresent &&
                        !CaptureExplorerRestartTargets(relevant, &explorerProcesses,
                                                       &capturedTargets, &captureError)) {
                        CloseRestartManagerSession(session);
                        const std::wstring message =
                            L"[Installer] " + captureError + L"\n";
                        OutputDebugStringW(message.c_str());
                        return Resolution::Failed;
                    }
                    CloseRestartManagerSession(session);
                    const ProcessTerminationResult termination =
                        ForceTerminateOccupiedProcesses(relevant);
                    for (auto& target : capturedTargets) {
                        if (QueryProcessIdentity(target.sourceProcessId,
                                target.sourceStartTime) == ProcessIdentityState::Gone) {
                            RememberExplorerRestartTarget(std::move(target));
                        }
                    }
                    Sleep(termination.terminated > 0 ? 800 : 200);
                    if (termination.failed > 0) {
                        ++silentForceFailures;
                        if (silentForceFailures >= 3) return Resolution::Failed;
                    }
                    continue;
                }

                TASKDIALOG_BUTTON replacementButtons[] = {
                    { 1002, L"关闭占用程序并卸载后安装(无需重启)" }
                };
                const std::wstring windowTitle =
                    std::wstring(L"极简拼音输入法") + actionName + L"程序";
                TASKDIALOGCONFIG config = {};
                config.cbSize = sizeof(config);
                config.hwndParent = owner;
                config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
                config.pszWindowTitle = windowTitle.c_str();
                config.pszMainIcon = TD_WARNING_ICON;
                config.pszMainInstruction = L"部分文件正在被使用";
                config.pszContent = content.c_str();
                config.pButtons = replacementButtons;
                config.cButtons = static_cast<UINT>(ARRAYSIZE(replacementButtons));
                config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
                config.nDefaultButton = 1002;
                int selected = IDCANCEL;
                if (FAILED(TaskDialogIndirect(&config, &selected, nullptr, nullptr))) {
                    CloseRestartManagerSession(session);
                    return Resolution::Failed;
                }
                if (selected != 1002) {
                    CloseRestartManagerSession(session);
                    return Resolution::Cancelled;
                }
                if (replacementMode) forceReplacementApproved = true;

                std::vector<RM_PROCESS_INFO> explorerProcesses;
                std::vector<ExplorerRestartTarget> capturedTargets;
                std::wstring captureError;
                if (explorerPresent &&
                    !CaptureExplorerRestartTargets(relevant, &explorerProcesses,
                                                   &capturedTargets, &captureError)) {
                    CloseRestartManagerSession(session);
                    forceFailureNotice = captureError + L"\n\n";
                    Sleep(200);
                    continue;
                }
                CloseRestartManagerSession(session);
                const ProcessTerminationResult termination =
                    ForceTerminateOccupiedProcesses(relevant);
                for (auto& target : capturedTargets) {
                    if (QueryProcessIdentity(target.sourceProcessId,
                            target.sourceStartTime) == ProcessIdentityState::Gone) {
                        RememberExplorerRestartTarget(std::move(target));
                    }
                }
                forceFailureNotice = BuildForceEndFailureNotice(termination);
                Sleep(termination.terminated > 0 ? 1000 : 200);
                continue;
            }
            TASKDIALOG_BUTTON installButtons[] = {
                { 1004, L"延后生效(需要重启)" },
                { 1001, L"关闭应用并强行替换(无需重启)" }
            };
            TASKDIALOG_BUTTON uninstallButtons[] = {
                { 1001, L"重试" },
                { 1003, L"延后生效(需要重启)" },
                { 1002, L"关闭应用并强行卸载(无需重启)" }
            };
            std::wstring content =
                L"以下程序正在使用极简拼音输入法：\n\n" + list;
            if (!forceFailureNotice.empty()) {
                content = forceFailureNotice + content;
                forceFailureNotice.clear();
            }
            if (uninstallMode) {
                content +=
                    L"\n重试：不关闭任何应用，也不删除文件，只重新检查占用。\n"
                    L"延后生效(需要重启)：继续卸载，不关闭上述应用；\n"
                    L"占用文件将在下次重启 Windows 时自动删除。\n"
                    L"关闭应用并强行卸载(无需重启)：\n"
                    L"点击前请先保存并处理好所有尚未保存的内容。\n"
                    L"此操作会立即强制关闭上述应用";
                if (explorerPresent) {
                    content +=
                        L"（其中 explorer.exe 会在卸载文件删除完成后"
                        L"按原用户重新启动）";
                }
                content +=
                    L"，未保存的数据可能丢失。\n"
                    L"取消：取消卸载，卸载不会完成。";
            } else {
                content +=
                    L"\n延后生效(需要重启)：不会关闭正在运行的应用；\n"
                    L"相关组件将在重启 Windows 后完成更新。\n"
                    L"关闭应用并强行替换(无需重启)：\n"
                    L"点击前请先保存并处理好所有尚未保存的内容。\n";
                if (explorerPresent) {
                    content +=
                        L"此操作会立即强制关闭 explorer.exe，"
                        L"其余应用由 Restart Manager 关闭；\n"
                        L"安装文件替换完成后，explorer.exe 会按原用户重新启动，"
                        L"其余应用会自动重新打开。未保存的数据可能丢失。\n";
                } else {
                    content +=
                        L"此操作会由 Restart Manager 关闭上述应用并直接替换被占用文件，\n"
                        L"安装完成后会自动重新打开它们；未保存的数据可能丢失。\n";
                }
                content += L"取消：退出安装，不更改系统。";
            }
            const std::wstring windowTitle =
                std::wstring(L"极简拼音输入法") + actionName + L"程序";
            const TASKDIALOG_BUTTON* buttons = uninstallMode
                ? uninstallButtons
                : installButtons;
            const UINT buttonCount = uninstallMode
                ? static_cast<UINT>(ARRAYSIZE(uninstallButtons))
                : static_cast<UINT>(ARRAYSIZE(installButtons));
            TASKDIALOGCONFIG config = {};
            config.cbSize = sizeof(config);
            config.hwndParent = owner;
            config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
            config.pszWindowTitle = windowTitle.c_str();
            config.pszMainIcon = TD_WARNING_ICON;
            config.pszMainInstruction = L"部分文件正在被使用";
            config.pszContent = content.c_str();
            config.pButtons = buttons;
            config.cButtons = buttonCount;
            config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
            config.nDefaultButton = uninstallMode ? 1001 : 1004;
            int selected = IDCANCEL;
            if (FAILED(TaskDialogIndirect(&config, &selected, nullptr, nullptr))) {
                CloseRestartManagerSession(session);
                MessageBoxW(owner, L"无法显示文件占用提示。请取消本次操作后重试。",
                            L"极简拼音输入法", MB_OK | MB_ICONERROR);
                return Resolution::Failed;
            }
            if (selected == IDCANCEL) {
                CloseRestartManagerSession(session);
                return Resolution::Cancelled;
            }
            if (selected == 1004 && !uninstallMode) {
                CloseRestartManagerSession(session);
                return Resolution::ContinueWithPendingReboot;
            }
            if (selected == 1003 && uninstallMode) {
                CloseRestartManagerSession(session);
                return Resolution::RebootCleanup;
            }
            if (selected == 1001) {
                if (!uninstallMode && explorerPresent) {
                    // "关闭应用并强行替换(无需重启)" is the only close action in install
                    // mode. When explorer.exe is in the close list, capture its
                    // live path and original user, force-close only explorer,
                    // and let Restart Manager gently close any other apps.
                    std::vector<RM_PROCESS_INFO> explorerProcesses;
                    std::vector<ExplorerRestartTarget> capturedTargets;
                    std::wstring captureError;
                    if (!CaptureExplorerRestartTargets(relevant,
                            &explorerProcesses, &capturedTargets,
                            &captureError)) {
                        CloseRestartManagerSession(session);
                        forceFailureNotice = captureError + L"\n\n";
                        Sleep(200);
                        continue;
                    }

                    CloseRestartManagerSession(session);
                    const ProcessTerminationResult termination =
                        ForceTerminateOccupiedProcesses(explorerProcesses);
                    for (auto& target : capturedTargets) {
                        if (QueryProcessIdentity(target.sourceProcessId,
                                target.sourceStartTime) ==
                            ProcessIdentityState::Gone) {
                            RememberExplorerRestartTarget(std::move(target));
                        }
                    }

                    const bool hasNonExplorer = std::any_of(
                        relevant.begin(), relevant.end(),
                        [](const RM_PROCESS_INFO& process) {
                            return !IsExplorerProcessInfo(process);
                        });
                    if (hasNonExplorer) {
                        DWORD remainingSession = 0;
                        if (OpenRestartManagerSession(registeredFiles_,
                                &remainingSession)) {
                            if (RmShutdown(remainingSession, 0, nullptr) ==
                                ERROR_SUCCESS) {
                                restartSessions_.push_back(remainingSession);
                                remainingSession = 0;
                            }
                            CloseRestartManagerSession(remainingSession);
                        }
                    }
                    forceFailureNotice = BuildForceEndFailureNotice(termination);
                    Sleep(termination.terminated > 0 ? 1000 : 200);
                    continue;
                }

                bool shutdownSucceeded = false;
                if (!uninstallMode) {
                    // Keep the session that actually shut down the applications:
                    // RmRestart must use that same session later. The next check
                    // still starts an independent, fresh RM session.
                    if (RmShutdown(session, 0, nullptr) == ERROR_SUCCESS) {
                        restartSessions_.push_back(session);
                        session = 0;
                        shutdownSucceeded = true;
                    }
                }
                CloseRestartManagerSession(session);
                Sleep(shutdownSucceeded ? 1000 : 200);
                continue;
            }

            if (selected == 1002 && uninstallMode) {
                // Capture explorer before the uninstall-time force kill so it
                // can be restored with the same executable path and original
                // user after file deletion completes.
                std::vector<RM_PROCESS_INFO> explorerProcesses;
                std::vector<ExplorerRestartTarget> capturedTargets;
                std::wstring captureError;
                if (!CaptureExplorerRestartTargets(relevant,
                        &explorerProcesses, &capturedTargets,
                        &captureError)) {
                    CloseRestartManagerSession(session);
                    forceFailureNotice = captureError + L"\n\n";
                    Sleep(200);
                    continue;
                }

                CloseRestartManagerSession(session);
                const ProcessTerminationResult termination =
                    ForceTerminateOccupiedProcesses(relevant);
                for (auto& target : capturedTargets) {
                    if (QueryProcessIdentity(target.sourceProcessId,
                            target.sourceStartTime) ==
                        ProcessIdentityState::Gone) {
                        RememberExplorerRestartTarget(std::move(target));
                    }
                }
                forceFailureNotice = BuildForceEndFailureNotice(termination);
                // Do not report a failure from the old snapshot. The next
                // loop opens a fresh session and reports only locks that
                // still exist.
                Sleep(termination.terminated > 0 ? 500 : 200);
                continue;
            }

            CloseRestartManagerSession(session);
            return Resolution::Failed;
        }
    }

    bool CloseRestartedExplorers() {
        if (explorerRestarts_.empty()) return true;
        bool closed = true;
        for (const auto& target : explorerRestarts_) {
            if (!StopExplorerProcessesInSession(target.sessionId)) closed = false;
        }
        return closed;
    }

    bool RestartExplorerApplications() {
        if (explorerRestartDone_) return true;
        bool explorerRestarted = true;
        for (const auto& target : explorerRestarts_) {
            if (IsExplorerRunningInSession(target.sessionId)) continue;
            std::wstring launchError;
            if (!LaunchCapturedExplorer(target, &launchError)) {
                explorerRestarted = false;
                const std::wstring message =
                    L"[Installer] Failed to restart explorer.exe: " +
                    launchError + L"\n";
                OutputDebugStringW(message.c_str());
            }
        }
        explorerRestartDone_ = explorerRestarted;
        return explorerRestarted;
    }

    bool RestartApplications() {
        if (restarted_) return true;
        for (DWORD session : restartSessions_) {
            RmRestart(session, 0, nullptr);
        }
        const bool explorerRestarted = RestartExplorerApplications();
        restarted_ = true;
        return explorerRestarted;
    }

    bool ScheduleRegisteredResourcesForReboot() {
        for (const auto& path : registeredFiles_) {
            if (!FileExists(path)) continue;
            SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
                return false;
            }
        }
        return true;
    }

    void DisableRestart() {
        for (DWORD& session : restartSessions_) {
            CloseRestartManagerSession(session);
        }
        restartSessions_.clear();
        explorerRestarts_.clear();
        explorerRestartDone_ = true;
        restarted_ = true;
    }

    void End() {
        for (DWORD& session : restartSessions_) {
            CloseRestartManagerSession(session);
        }
        restartSessions_.clear();
        restarted_ = true;
    }

private:
    void RememberExplorerRestartTarget(ExplorerRestartTarget target) {
        if (target.sessionId != 0) {
            for (const auto& existing : explorerRestarts_) {
                if (existing.sessionId == target.sessionId) return;
            }
        }
        explorerRestarts_.push_back(std::move(target));
    }

    std::vector<DWORD> restartSessions_;
    std::vector<ExplorerRestartTarget> explorerRestarts_;
    bool explorerRestartDone_ = false;
    bool restarted_ = false;
    std::vector<std::wstring> registeredFiles_;
    std::set<std::wstring> autoCloseFailedPaths_;
};
inline bool ScheduleDeleteOnReboot(const std::wstring& path) {
    return MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT) != FALSE;
}

inline bool DirectoryScheduleFailureIsFatal(bool hasPendingDescendant) {
    return !hasPendingDescendant;
}

inline size_t DeleteTreeWithRebootFallbackImpl(const std::wstring& directory,
                                               bool& rebootRequired,
                                               size_t* failed,
                                               bool* hasPendingDeletion) {
    size_t pending = 0;
    bool pendingDescendant = false;
    if (hasPendingDeletion) *hasPendingDeletion = false;
    if (!DirectoryExists(directory)) return pending;

    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
            const std::wstring child = pinyin_paths::JoinPath(directory, data.cFileName);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    if (!RemoveDirectoryW(child.c_str())) {
                        if (ScheduleDeleteOnReboot(child)) {
                            ++pending;
                            rebootRequired = true;
                        } else if (failed) {
                            ++*failed;
                        }
                    }
                } else {
                    bool childPending = false;
                    pending += DeleteTreeWithRebootFallbackImpl(
                        child, rebootRequired, failed, &childPending);
                    pendingDescendant = pendingDescendant || childPending;
                }
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (!DeleteFileW(child.c_str())) {
                    if (ScheduleDeleteOnReboot(child)) {
                        ++pending;
                        rebootRequired = true;
                    } else if (failed) {
                        ++*failed;
                    }
                }
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }

    // Any scheduled child deletion makes the parent transiently non-empty.
    // It is already enough to require a reboot; do not turn an expected parent
    // RemoveDirectory/schedule failure into a second, false error.
    pendingDescendant = pendingDescendant || pending > 0;
    if (!RemoveDirectoryW(directory.c_str())) {
        if (ScheduleDeleteOnReboot(directory)) {
            ++pending;
            rebootRequired = true;
        } else if (DirectoryScheduleFailureIsFatal(pendingDescendant)) {
            // A parent can be non-empty solely because a child file/directory
            // was already scheduled for reboot deletion. That is not a cleanup
            // failure; scheduling the still-non-empty parent may legitimately
            // fail, and Windows will remove the child first at reboot. If the
            // parent schedule is rejected, an empty directory can remain after
            // reboot; do not turn that residue into a false uninstall failure.
            if (failed) ++*failed;
        }
    }
    if (hasPendingDeletion) *hasPendingDeletion = pending > 0;
    return pending;
}

inline size_t DeleteTreeWithRebootFallback(const std::wstring& directory,
                                           bool& rebootRequired,
                                           size_t* failed = nullptr) {
    bool hasPendingDeletion = false;
    return DeleteTreeWithRebootFallbackImpl(
        directory, rebootRequired, failed, &hasPendingDeletion);
}
inline bool DeleteTreeImmediatelyImpl(const std::wstring& directory,
                                      size_t* failed) {
    bool ok = true;
    if (!DirectoryExists(directory)) return true;
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = pinyin_paths::JoinPath(directory, data.cFileName);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    if (!RemoveDirectoryW(child.c_str())) {
                        ok = false;
                        if (failed) ++*failed;
                    }
                } else if (!DeleteTreeImmediatelyImpl(child, failed)) {
                    ok = false;
                }
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (!DeleteFileW(child.c_str())) {
                    ok = false;
                    if (failed) ++*failed;
                }
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    if (!RemoveDirectoryW(directory.c_str())) {
        ok = false;
        if (failed) ++*failed;
    }
    return ok;
}

inline bool DeleteTreeImmediately(const std::wstring& directory,
                                  size_t* failed = nullptr) {
    size_t localFailures = 0;
    const bool ok = DeleteTreeImmediatelyImpl(directory, &localFailures);
    if (failed) *failed = localFailures;
    return ok;
}

inline std::wstring NormalizePendingOperationPath(std::wstring path) {
    // Some Windows servicing paths prefix delete entries with "*1" (or a
    // similar numeric marker). The marker is not part of the filesystem path.
    if (path.size() >= 2 && path[0] == L'*') {
        size_t digits = 1;
        while (digits < path.size() && path[digits] >= L'0' && path[digits] <= L'9') {
            ++digits;
        }
        if (digits > 1) path.erase(0, digits);
    }
    if (path.rfind(L"\\??\\", 0) == 0) {
        path.erase(0, 4);
    } else if (path.rfind(L"\\\\?\\", 0) == 0) {
        path.erase(0, 4);
    }
    return path;
}

// Parse the raw PendingFileRenameOperations value by its registry byte length.
// Unlike a normal REG_MULTI_SZ, this value legitimately contains empty
// destination strings for delete operations; stopping at the first empty
// string would miss all later operations.
inline std::vector<std::wstring> ParsePendingFileRenameOperations(
        const wchar_t* buffer, size_t chars) {
    std::vector<std::wstring> entries;
    if (!buffer || chars == 0) return entries;
    entries.reserve(chars / 8 + 1);
    size_t offset = 0;
    while (offset < chars) {
        size_t length = 0;
        while (offset + length < chars && buffer[offset + length] != L'\0') {
            ++length;
        }
        if (length == 0) {
            bool hasMoreData = false;
            for (size_t i = offset + 1; i < chars; ++i) {
                if (buffer[i] != L'\0') {
                    hasMoreData = true;
                    break;
                }
            }
            if (!hasMoreData) break;
            entries.emplace_back();
            ++offset;
            continue;
        }
        entries.emplace_back(buffer + offset, length);
        offset += length + 1;
    }
    // A trailing delete operation (source + empty destination) often ends at
    // the REG_MULTI_SZ double NUL, so its empty destination is not emitted by
    // the loop above. Restore the missing pair slot.
    if (entries.size() % 2 != 0) entries.emplace_back();
    return entries;
}

inline bool PendingFileRenameOperationsMatch(
        const std::vector<std::wstring>& entries,
        const std::wstring& targetPath,
        bool directoryPrefix) {
    const std::wstring normalized = Lower(NormalizeDir(targetPath));
    if (normalized.empty()) return false;

    auto matches = [&](const std::wstring& raw) {
        if (raw.empty()) return false;
        const std::wstring path = Lower(NormalizeDir(
            NormalizePendingOperationPath(raw)));
        if (!directoryPrefix) return path == normalized;
        if (path.size() < normalized.size()) return false;
        if (path.compare(0, normalized.size(), normalized) != 0) return false;
        if (path.size() == normalized.size()) return true;
        const wchar_t next = path[normalized.size()];
        return next == L'\\' || next == L'/';
    };

    for (size_t i = 0; i + 1 < entries.size(); i += 2) {
        if (matches(entries[i]) || matches(entries[i + 1])) {
            return true;
        }
    }
    return false;
}

// PendingFileRenameOperations survives across reboots and can delete or
// overwrite a newly installed file later. Before reusing an installation
// directory, refuse to continue if Windows still has a delayed operation that
// targets any path below it.
inline bool HasPendingFileRenameOperationsMatching(
        const std::wstring& targetPath, bool directoryPrefix) {
    if (NormalizeDir(targetPath).empty()) return false;

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Session Manager",
                      0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD bytes = 0;
    LONG query = RegQueryValueExW(key, L"PendingFileRenameOperations", nullptr,
                                  &type, nullptr, &bytes);
    if (query != ERROR_SUCCESS ||
        (type != REG_MULTI_SZ && type != REG_SZ) ||
        bytes < sizeof(wchar_t)) {
        RegCloseKey(key);
        return false;
    }

    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2, L'\0');
    DWORD actualBytes = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    query = RegQueryValueExW(key, L"PendingFileRenameOperations", nullptr,
                             &type, reinterpret_cast<BYTE*>(buffer.data()),
                             &actualBytes);
    RegCloseKey(key);
    if (query != ERROR_SUCCESS) return false;

    const size_t chars = std::min<size_t>(
        buffer.size(), static_cast<size_t>(actualBytes / sizeof(wchar_t)));
    return PendingFileRenameOperationsMatch(
        ParsePendingFileRenameOperations(buffer.data(), chars),
        targetPath, directoryPrefix);
}

inline bool HasPendingFileRenameOperationsForDirectory(
        const std::wstring& directory) {
    return HasPendingFileRenameOperationsMatching(directory, true);
}

inline bool HasPendingFileRenameOperationsForPath(const std::wstring& path) {
    return HasPendingFileRenameOperationsMatching(path, false);
}

inline bool PathIsSafeRelative(const std::string& utf8Path) {
    if (utf8Path.empty() || utf8Path[0] == '/' || utf8Path[0] == '\\') return false;
    if (utf8Path.find(':') != std::string::npos || utf8Path.find('\0') != std::string::npos)
        return false;
    size_t start = 0;
    while (start <= utf8Path.size()) {
        size_t end = utf8Path.find('/', start);
        std::string part = utf8Path.substr(start, end == std::string::npos
            ? std::string::npos : end - start);
        if (part == "..") return false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}

inline std::wstring Utf8ToWidePath(const std::string& value) {
    if (value.empty()) return {};
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        (int)value.size(), nullptr, 0);
    if (length <= 0) return {};
    std::wstring result((size_t)length, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        (int)value.size(), result.data(), length);
    return result;
}

inline void LaunchSettings(const std::wstring& installDirectory) {
    const std::wstring exe = pinyin_paths::JoinPath(installDirectory, L"PinyinIME.exe");
    if (!FileExists(exe)) return;
    ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr,
                  NormalizeDir(installDirectory).c_str(), SW_SHOWNORMAL);
}

} // namespace installer
