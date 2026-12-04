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
#include <string>
#include <vector>
#include <set>
#include <algorithm>
#include <cstdint>
#include <fstream>

#include "../shared/runtime_paths.h"
#include "../shared/pinyin_settings.h"
#include "pinyin_version.h"

#pragma comment(lib, "Rstrtmgr.lib")
#pragma comment(lib, "Advapi32.lib")
#pragma comment(lib, "Comctl32.lib")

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

inline std::wstring FileName(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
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
    // SYSTEM/Administrators retain full control. Authenticated users get the
    // standard modify rights required by every installed user and AppContainer
    // hosts to update settings and the shared learning dictionary.
    PSECURITY_DESCRIPTOR sd = nullptr;
    const wchar_t* sddl =
        L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;AU)";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl, SDDL_REVISION_1, &sd, nullptr)) return false;
    BOOL ok = SetFileSecurityW(path.c_str(), DACL_SECURITY_INFORMATION, sd);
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

inline std::wstring ReadRegistryString(HKEY root, const wchar_t* subkey,
                                       const wchar_t* name) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS)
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
                                const std::wstring& uninstallerPath) {
    HKEY key = nullptr;
    DWORD disposition = 0;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, UninstallKeyPath(), 0, nullptr,
            REG_OPTION_NON_VOLATILE, KEY_WRITE | KEY_WOW64_64KEY,
            nullptr, &key, &disposition) != ERROR_SUCCESS) return false;

    const std::wstring installDir = NormalizeDir(installDirectory);
    const std::wstring appExe = pinyin_paths::JoinPath(installDir, L"PinyinIME.exe");
    const std::wstring quotedUninstaller = L"\"" + uninstallerPath + L"\"";
    bool ok = true;
    ok &= WriteRegistryString(key, L"DisplayName", L"极简拼音输入法");
    ok &= WriteRegistryString(key, L"Publisher", L"PinyinIME Project");
    ok &= WriteRegistryString(key, L"DisplayVersion", VersionString());
    ok &= WriteRegistryString(key, L"InstallLocation", installDir);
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
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, UninstallKeyPath());
    RegDeleteKeyExW(HKEY_LOCAL_MACHINE, UninstallKeyPath(), KEY_WOW64_64KEY, 0);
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

inline void StopServiceBestEffort(const std::wstring& installDirectory) {
    const std::wstring pinyinExe = pinyin_paths::JoinPath(installDirectory, L"PinyinIME.exe");
    if (FileExists(pinyinExe)) {
        RunHiddenAndWait(pinyinExe, L"--maintenance-stop-service --install-dir \"" +
            NormalizeDir(installDirectory) + L"\"", NormalizeDir(installDirectory), 12000);
    }
    HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Global\\PinyinIME_EvtStop");
    if (!stop) stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\PinyinIME_EvtStop");
    if (stop) {
        SetEvent(stop);
        CloseHandle(stop);
    }
    Sleep(800);
}

class RestartManagerSession {
public:
    RestartManagerSession() = default;
    ~RestartManagerSession() { RestartApplications(); End(); }
    RestartManagerSession(const RestartManagerSession&) = delete;
    RestartManagerSession& operator=(const RestartManagerSession&) = delete;

    bool Open(const std::vector<std::wstring>& files) {
        std::vector<std::wstring> existing;
        for (const auto& file : files) if (FileExists(file)) existing.push_back(file);
        if (existing.empty()) return true;
        registeredFiles_ = existing;
        wchar_t key[CCH_RM_SESSION_KEY + 1] = {};
        if (RmStartSession(&session_, 0, key) != ERROR_SUCCESS) return false;
        active_ = true;
        std::vector<LPCWSTR> paths;
        paths.reserve(existing.size());
        for (const auto& file : existing) paths.push_back(file.c_str());
        if (RmRegisterResources(session_, (UINT)paths.size(), paths.data(),
                0, nullptr, 0, nullptr) != ERROR_SUCCESS) {
            End();
            return false;
        }
        return true;
    }

    enum class Resolution { Proceed, RebootCleanup, Cancelled, Failed };

    Resolution Resolve(HWND owner, const wchar_t* actionName = L"安装",
                       bool uninstallMode = false) {
        if (!active_) return Resolution::Proceed;
        for (;;) {
            UINT needed = 0, count = 0;
            DWORD reason = 0;
            DWORD result = RmGetList(session_, &needed, &count, nullptr, &reason);
            if (result == ERROR_SUCCESS && needed == 0) return Resolution::Proceed;
            if (result != ERROR_MORE_DATA && result != ERROR_SUCCESS) return Resolution::Failed;
            if (needed == 0) return Resolution::Proceed;
            std::vector<RM_PROCESS_INFO> processes(needed);
            count = needed;
            result = RmGetList(session_, &needed, &count, processes.data(), &reason);
            if (result != ERROR_SUCCESS) return Resolution::Failed;
            if (count == 0) return Resolution::Proceed;

            std::vector<RM_PROCESS_INFO> relevant;
            for (UINT i = 0; i < count; ++i) {
                // The running uninstaller always owns its own executable. It must
                // never block the UI; its file is scheduled for reboot cleanup by
                // the normal delete fallback after this process exits.
                if (uninstallMode &&
                    processes[i].Process.dwProcessId == GetCurrentProcessId()) {
                    continue;
                }
                relevant.push_back(processes[i]);
            }
            if (relevant.empty()) return Resolution::Proceed;

            std::wstring list;
            std::set<std::wstring> unique;
            for (const auto& process : relevant) {
                std::wstring name = process.strAppName;
                if (name.empty()) name = L"未知程序";
                if (process.strServiceShortName[0]) {
                    name += L" (服务: ";
                    name += process.strServiceShortName;
                    name += L")";
                }
                if (unique.insert(Lower(name)).second) list += L"• " + name + L"\n";
            }

            TASKDIALOG_BUTTON installButtons[] = {
                { 1001, L"重试" },
                { 1002, L"强制结束" }
            };
            TASKDIALOG_BUTTON uninstallButtons[] = {
                { 1001, L"重试" },
                { 1003, L"忽略" },
                { 1002, L"强制结束" }
            };
            std::wstring content =
                L"以下程序正在使用极简拼音输入法：\n\n" + list;
            if (uninstallMode) {
                content +=
                    L"\n重试：不关闭进程、不删除任何文件，只重新检查占用。\n"
                    L"忽略：继续卸载，占用文件将在下次重启 Windows 时自动删除。\n"
                    L"强制结束：立即强制终止这些程序，未保存的数据可能丢失。\n"
                    L"取消：取消卸载，卸载不会完成。";
            } else {
                content +=
                    L"\n重试：由 Restart Manager 温和关闭这些程序，安装后自动重启。\n"
                    L"强制结束：立即强制终止这些程序，未保存的数据可能丢失。\n"
                    L"取消：退出安装。";
            }
            const std::wstring windowTitle = std::wstring(L"极简拼音输入法") + actionName + L"程序";
            TASKDIALOGCONFIG config = {};
            config.cbSize = sizeof(config);
            config.hwndParent = owner;
            config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
            config.pszWindowTitle = windowTitle.c_str();
            config.pszMainIcon = TD_WARNING_ICON;
            config.pszMainInstruction = L"部分文件正在被使用";
            config.pszContent = content.c_str();
            config.pButtons = uninstallMode ? uninstallButtons : installButtons;
            config.cButtons = uninstallMode ? ARRAYSIZE(uninstallButtons)
                                            : ARRAYSIZE(installButtons);
            config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
            config.nDefaultButton = 1001;
            int selected = IDCANCEL;
            if (FAILED(TaskDialogIndirect(&config, &selected, nullptr, nullptr))) {
                MessageBoxW(owner, L"无法显示文件占用提示。请取消本次操作后重试。",
                            L"极简拼音输入法", MB_OK | MB_ICONERROR);
                return Resolution::Failed;
            }
            if (selected == IDCANCEL) return Resolution::Cancelled;
            if (selected == 1003 && uninstallMode) {
                return Resolution::RebootCleanup;
            }
            if (selected == 1001) {
                if (!uninstallMode && RmShutdown(session_, 0, nullptr) == ERROR_SUCCESS) {
                    restartApplications_ = true;
                    Sleep(1000);
                }
                continue;
            }

            if (selected == 1002) {
                bool terminatedAny = false;
                bool failedAny = false;
                for (const auto& processInfo : relevant) {
                    const DWORD processId = processInfo.Process.dwProcessId;
                    if (processId == 0 || processId == GetCurrentProcessId()) continue;
                    HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE,
                                                 FALSE, processId);
                    if (!process) {
                        failedAny = true;
                        continue;
                    }
                    if (TerminateProcess(process, 1)) {
                        terminatedAny = true;
                        WaitForSingleObject(process, 5000);
                    } else {
                        failedAny = true;
                    }
                    CloseHandle(process);
                }
                if (terminatedAny || failedAny) Sleep(700);
                if (!terminatedAny && failedAny) {
                    MessageBoxW(owner,
                        L"无法强制结束占用文件的程序。\r\n\r\n"
                        L"请在任务管理器中手动结束后重试。",
                        L"极简拼音输入法强制结束失败", MB_OK | MB_ICONWARNING);
                }
                continue;
            }
        }
    }

    void RestartApplications() {
        if (active_ && restartApplications_ && !restarted_) {
            RmRestart(session_, 0, nullptr);
            restarted_ = true;
        }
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

    void End() {
        if (active_) {
            RmEndSession(session_);
            active_ = false;
        }
    }

private:
    DWORD session_ = 0;
    bool active_ = false;
    bool restartApplications_ = false;
    bool restarted_ = false;
    std::vector<std::wstring> registeredFiles_;
};

inline bool ScheduleDeleteOnReboot(const std::wstring& path) {
    return MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT) != FALSE;
}

inline bool CopyFileWithRebootFallback(const std::wstring& source,
                                       const std::wstring& target,
                                       const std::wstring& pendingRoot,
                                       const std::wstring& relativePath,
                                       bool& rebootRequired) {
    EnsureDirectory(target.substr(0, target.find_last_of(L"\\/")));
    SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (CopyFileW(source.c_str(), target.c_str(), FALSE)) return true;

    const DWORD copyError = GetLastError();
    if (copyError != ERROR_SHARING_VIOLATION && copyError != ERROR_LOCK_VIOLATION &&
        copyError != ERROR_ACCESS_DENIED) return false;

    const std::wstring pending = pinyin_paths::JoinPath(pendingRoot, relativePath);
    EnsureDirectory(pending.substr(0, pending.find_last_of(L"\\/")));
    if (!CopyFileW(source.c_str(), pending.c_str(), FALSE)) return false;
    if (!MoveFileExW(pending.c_str(), target.c_str(),
            MOVEFILE_DELAY_UNTIL_REBOOT | MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(pending.c_str());
        return false;
    }
    rebootRequired = true;
    return true;
}

inline size_t DeleteTreeWithRebootFallback(const std::wstring& directory,
                                           bool& rebootRequired,
                                           size_t* failed = nullptr) {
    size_t pending = 0;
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
                    pending += DeleteTreeWithRebootFallback(child, rebootRequired, failed);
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
    if (!RemoveDirectoryW(directory.c_str())) {
        if (ScheduleDeleteOnReboot(directory)) {
            ++pending;
            rebootRequired = true;
        } else if (failed) {
            ++*failed;
        }
    }
    return pending;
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
