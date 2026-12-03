#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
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

inline std::wstring CommonProgramsDirectory() {
    wchar_t path[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_PROGRAMS | CSIDL_FLAG_CREATE,
            nullptr, SHGFP_TYPE_CURRENT, path))) {
        return path;
    }
    return {};
}

inline std::wstring PublicDesktopDirectory() {
    wchar_t path[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_DESKTOPDIRECTORY | CSIDL_FLAG_CREATE,
            nullptr, SHGFP_TYPE_CURRENT, path))) {
        return path;
    }
    return {};
}

inline bool CreateShellShortcut(const std::wstring& linkPath,
                                const std::wstring& targetPath,
                                const std::wstring& workingDirectory,
                                const std::wstring& description,
                                std::wstring* detail = nullptr) {
    IShellLinkW* shellLink = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
        IID_IShellLinkW, reinterpret_cast<void**>(&shellLink));
    if (FAILED(hr) || !shellLink) {
        if (detail) *detail = L"无法创建 Shell Link COM 对象";
        return false;
    }

    shellLink->SetPath(targetPath.c_str());
    shellLink->SetWorkingDirectory(workingDirectory.c_str());
    shellLink->SetDescription(description.c_str());
    shellLink->SetIconLocation(targetPath.c_str(), 0);

    IPersistFile* persistFile = nullptr;
    hr = shellLink->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&persistFile));
    if (SUCCEEDED(hr) && persistFile) {
        DeleteFileW(linkPath.c_str());
        hr = persistFile->Save(linkPath.c_str(), TRUE);
        persistFile->Release();
    }
    shellLink->Release();

    if (FAILED(hr) || !FileExists(linkPath)) {
        if (detail) *detail = L"无法创建快捷方式: " + linkPath;
        return false;
    }
    return true;
}

inline bool CreateApplicationShortcuts(const std::wstring& installDirectory,
                                       bool createStartMenu,
                                       bool createDesktop,
                                       std::wstring* detail = nullptr) {
    if (!createStartMenu && !createDesktop) return true;

    HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInitialized = SUCCEEDED(comResult);
    const std::wstring installDir = NormalizeDir(installDirectory);
    const std::wstring appPath = pinyin_paths::JoinPath(installDir, L"PinyinIME.exe");
    const std::wstring uninstallerPath = pinyin_paths::JoinPath(installDir, L"uninstaller.exe");
    bool ok = true;

    if (createStartMenu) {
        const std::wstring programs = CommonProgramsDirectory();
        if (programs.empty() ||
            !CreateShellShortcut(pinyin_paths::JoinPath(programs, L"极简拼音输入法.lnk"),
                appPath, installDir, L"极简拼音输入法", detail) ||
            !CreateShellShortcut(pinyin_paths::JoinPath(programs, L"卸载极简拼音输入法.lnk"),
                uninstallerPath, installDir, L"卸载极简拼音输入法", detail)) {
            ok = false;
        }
    }
    if (ok && createDesktop) {
        const std::wstring desktop = PublicDesktopDirectory();
        if (desktop.empty() ||
            !CreateShellShortcut(pinyin_paths::JoinPath(desktop, L"极简拼音输入法.lnk"),
                appPath, installDir, L"极简拼音输入法", detail)) {
            ok = false;
        }
    }

    if (comInitialized) CoUninitialize();
    return ok;
}

inline void RemoveApplicationShortcuts() {
    const std::wstring programs = CommonProgramsDirectory();
    const std::wstring desktop = PublicDesktopDirectory();
    if (!programs.empty()) {
        DeleteFileW(pinyin_paths::JoinPath(programs, L"极简拼音输入法.lnk").c_str());
        DeleteFileW(pinyin_paths::JoinPath(programs, L"卸载极简拼音输入法.lnk").c_str());
    }
    if (!desktop.empty()) {
        DeleteFileW(pinyin_paths::JoinPath(desktop, L"极简拼音输入法.lnk").c_str());
    }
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
    ok &= WriteRegistryString(key, L"DisplayName", L"PinyinIME");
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
        wchar_t key[CCH_RM_SESSION_KEY + 1] = {};
        if (RmStartSession(&session_, 0, key) != ERROR_SUCCESS) return true;
        active_ = true;
        std::vector<LPCWSTR> paths;
        paths.reserve(existing.size());
        for (const auto& file : existing) paths.push_back(file.c_str());
        if (RmRegisterResources(session_, (UINT)paths.size(), paths.data(),
                0, nullptr, 0, nullptr) != ERROR_SUCCESS) {
            End();
        }
        return true;
    }

    enum class Resolution { Proceed, Cancelled };

    Resolution Resolve(HWND owner) {
        if (!active_) return Resolution::Proceed;
        for (int attempt = 0; attempt < 3; ++attempt) {
            UINT needed = 0, count = 0;
            DWORD reason = 0;
            DWORD result = RmGetList(session_, &needed, &count, nullptr, &reason);
            if (result == ERROR_SUCCESS && needed == 0) return Resolution::Proceed;
            if (result != ERROR_MORE_DATA && result != ERROR_SUCCESS) return Resolution::Proceed;
            if (needed == 0) return Resolution::Proceed;
            std::vector<RM_PROCESS_INFO> processes(needed);
            count = needed;
            result = RmGetList(session_, &needed, &count, processes.data(), &reason);
            if (result != ERROR_SUCCESS || count == 0) return Resolution::Proceed;

            std::wstring list;
            std::set<std::wstring> unique;
            for (UINT i = 0; i < count; ++i) {
                std::wstring name = processes[i].strAppName;
                if (name.empty()) name = L"未知程序";
                if (processes[i].strServiceShortName[0]) {
                    name += L" (服务: ";
                    name += processes[i].strServiceShortName;
                    name += L")";
                }
                if (unique.insert(Lower(name)).second) list += L"• " + name + L"\n";
            }

            TASKDIALOG_BUTTON buttons[] = {
                { 1001, L"重试" },
                { 1002, L"忽略" }
            };
            std::wstring content =
                L"以下程序正在使用 PinyinIME：\n\n" + list +
                L"\n重试：由 Restart Manager 温和关闭这些程序，安装后自动重启。\n"
                L"忽略：继续安装，被占用文件将在下次重启时替换。\n"
                L"取消：退出安装。";
            TASKDIALOGCONFIG config = {};
            config.cbSize = sizeof(config);
            config.hwndParent = owner;
            config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
            config.pszWindowTitle = L"PinyinIME 安装程序";
            config.pszMainIcon = TD_WARNING_ICON;
            config.pszMainInstruction = L"部分文件正在被使用";
            config.pszContent = content.c_str();
            config.pButtons = buttons;
            config.cButtons = ARRAYSIZE(buttons);
            config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
            int selected = IDCANCEL;
            if (FAILED(TaskDialogIndirect(&config, &selected, nullptr, nullptr)))
                selected = IDYES;
            if (selected == IDCANCEL) return Resolution::Cancelled;
            if (selected == 1002) return Resolution::Proceed;

            if (RmShutdown(session_, 0, nullptr) == ERROR_SUCCESS) {
                restartApplications_ = true;
                Sleep(1000);
            }
        }
        return Resolution::Proceed;
    }

    void RestartApplications() {
        if (active_ && restartApplications_ && !restarted_) { RmRestart(session_, 0, nullptr); restarted_ = true; }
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
                                           bool& rebootRequired) {
    size_t pending = 0;
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
            const std::wstring child = pinyin_paths::JoinPath(directory, data.cFileName);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                pending += DeleteTreeWithRebootFallback(child, rebootRequired);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (!DeleteFileW(child.c_str())) {
                    if (ScheduleDeleteOnReboot(child)) {
                        ++pending;
                        rebootRequired = true;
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
