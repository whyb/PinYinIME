#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <string>
#include <vector>
#include <functional>
#include <algorithm>
#include <cstdint>

#include "installer_common.h"
#include "installer_resources.h"
#include "installer_theme.h"
#include "../shared/pinyin_settings.h"
#include "../shared/runtime_paths.h"

using namespace installer;

#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Ole32.lib")

namespace {

constexpr UINT WM_APP_PROGRESS = WM_APP + 20;
constexpr UINT WM_APP_DONE = WM_APP + 21;
constexpr char kArchiveMagic[8] = { 'P','Y','I','M','E','A','R','1' };
constexpr char kTrailerMagic[16] = { 'P','Y','I','M','E','_','S','E','T','U','P','_','V','1','!','!' };
constexpr uint32_t kArchiveVersion = 1;

struct PayloadEntry {
    std::wstring path;
    uint64_t offset = 0;
    uint64_t size = 0;
};

class PayloadReader {
public:
    ~PayloadReader() { Close(); }

    bool Open(const std::wstring& executablePath, std::wstring& error) {
        Close();
        file_ = CreateFileW(executablePath.c_str(), GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) {
            error = L"无法打开安装程序自身";
            return false;
        }

        LARGE_INTEGER fileSize = {};
        if (!GetFileSizeEx(file_, &fileSize) || fileSize.QuadPart < 32) {
            error = L"安装包缺少压缩 payload";
            return false;
        }

        struct Trailer {
            uint64_t offset;
            uint64_t size;
            char magic[16];
        } trailer = {};
        if (!ReadAt((uint64_t)fileSize.QuadPart - sizeof(trailer),
                    &trailer, sizeof(trailer)) ||
            memcmp(trailer.magic, kTrailerMagic, sizeof(kTrailerMagic)) != 0) {
            error = L"安装包 payload 标记无效";
            return false;
        }
        if (trailer.size < 22 ||
            trailer.offset + trailer.size > (uint64_t)fileSize.QuadPart) {
            error = L"安装包 payload 长度无效";
            return false;
        }

        uint32_t zipSignature = 0;
        if (!ReadAt(trailer.offset, &zipSignature, sizeof(zipSignature)) ||
            zipSignature != 0x04034b50) {
            error = L"安装包 payload 不是有效 ZIP 文件";
            return false;
        }

        archiveOffset_ = trailer.offset;
        archiveSize_ = trailer.size;
        return true;
    }

    bool HasRequiredFiles() const {
        return archiveOffset_ != 0 && archiveSize_ >= 22;
    }

    bool Extract(const std::wstring& destination, std::wstring& error,
                 const std::function<void(uint64_t, uint64_t, const std::wstring&)>& progress) {
        if (!EnsureDirectory(destination)) {
            error = L"无法创建临时解压目录";
            return false;
        }

        const std::wstring zipPath = pinyin_paths::JoinPath(destination, L"payload.zip");
        HANDLE zipFile = CreateFileW(zipPath.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (zipFile == INVALID_HANDLE_VALUE) {
            error = L"无法写入临时 ZIP 文件";
            return false;
        }
        std::vector<char> buffer(1024 * 1024);
        uint64_t copied = 0;
        bool copyOk = true;
        while (copied < archiveSize_) {
            DWORD chunk = (DWORD)std::min<uint64_t>(archiveSize_ - copied, buffer.size());
            if (!ReadAt(archiveOffset_ + copied, buffer.data(), chunk) ||
                !WriteAll(zipFile, buffer.data(), chunk)) {
                copyOk = false;
                break;
            }
            copied += chunk;
            progress(copied, archiveSize_, L"准备解压安装文件");
        }
        CloseHandle(zipFile);
        if (!copyOk) {
            DeleteFileW(zipPath.c_str());
            error = L"无法读取安装包中的 ZIP payload";
            return false;
        }

        wchar_t systemDirectory[MAX_PATH] = {};
        GetSystemDirectoryW(systemDirectory, MAX_PATH);
        const std::wstring tarPath = pinyin_paths::JoinPath(systemDirectory, L"tar.exe");
        const std::wstring arguments = L"-xf \"" + zipPath + L"\" -C \"" + destination + L"\"";
        ProcessRunResult extract = RunHiddenAndWait(tarPath, arguments, destination,
            10 * 60 * 1000);
        DeleteFileW(zipPath.c_str());
        if (!extract.started || extract.timedOut || extract.exitCode != 0) {
            error = extract.timedOut ? L"解压安装文件超时" : L"解压安装文件失败";
            return false;
        }
        if (!RequiredFilesOnDisk(destination)) {
            error = L"解压后缺少必要安装文件";
            return false;
        }

        progress(archiveSize_, archiveSize_, L"安装文件解压完成");
        return true;
    }

private:
    static bool RequiredFilesOnDisk(const std::wstring& directory) {
        const wchar_t* required[] = {
            L"PinyinIME.exe", L"PinyinIMETSF.dll", L"PinyinIMEDictService.exe",
            L"dict_compiler.exe", L"uninstaller.exe"
        };
        for (const wchar_t* name : required) {
            if (!FileExists(pinyin_paths::JoinPath(directory, name))) return false;
        }
        return true;
    }

    bool ReadAt(uint64_t offset, void* data, size_t bytes) {
        LARGE_INTEGER position = {};
        position.QuadPart = (LONGLONG)offset;
        if (!SetFilePointerEx(file_, position, nullptr, FILE_BEGIN)) return false;
        BYTE* cursor = (BYTE*)data;
        size_t remaining = bytes;
        while (remaining > 0) {
            DWORD read = 0;
            DWORD chunk = (DWORD)std::min<size_t>(remaining, 1u << 30);
            if (!ReadFile(file_, cursor, chunk, &read, nullptr) || read == 0) return false;
            cursor += read;
            remaining -= read;
        }
        return true;
    }

    static bool WriteAll(HANDLE file, const void* data, size_t bytes) {
        const BYTE* cursor = (const BYTE*)data;
        size_t remaining = bytes;
        while (remaining > 0) {
            DWORD written = 0;
            DWORD chunk = (DWORD)std::min<size_t>(remaining, 1u << 30);
            if (!WriteFile(file, cursor, chunk, &written, nullptr) || written == 0) return false;
            cursor += written;
            remaining -= written;
        }
        return true;
    }

    void Close() {
        if (file_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_);
            file_ = INVALID_HANDLE_VALUE;
        }
        archiveOffset_ = 0;
        archiveSize_ = 0;
    }

    HANDLE file_ = INVALID_HANDLE_VALUE;
    uint64_t archiveOffset_ = 0;
    uint64_t archiveSize_ = 0;
};

struct UiState {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    CRITICAL_SECTION lock = {};
    std::wstring status;
    std::wstring log;
    std::wstring installDir;
    std::wstring error;
    std::wstring finishMessage;
    int percent = 0;
    bool running = false;
    bool success = false;
    bool rebootRequired = false;
    bool registrationWarning = false;
    bool createStartMenu = true;
    bool createDesktop = true;
};

using ProgressSink = std::function<void(int, const std::wstring&, const std::wstring&)>;

std::wstring SelfPath() {
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        DWORD length = GetModuleFileNameW(nullptr, buffer.data(), (DWORD)buffer.size());
        if (length == 0) return {};
        if (length < buffer.size() - 1) return std::wstring(buffer.data(), length);
        buffer.resize(buffer.size() * 2);
    }
}

std::wstring TempStagingDirectory() {
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    wchar_t suffix[64];
    swprintf_s(suffix, L"PinyinIME-Setup-%lu", GetCurrentProcessId());
    return pinyin_paths::JoinPath(temp, suffix);
}

void CleanupStaging(const std::wstring& staging) {
    bool ignored = false;
    if (DirectoryExists(staging)) DeleteTreeWithRebootFallback(staging, ignored);
}

bool CopyStagingTree(const std::wstring& sourceRoot, const std::wstring& targetRoot,
                     const std::wstring& pendingRoot, const ProgressSink& sink,
                     int startPercent, int endPercent, bool& rebootRequired,
                     std::wstring& error) {
    uint64_t total = 0, copied = 0;
    std::function<void(const std::wstring&)> calculate = [&](const std::wstring& directory) {
        WIN32_FIND_DATAW data = {};
        HANDLE find = FindFirstFileW(pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
        if (find == INVALID_HANDLE_VALUE) return;
        do {
            if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
            const std::wstring child = pinyin_paths::JoinPath(directory, data.cFileName);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) calculate(child);
            else total += ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
        } while (FindNextFileW(find, &data));
        FindClose(find);
    };
    calculate(sourceRoot);

    std::function<bool(const std::wstring&, const std::wstring&)> copyTree =
        [&](const std::wstring& source, const std::wstring& relative) -> bool {
        WIN32_FIND_DATAW data = {};
        HANDLE find = FindFirstFileW(pinyin_paths::JoinPath(source, L"*").c_str(), &data);
        if (find == INVALID_HANDLE_VALUE) return true;
        do {
            if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
            const std::wstring childSource = pinyin_paths::JoinPath(source, data.cFileName);
            const std::wstring childRelative = relative.empty()
                ? data.cFileName : pinyin_paths::JoinPath(relative, data.cFileName);
            const std::wstring childTarget = pinyin_paths::JoinPath(targetRoot, childRelative);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!EnsureDirectory(childTarget) || !copyTree(childSource, childRelative)) {
                    FindClose(find);
                    return false;
                }
            } else {
                if (!CopyFileWithRebootFallback(childSource, childTarget, pendingRoot,
                        childRelative, rebootRequired)) {
                    error = L"复制文件失败: " + childRelative + L" (" +
                        FormatError(GetLastError()) + L")";
                    FindClose(find);
                    return false;
                }
                copied += ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
                int percent = total == 0 ? endPercent :
                    startPercent + (int)((endPercent - startPercent) * copied / total);
                sink(percent, L"正在复制文件...", childRelative);
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
        return true;
    };
    return copyTree(sourceRoot, L"");
}

bool PerformInstall(const std::wstring& requestedDirectory, HWND owner,
                    bool createStartMenu, bool createDesktop,
                    const ProgressSink& sink, std::wstring& error,
                    bool& rebootRequired, bool& registrationWarning) {
    const std::wstring installDir = NormalizeDir(requestedDirectory);
    if (installDir.empty()) { error = L"安装路径不能为空"; return false; }
    if (installDir.size() >= MAX_PATH) { error = L"安装路径过长"; return false; }
    if (installDir.size() <= 3) { error = L"不能直接安装到磁盘根目录"; return false; }

    sink(3, L"正在检查安装环境...", L"管理员权限检查通过");
    std::wstring dataDetail;
    if (!PrepareProgramData(&dataDetail)) { error = dataDetail; return false; }
    const std::wstring registeredLocation = ReadRegistryString(
        HKEY_LOCAL_MACHINE, UninstallKeyPath(), L"InstallLocation");
    const std::wstring oldLocation = registeredLocation.empty()
        ? installDir : NormalizeDir(registeredLocation);
    MigrateLegacyData(oldLocation, L"");

    sink(6, L"正在停止旧版后台服务...", L"停止旧版服务");
    StopServiceBestEffort(oldLocation);

    std::vector<std::wstring> lockedResources = {
        pinyin_paths::JoinPath(installDir, L"PinyinIME.exe"),
        pinyin_paths::JoinPath(installDir, L"PinyinIMEDictService.exe"),
        pinyin_paths::JoinPath(installDir, L"PinyinIMETSF.dll"),
        pinyin_paths::JoinPath(installDir, L"uninstaller.exe")
    };
    RestartManagerSession restartManager;
    if (!restartManager.Open(lockedResources)) {
        error = L"无法检查文件占用，安装已停止";
        return false;
    }
    sink(9, L"正在检查文件占用...", L"调用 Restart Manager");
    const RestartManagerSession::Resolution resolution =
        restartManager.Resolve(owner, L"安装", false);
    if (resolution == RestartManagerSession::Resolution::Cancelled) {
        error = L"用户取消了安装";
        return false;
    }
    if (resolution == RestartManagerSession::Resolution::Failed) {
        error = L"无法处理文件占用，安装已停止";
        return false;
    }

    PayloadReader payload;
    if (!payload.Open(SelfPath(), error) || !payload.HasRequiredFiles()) {
        if (error.empty()) error = L"安装包缺少必要文件";
        return false;
    }

    const std::wstring staging = TempStagingDirectory();
    CleanupStaging(staging);
    sink(12, L"正在校验安装包...", L"解压安装 payload");
    if (!payload.Extract(staging, error, [&](uint64_t done, uint64_t total, const std::wstring& path) {
            int percent = 12 + (int)(25 * done / (total ? total : 1));
            sink(percent, L"正在校验安装包...", FileName(path));
        })) {
        CleanupStaging(staging);
        return false;
    }

    sink(38, L"正在创建安装目录...", installDir);
    if (!EnsureDirectory(installDir)) {
        error = L"无法创建安装目录: " + installDir;
        CleanupStaging(staging);
        return false;
    }
    const std::wstring pendingRoot = pinyin_paths::JoinPath(installDir, L".pending");
    if (!CopyStagingTree(staging, installDir, pendingRoot, sink, 38, 70,
                         rebootRequired, error)) {
        CleanupStaging(staging);
        return false;
    }
    CleanupStaging(staging);

    const std::wstring appExe = pinyin_paths::JoinPath(installDir, L"PinyinIME.exe");
    if (!FileExists(appExe)) {
        error = L"安装后缺少 PinyinIME.exe";
        return false;
    }

    if (createStartMenu || createDesktop) {
        sink(71, L"正在创建快捷方式...",
             (createStartMenu ? L"开始菜单" : L"") +
             std::wstring(createStartMenu && createDesktop ? L" / " : L"") +
             (createDesktop ? L"桌面" : L""));
        std::wstring shortcutError;
        if (!CreateApplicationShortcuts(installDir, createStartMenu, createDesktop,
                                        &shortcutError)) {
            error = L"无法创建快捷方式";
            if (!shortcutError.empty()) error += L"\r\n\r\n" + shortcutError;
            return false;
        }
    }

    sink(72, L"正在编译词库...", L"dict_compiler.exe");
    ProcessRunResult compile = RunHiddenAndWait(appExe,
        L"--maintenance-compile-dict --install-dir \"" + installDir + L"\"",
        installDir, 11 * 60 * 1000);
    if (!compile.started || compile.timedOut || compile.exitCode != 0) {
        error = compile.timedOut ? L"词库编译超时" : L"词库编译失败";
        const std::wstring log = ReadFileTailUtf8(pinyin_paths::JoinPath(
            pinyin_paths::GetPinyinLogsDirectoryW(), L"maintenance.log"));
        if (!log.empty()) error += L"\r\n\r\n" + log;
        return false;
    }

    sink(85, L"正在注册输入法...", L"COM / TSF / 开机启动 / 后台服务");
    ProcessRunResult registrationResult = RunHiddenAndWait(appExe,
        L"--maintenance-register --install-dir \"" + installDir + L"\"",
        installDir, 3 * 60 * 1000);
    registrationWarning = !registrationResult.started || registrationResult.timedOut ||
        registrationResult.exitCode != 0;
    if (registrationWarning && !rebootRequired) {
        error = L"输入法注册或后台服务启动失败";
        error += L"（退出码 " + std::to_wstring(registrationResult.exitCode) + L"）";
        const std::wstring log = ReadFileTailUtf8(pinyin_paths::JoinPath(
            pinyin_paths::GetPinyinLogsDirectoryW(), L"maintenance.log"));
        const std::wstring serviceLog = ReadFileTailUtf8(pinyin_paths::JoinPath(
            pinyin_paths::GetPinyinLogsDirectoryW(), L"service.log"));
        if (!log.empty()) error += L"\r\n\r\n" + log;
        if (!serviceLog.empty()) error += L"\r\n\r\n" + serviceLog;
        return false;
    }

    sink(95, L"正在写入卸载信息...", L"HKLM\\...\\Uninstall\\PinyinIME");
    const std::wstring uninstaller = pinyin_paths::JoinPath(installDir, L"uninstaller.exe");
    if (!WriteUninstallEntry(installDir, uninstaller)) {
        error = L"无法写入卸载注册表项";
        return false;
    }

    if (!registeredLocation.empty() && _wcsicmp(oldLocation.c_str(), installDir.c_str()) != 0 &&
        DirectoryExists(oldLocation) && oldLocation.size() > 3) {
        bool oldRebootRequired = false;
        DeleteTreeWithRebootFallback(oldLocation, oldRebootRequired);
        rebootRequired = rebootRequired || oldRebootRequired;
    }

    restartManager.RestartApplications();
    sink(100, L"安装完成", rebootRequired ? L"部分文件将在重启后替换" : L"安装成功");
    return true;
}

enum class Page { Welcome, Progress, Error, Finish };
Page g_page = Page::Welcome;

void ShowControl(HWND dialog, int id, bool visible) {
    HWND control = GetDlgItem(dialog, id);
    if (control) ShowWindow(control, visible ? SW_SHOW : SW_HIDE);
}

void ShowWelcome(HWND dialog, bool visible) {
    const int ids[] = { IDC_WELCOME_TITLE, IDC_PATH_LABEL, IDC_INSTALL_PATH,
                        IDC_BROWSE, IDC_MODE_HINT, IDC_CREATE_START_MENU,
                        IDC_CREATE_DESKTOP };
    for (int id : ids) ShowControl(dialog, id, visible);
}

void ShowProgress(HWND dialog, bool visible) {
    const int ids[] = { IDC_PROGRESS_TITLE, IDC_PROGRESS_STATUS,
                        IDC_PROGRESS_BAR, IDC_PROGRESS_LOG };
    for (int id : ids) ShowControl(dialog, id, visible);
}

void ShowFinish(HWND dialog, bool visible) {
    const int ids[] = { IDC_FINISH_TITLE, IDC_FINISH_MESSAGE, IDC_LAUNCH_SETTINGS };
    for (int id : ids) ShowControl(dialog, id, visible);
}

void AppendUiLog(UiState* state, const std::wstring& line) {
    EnterCriticalSection(&state->lock);
    state->log += line;
    if (state->log.size() > 64000) state->log.erase(0, state->log.size() - 64000);
    LeaveCriticalSection(&state->lock);
}

void SetUiProgress(UiState* state, int percent, const std::wstring& status,
                   const std::wstring& logLine) {
    EnterCriticalSection(&state->lock);
    state->percent = std::max(0, std::min(100, percent));
    state->status = status;
    if (!logLine.empty()) {
        state->log += L"• " + logLine + L"\r\n";
        if (state->log.size() > 64000) state->log.erase(0, state->log.size() - 64000);
    }
    LeaveCriticalSection(&state->lock);
    PostMessageW(state->hwnd, WM_APP_PROGRESS, 0, 0);
}

DWORD WINAPI InstallThread(LPVOID parameter) {
    UiState* state = (UiState*)parameter;
    bool reboot = false;
    bool registrationWarning = false;
    std::wstring error;
    bool success = PerformInstall(state->installDir, state->hwnd,
        state->createStartMenu, state->createDesktop,
        [state](int percent, const std::wstring& status, const std::wstring& logLine) {
            SetUiProgress(state, percent, status, logLine);
        }, error, reboot, registrationWarning);

    EnterCriticalSection(&state->lock);
    state->running = false;
    state->success = success;
    state->rebootRequired = reboot;
    state->registrationWarning = registrationWarning;
    state->error = error;
    if (success) {
        if (reboot) {
            state->finishMessage =
                L"部分文件被系统占用，无需手动处理。\r\n\r\n"
                L"重启 Windows 后将自动完成安装或升级。";
        } else if (registrationWarning) {
            state->finishMessage =
                L"文件安装与卸载信息已写入，但组件注册未完全成功。\r\n"
                L"请重启 Windows 后再次运行安装程序完成注册。";
        } else {
            state->finishMessage =
                L"极简拼音输入法已安装到本机。\r\n\r\n"
                L"升级安装已保留 settings.json 和 user.dict。";
        }
    }
    LeaveCriticalSection(&state->lock);
    PostMessageW(state->hwnd, WM_APP_DONE, 0, 0);
    return 0;
}

std::wstring GetDialogText(HWND dialog, int id) {
    HWND control = GetDlgItem(dialog, id);
    int length = control ? GetWindowTextLengthW(control) : 0;
    std::wstring text((size_t)length + 1, L'\0');
    if (control) GetWindowTextW(control, text.data(), length + 1);
    text.resize((size_t)length);
    return text;
}

void CenterDialog(HWND dialog) {
    RECT window = {};
    GetWindowRect(dialog, &window);
    const int width = window.right - window.left;
    const int height = window.bottom - window.top;

    MONITORINFO monitor{sizeof(monitor)};
    const HMONITOR handle = MonitorFromWindow(dialog, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(handle, &monitor)) {
        const RECT& work = monitor.rcWork;
        const int x = work.left + ((work.right - work.left) - width) / 2;
        const int y = work.top + ((work.bottom - work.top) - height) / 2;
        SetWindowPos(dialog, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    }
}


void MoveItem(HWND dialog, int id, int x, int y, int width, int height) {
    if (HWND control = GetDlgItem(dialog, id)) {
        MoveWindow(control, installer_theme::Scale(dialog, x), installer_theme::Scale(dialog, y),
                   installer_theme::Scale(dialog, width), installer_theme::Scale(dialog, height), TRUE);
    }
}

void LayoutDialog(HWND dialog) {
    constexpr int kWidth = 680;
    constexpr int kHeight = 510;
    SetWindowPos(dialog, nullptr, 0, 0,
                 installer_theme::Scale(dialog, kWidth), installer_theme::Scale(dialog, kHeight),
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

    MoveItem(dialog, IDC_HEADER_ICON, 16, 8, 28, 28);
    MoveItem(dialog, IDC_HEADER_TITLE, 52, 7, 480, 20);
    MoveItem(dialog, IDC_HEADER_SUBTITLE, 52, 25, 520, 16);
    MoveItem(dialog, IDC_CLOSE_BUTTON, kWidth - 40, 8, 28, 28);

    MoveItem(dialog, IDC_WELCOME_TITLE, 34, 74, 612, 30);
    MoveItem(dialog, IDC_PATH_LABEL, 34, 110, 200, 18);
    MoveItem(dialog, IDC_INSTALL_PATH, 34, 132, 520, 30);
    MoveItem(dialog, IDC_BROWSE, 566, 132, 80, 30);
    MoveItem(dialog, IDC_MODE_HINT, 34, 174, 612, 24);
    MoveItem(dialog, IDC_CREATE_START_MENU, 34, 210, 320, 30);
    MoveItem(dialog, IDC_CREATE_DESKTOP, 34, 244, 320, 30);

    MoveItem(dialog, IDC_PROGRESS_TITLE, 34, 74, 612, 30);
    MoveItem(dialog, IDC_PROGRESS_STATUS, 34, 108, 612, 20);
    MoveItem(dialog, IDC_PROGRESS_BAR, 34, 134, 612, 14);
    MoveItem(dialog, IDC_PROGRESS_LOG, 34, 160, 612, 250);

    MoveItem(dialog, IDC_FINISH_TITLE, 34, 76, 612, 30);
    MoveItem(dialog, IDC_FINISH_MESSAGE, 34, 112, 612, 62);
    MoveItem(dialog, IDC_LAUNCH_SETTINGS, 34, 186, 320, 30);

    MoveItem(dialog, IDC_CANCEL_BUTTON, 448, 456, 90, 36);
    MoveItem(dialog, IDC_PRIMARY_BUTTON, 550, 456, 112, 36);
    installer_theme::UpdateWindowRegion(dialog);
}

void RequestCancel(HWND dialog, UiState* state) {
    if (state->running) {
        MessageBoxW(dialog, L"安装正在进行，请等待当前步骤完成。",
                    L"极简拼音输入法安装程序", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (MessageBoxW(dialog, L"确定要退出极简拼音输入法安装程序吗？",
            L"退出安装", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
        EndDialog(dialog, 0);
    }
}

void UpdateProgressControls(UiState* state) {
    std::wstring status, log;
    int percent = 0;
    EnterCriticalSection(&state->lock);
    status = state->status;
    log = state->log;
    percent = state->percent;
    LeaveCriticalSection(&state->lock);
    SetDlgItemTextW(state->hwnd, IDC_PROGRESS_STATUS, status.c_str());
    SetDlgItemTextW(state->hwnd, IDC_PROGRESS_LOG, log.c_str());
    SendDlgItemMessageW(state->hwnd, IDC_PROGRESS_LOG, EM_SETSEL, (WPARAM)log.size(), (LPARAM)log.size());
    SendDlgItemMessageW(state->hwnd, IDC_PROGRESS_LOG, EM_SCROLLCARET, 0, 0);
    SendDlgItemMessageW(state->hwnd, IDC_PROGRESS_BAR, PBM_SETPOS, percent, 0);
}

INT_PTR CALLBACK InstallerDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    UiState* state = (UiState*)GetWindowLongPtrW(dialog, DWLP_USER);
    if (message == WM_INITDIALOG) {
        state = (UiState*)lParam;
        state->hwnd = dialog;
        SetWindowLongPtrW(dialog, DWLP_USER, (LONG_PTR)state);
        HICON icon = LoadIconW(state->instance, MAKEINTRESOURCEW(IDI_APP_ICON));
        SendMessageW(dialog, WM_SETICON, ICON_BIG, (LPARAM)icon);
        SendMessageW(dialog, WM_SETICON, ICON_SMALL, (LPARAM)icon);
        SendDlgItemMessageW(dialog, IDC_HEADER_ICON, STM_SETICON, (WPARAM)icon, 0);
        SendDlgItemMessageW(dialog, IDC_PROGRESS_BAR, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
        SendDlgItemMessageW(dialog, IDC_PROGRESS_BAR, PBM_SETPOS, 0, 0);
        ShowProgress(dialog, false);
        ShowFinish(dialog, false);
        ShowWelcome(dialog, true);
        installer_theme::SetCheckState(dialog, IDC_CREATE_START_MENU, true);
        installer_theme::SetCheckState(dialog, IDC_CREATE_DESKTOP, true);

        const std::wstring installed = InstalledLocation();
        SetDlgItemTextW(dialog, IDC_INSTALL_PATH, installed.c_str());
        const std::wstring version = InstalledVersion();
        if (!version.empty()) {
            SetDlgItemTextW(dialog, IDC_HEADER_SUBTITLE,
                (L"已安装版本 " + version + L"，将执行覆盖升级").c_str());
            SetDlgItemTextW(dialog, IDC_WELCOME_TITLE, L"覆盖升级极简拼音输入法");
        }
        installer_theme::MakeFrameless(dialog);
        installer_theme::Apply(dialog);
        LayoutDialog(dialog);
        CenterDialog(dialog);
        SetForegroundWindow(dialog);
        SetFocus(dialog);
        return TRUE;
    }
    if (!state) return FALSE;

    switch (message) {
    case WM_NCCALCSIZE:
        if (wParam) {
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, 0);
            return TRUE;
        }
        break;

    case WM_DRAWITEM:
        if (installer_theme::HandleDrawItem(lParam)) return TRUE;
        break;

    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        return reinterpret_cast<INT_PTR>(installer_theme::ControlColor(
            dialog, message, reinterpret_cast<HDC>(wParam), lParam));

    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(dialog, &paint);
        installer_theme::Paint(dialog, dc, 438);
        EndPaint(dialog, &paint);
        return TRUE;
    }

    case WM_ERASEBKGND:
        return TRUE;

    case WM_SIZE:
        installer_theme::UpdateWindowRegion(dialog);
        InvalidateRect(dialog, nullptr, FALSE);
        return TRUE;

    case WM_DPICHANGED: {
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested) {
            SetWindowPos(dialog, nullptr, suggested->left, suggested->top,
                         0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        installer_theme::MakeFrameless(dialog);
        installer_theme::Apply(dialog);
        LayoutDialog(dialog);
        CenterDialog(dialog);
        InvalidateRect(dialog, nullptr, FALSE);
        return TRUE;
    }

    case WM_NCHITTEST:
        if (installer_theme::IsCaptionPoint(dialog, lParam)) {
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, HTCAPTION);
            return TRUE;
        }
        break;

    case WM_DESTROY:
        installer_theme::Cleanup(dialog);
        break;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_CREATE_START_MENU:
        case IDC_CREATE_DESKTOP:
        case IDC_LAUNCH_SETTINGS:
            installer_theme::ToggleCheck(dialog, LOWORD(wParam));
            return TRUE;
        case IDC_CLOSE_BUTTON:
            RequestCancel(dialog, state);
            return TRUE;
        case IDC_BROWSE: {
            std::wstring current = GetDialogText(dialog, IDC_INSTALL_PATH);
            BROWSEINFOW browse = {};
            browse.hwndOwner = dialog;
            browse.lpszTitle = L"选择极简拼音输入法安装目录";
            browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&browse);
            if (pidl) {
                wchar_t path[MAX_PATH] = {};
                if (SHGetPathFromIDListW(pidl, path)) SetDlgItemTextW(dialog, IDC_INSTALL_PATH, path);
                CoTaskMemFree(pidl);
            }
            return TRUE;
        }
        case IDOK:
        case IDC_PRIMARY_BUTTON:
            if (g_page == Page::Welcome) {
                std::wstring path = NormalizeDir(GetDialogText(dialog, IDC_INSTALL_PATH));
                if (path.empty()) {
                    MessageBoxW(dialog, L"请选择安装目录。", L"极简拼音输入法", MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
                state->installDir = path;
                state->createStartMenu =
                    installer_theme::GetCheckState(dialog, IDC_CREATE_START_MENU);
                state->createDesktop =
                    installer_theme::GetCheckState(dialog, IDC_CREATE_DESKTOP);
                g_page = Page::Progress;
                ShowWelcome(dialog, false);
                ShowProgress(dialog, true);
                ShowFinish(dialog, false);
                SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"安装中...");
                EnableWindow(GetDlgItem(dialog, IDC_PRIMARY_BUTTON), FALSE);
                EnterCriticalSection(&state->lock);
                state->running = true;
                state->log.clear();
                LeaveCriticalSection(&state->lock);
                HANDLE thread = CreateThread(nullptr, 0, InstallThread, state, 0, nullptr);
                if (thread) CloseHandle(thread);
                else {
                    state->running = false;
                    state->success = false;
                    state->error = L"无法创建工作线程";
                    PostMessageW(dialog, WM_APP_DONE, 0, 0);
                }
            } else if (g_page == Page::Finish) {
                if (installer_theme::GetCheckState(dialog, IDC_LAUNCH_SETTINGS))
                    LaunchSettings(state->installDir);
                EndDialog(dialog, 1);
            } else if (g_page == Page::Error) {
                EndDialog(dialog, 0);
            }
            return TRUE;
        case IDC_CANCEL_BUTTON:
        case IDCANCEL:
            RequestCancel(dialog, state);
            return TRUE;
        }
        break;

    case WM_APP_PROGRESS:
        UpdateProgressControls(state);
        return TRUE;

    case WM_APP_DONE: {
        bool success = false, reboot = false, warning = false;
        std::wstring error, finish;
        EnterCriticalSection(&state->lock);
        success = state->success;
        reboot = state->rebootRequired;
        warning = state->registrationWarning;
        error = state->error;
        finish = state->finishMessage;
        LeaveCriticalSection(&state->lock);
        if (success) {
            g_page = Page::Finish;
            ShowProgress(dialog, false);
            ShowFinish(dialog, true);
            SetDlgItemTextW(dialog, IDC_FINISH_TITLE, reboot ? L"安装完成，需要重启" : L"安装完成");
            SetDlgItemTextW(dialog, IDC_FINISH_MESSAGE, finish.c_str());
            installer_theme::SetCheckState(dialog, IDC_LAUNCH_SETTINGS, !(reboot || warning));
            EnableWindow(GetDlgItem(dialog, IDC_LAUNCH_SETTINGS), reboot || warning ? FALSE : TRUE);
            SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"完成");
            EnableWindow(GetDlgItem(dialog, IDC_PRIMARY_BUTTON), TRUE);
            ShowWindow(GetDlgItem(dialog, IDC_CANCEL_BUTTON), SW_HIDE);
            SetFocus(GetDlgItem(dialog, IDC_PRIMARY_BUTTON));
        } else {
            g_page = Page::Error;
            SetDlgItemTextW(dialog, IDC_PROGRESS_TITLE, L"安装失败");
            SetDlgItemTextW(dialog, IDC_PROGRESS_STATUS, error.c_str());
            { std::wstring line = L"• 错误：" + error + L"\r\n"; AppendUiLog(state, line); }
            UpdateProgressControls(state);
            SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"关闭");
            EnableWindow(GetDlgItem(dialog, IDC_PRIMARY_BUTTON), TRUE);
            ShowWindow(GetDlgItem(dialog, IDC_CANCEL_BUTTON), SW_HIDE);
        }
        return TRUE;
    }

    case WM_CLOSE:
        RequestCancel(dialog, state);
        return TRUE;
    }
    return FALSE;
}

bool HasArgument(const wchar_t* commandLine, const wchar_t* argument) {
    return wcsstr(commandLine, argument) != nullptr;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR commandLine, int) {
#ifndef PINYINIME_UI_PREVIEW
    if (!IsUserAdmin()) {
        RelaunchElevated(instance, commandLine ? commandLine : L"");
        return 0;
    }
#endif

    if (HasArgument(commandLine, L"--verify-payload")) {
        PayloadReader payload;
        std::wstring error;
        return payload.Open(SelfPath(), error) && payload.HasRequiredFiles() ? 0 : 1;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX controls = { sizeof(controls), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&controls);
    installer_theme::GdiplusSession gdiplus;
    if (!gdiplus.ok()) {
        CoUninitialize();
        return 1;
    }

    UiState state;
    InitializeCriticalSection(&state.lock);
    state.instance = instance;
    g_page = Page::Welcome;
    INT_PTR result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_INSTALLER), nullptr,
        InstallerDialogProc, (LPARAM)&state);
    DeleteCriticalSection(&state.lock);
    CoUninitialize();
    return result == -1 ? 1 : 0;
}
