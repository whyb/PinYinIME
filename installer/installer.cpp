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
#include <map>

#include "installer_common.h"
#include "installer_resources.h"
#include "installer_theme.h"
#include "../shared/pinyin_settings.h"
#include "../shared/theme_utils.h"
#include "../shared/runtime_paths.h"
#include "../shared/professional_dictionaries.h"

using namespace installer;

#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Ole32.lib")

namespace {

constexpr UINT WM_APP_PROGRESS = WM_APP + 20;
constexpr UINT WM_APP_DONE = WM_APP + 21;
constexpr char kArchiveMagic[8] = { 'P','Y','I','M','E','A','R','1' };
constexpr char kTrailerMagic[16] = { 'P','Y','I','M','E','_','S','E','T','U','P','_','V','1','!','!' };
constexpr uint32_t kArchiveVersion = 1;
constexpr const wchar_t* kCoreFileNames[] = {
    L"PinyinIME.exe", L"PinyinIMEDictService.exe", L"PinyinIMETSF.dll",
    L"PinyinIMETSF32.dll", L"dict_compiler.exe", L"uninstaller.exe"
};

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
            L"PinyinIME.exe", L"PinyinIMETSF.dll", L"PinyinIMETSF32.dll",
            L"PinyinIMEDictService.exe", L"dict_compiler.exe", L"uninstaller.exe",
            L"opencc\\s2t.json", L"opencc\\s2tw.json",
            L"opencc\\s2hk.json", L"opencc\\s2twp.json",
            L"opencc\\CJK_Compatibility_Ideographs.ocd2",
            L"opencc\\STCharacters.ocd2", L"opencc\\STPhrases.ocd2",
            L"opencc\\STPhrases_GeneratedFromRegionalPhrases.ocd2",
            L"opencc\\TWVariants.ocd2", L"opencc\\TWVariantsPhrases.ocd2",
            L"opencc\\TWPhrases.ocd2", L"opencc\\HKVariants.ocd2",
            L"opencc\\HKVariantsPhrases.ocd2",
            L"cn_dicts\\symbols_v.yaml", L"cn_dicts\\symbols_caps_v.yaml",
            L"cn_dicts\\emoji.txt", L"cn_dicts\\others.txt",
            L"cn_dicts\\Twemoji.Mozilla.ttf", L"TWEMOJI_LICENSE.md"
        };
        for (const wchar_t* name : required) {
            if (!FileExists(pinyin_paths::JoinPath(directory, name))) return false;
        }
        for (const ProfessionalDictionaryInfo& info : kProfessionalDictionaries) {
            if (!FileExists(pinyin_paths::JoinPath(
                    pinyin_paths::JoinPath(directory, L"professional_dicts"),
                    info.sourceFileName))) {
                return false;
            }
        }
        if (!FileExists(pinyin_paths::JoinPath(
                pinyin_paths::JoinPath(directory, L"professional_dicts"), L"README.md")) ||
            !FileExists(pinyin_paths::JoinPath(
                pinyin_paths::JoinPath(directory, L"professional_dicts"), L"LICENSE"))) {
            return false;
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
    bool explorerRestartWarning = false;
    bool createStartMenu = true;
    bool createDesktop = true;
    bool previewFinishReboot = false;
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

// Restores the previous dictionary service if an upgrade stops it but cannot
// finish replacing the core files. A successful install releases the guard
// because maintenance-register starts the new service itself.
class DictionaryServiceRestartGuard {
public:
    DictionaryServiceRestartGuard(bool wasRunning,
                                  std::vector<std::wstring> directories)
        : wasRunning_(wasRunning), directories_(std::move(directories)) {}

    ~DictionaryServiceRestartGuard() {
        if (!wasRunning_ || released_) return;
        RestartNow();
    }

    void Release() { released_ = true; }

    void RestartNow() {
        if (!wasRunning_) return;
        for (const auto& directory : directories_) {
            if (!FileExists(pinyin_paths::JoinPath(
                    directory, L"PinyinIMEDictService.exe"))) {
                continue;
            }
            StartDictionaryServiceBestEffort(directory);
            if (IsDictionaryServiceRunning()) return;
        }
    }

private:
    bool wasRunning_ = false;
    bool released_ = false;
    std::vector<std::wstring> directories_;
};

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


std::wstring SafePendingDirectoryName(const std::string& version) {
    const std::wstring value = utf8ToWide(version);
    if (value.empty() || value.size() > 64 || value == L"." || value == L"..") return {};
    for (wchar_t ch : value) {
        const bool allowed = (ch >= L'0' && ch <= L'9') ||
                             (ch >= L'A' && ch <= L'Z') ||
                             (ch >= L'a' && ch <= L'z') ||
                             ch == L'.' || ch == L'-' || ch == L'_';
        if (!allowed) return {};
    }
    return value;
}

bool CopyStagingTree(const std::wstring& sourceRoot, const std::wstring& targetRoot,
                     const std::wstring& pendingRoot, const ProgressSink& sink,
                     int startPercent, int endPercent, bool deferCoreFiles,
                     const std::map<std::wstring, std::wstring>& registeredPendingRoots,
                     bool& rebootRequired,
                     std::vector<install_state::PendingFile>& pendingFiles,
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
                const auto registered = registeredPendingRoots.find(Lower(childRelative));
                const bool alreadyRegistered = registered != registeredPendingRoots.end();
                const std::wstring& effectivePendingRoot =
                    alreadyRegistered ? registered->second : pendingRoot;
                const bool deferForReboot =
                    (deferCoreFiles && IsCoreRuntimeFile(childRelative)) ||
                    alreadyRegistered;
                if (!CopyFileWithRebootFallback(childSource, childTarget, effectivePendingRoot,
                        childRelative, deferForReboot, alreadyRegistered,
                        rebootRequired, &pendingFiles)) {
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

bool CoreFilesReplaceableNow(const std::wstring& installDirectory) {
    for (const wchar_t* name : kCoreFileNames) {
        const std::wstring path = pinyin_paths::JoinPath(installDirectory, name);
        if (!FileExists(path)) continue;
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) continue;
            return false;
        }
        CloseHandle(file);
    }
    return true;
}

bool HasPendingCoreFile(const std::vector<install_state::PendingFile>& pendingFiles) {
    for (const auto& pending : pendingFiles) {
        if (IsCoreRuntimeFile(utf8ToWide(pending.relative_path))) return true;
    }
    return false;
}

bool StageCoreGroupForReboot(
        const std::wstring& staging,
        const std::wstring& installDirectory,
        const std::wstring& pendingRoot,
        const std::map<std::wstring, std::wstring>& registeredPendingRoots,
        bool& rebootRequired,
        std::vector<install_state::PendingFile>& pendingFiles) {
    std::vector<install_state::PendingFile> nonCoreFiles;
    nonCoreFiles.reserve(pendingFiles.size());
    for (const auto& pending : pendingFiles) {
        if (!IsCoreRuntimeFile(utf8ToWide(pending.relative_path))) {
            nonCoreFiles.push_back(pending);
        }
    }

    std::vector<install_state::PendingFile> stagedCoreFiles;
    stagedCoreFiles.reserve(sizeof(kCoreFileNames) / sizeof(kCoreFileNames[0]));
    for (const wchar_t* name : kCoreFileNames) {
        const std::wstring source = pinyin_paths::JoinPath(staging, name);
        if (!FileExists(source)) continue;
        const std::wstring target = pinyin_paths::JoinPath(installDirectory, name);
        const auto registered = registeredPendingRoots.find(Lower(name));
        const bool alreadyRegistered = registered != registeredPendingRoots.end();
        const std::wstring& effectivePendingRoot =
            alreadyRegistered ? registered->second : pendingRoot;
        if (!CopyFileWithRebootFallback(source, target, effectivePendingRoot, name, true,
                                        alreadyRegistered, rebootRequired,
                                        &stagedCoreFiles)) {
            pendingFiles = std::move(nonCoreFiles);
            pendingFiles.insert(pendingFiles.end(), stagedCoreFiles.begin(), stagedCoreFiles.end());
            return false;
        }
    }

    pendingFiles = std::move(nonCoreFiles);
    pendingFiles.insert(pendingFiles.end(), stagedCoreFiles.begin(), stagedCoreFiles.end());
    return true;
}

bool SavePendingInstallState(const std::wstring& installDirectory,
                             const std::wstring& pendingRoot,
                             install_state::State state,
                             const std::vector<install_state::PendingFile>& pendingFiles,
                             bool renameRegistered,
                             const std::wstring& detail,
                             std::wstring& error) {
    const std::wstring normalizedInstall = NormalizeDir(installDirectory);
    const std::wstring normalizedPending = NormalizeDir(pendingRoot);
    if (normalizedPending.size() <= normalizedInstall.size() + 1 ||
        _wcsnicmp(normalizedPending.c_str(), normalizedInstall.c_str(),
                  normalizedInstall.size()) != 0 ||
        normalizedPending[normalizedInstall.size()] != L'\\') {
        error = L"待安装暂存目录不在安装目录内";
        return false;
    }
    const std::wstring relativePending =
        normalizedPending.substr(normalizedInstall.size() + 1);

    install_state::Record record;
    record.state = state;
    record.version = pinyin_paths::Utf8FromWide(VersionString());
    record.install_dir = pinyin_paths::Utf8FromWide(normalizedInstall);
    record.pending_root = pinyin_paths::Utf8FromWide(relativePending);
    record.rename_registered = renameRegistered;
    record.detail = pinyin_paths::Utf8FromWide(detail);
    record.pending_files = pendingFiles;
    std::wstring stateError;
    if (!install_state::Save(record, install_state::DefaultPath(), &stateError)) {
        error = L"无法保存待重启安装状态";
        if (!stateError.empty()) error += L"：\r\n" + stateError;
        return false;
    }
    return true;
}

bool PerformInstall(const std::wstring& requestedDirectory, HWND owner,
                    bool createStartMenu, bool createDesktop,
                    const ProgressSink& sink, std::wstring& error,
                    bool& rebootRequired, bool& registrationWarning,
                    bool& explorerRestartWarning) {
    const std::wstring installDir = NormalizeDir(requestedDirectory);
    if (installDir.empty()) { error = L"安装路径不能为空"; return false; }
    if (installDir.size() >= MAX_PATH) { error = L"安装路径过长"; return false; }
    if (installDir.size() <= 3) { error = L"不能直接安装到磁盘根目录"; return false; }

    sink(3, L"正在检查安装环境...", L"管理员权限检查通过");
    std::wstring dataDetail;
    if (!PrepareProgramData(&dataDetail)) { error = dataDetail; return false; }
    std::map<std::wstring, std::wstring> registeredPendingRoots;
    std::wstring pendingRoot;
    install_state::Record previousInstallState;
    if (install_state::Load(&previousInstallState, install_state::DefaultPath(), nullptr)) {
        const bool previouslyPending =
            previousInstallState.state == install_state::State::PendingReboot ||
            previousInstallState.state == install_state::State::RepairRequired;
        if (previouslyPending) {
            const bool alreadyApplied =
                previousInstallState.state == install_state::State::PendingReboot &&
                !previousInstallState.pending_files.empty() &&
                install_state::VerifyFiles(previousInstallState, nullptr);
            // Do not remove the pending state here: the service still has to
            // verify/rebuild the dictionary set after reboot. If the user
            // cancels this installer run, the original state remains intact.
            if (!alreadyApplied && previousInstallState.rename_registered) {
                const std::wstring previousDir = NormalizeDir(
                    utf8ToWide(previousInstallState.install_dir));
                if (previousDir.empty()) {
                    error = L"上次延迟安装状态无效，无法安全复用；请先重启完成修复";
                    return false;
                }
                if (_wcsicmp(previousDir.c_str(), installDir.c_str()) != 0) {
                    error = L"上次延迟安装尚未重启且安装目录发生变化；请先重启 Windows 完成原安装";
                    return false;
                }
                std::wstring registeredRoot;
                if (!previousInstallState.pending_root.empty()) {
                    registeredRoot = pinyin_paths::JoinPath(
                        previousDir, utf8ToWide(previousInstallState.pending_root));
                } else {
                    // Compatibility with state files written before pending_root
                    // was persisted: old installers used .pending\<version>.
                    const std::wstring versionName =
                        SafePendingDirectoryName(previousInstallState.version);
                    if (versionName.empty()) {
                        error = L"上次延迟安装状态无效，无法安全复用；请先重启完成修复";
                        return false;
                    }
                    registeredRoot = pinyin_paths::JoinPath(
                        pinyin_paths::JoinPath(previousDir, L".pending"), versionName);
                }
                pendingRoot = registeredRoot;
                for (const auto& pending : previousInstallState.pending_files) {
                    const std::wstring relative = utf8ToWide(pending.relative_path);
                    if (!relative.empty()) {
                        // Reuse the exact source path already registered in
                        // PendingFileRenameOperations and overwrite its bytes
                        // with this installer's payload. Never register a new
                        // source path while skipping the old registration.
                        registeredPendingRoots[Lower(relative)] = registeredRoot;
                    }
                }
            }
        }
    }
    if (pendingRoot.empty()) {
        pendingRoot = pinyin_paths::JoinPath(
            pinyin_paths::JoinPath(installDir, L".pending"), VersionString());
    }

    const std::wstring registeredLocation = ReadRegistryString(
        HKEY_LOCAL_MACHINE, UninstallKeyPath(), L"InstallLocation");
    const std::wstring oldLocation = registeredLocation.empty()
        ? installDir : NormalizeDir(registeredLocation);
    MigrateLegacyData(oldLocation, L"");

    const std::wstring settingsPath = pinyin_paths::GetPinyinSettingsPathW();
    if (!FileExists(settingsPath)) {
        PinyinSettings firstInstall;
        pinyin_theme::ApplyFirstInstallAppearance(firstInstall);
        if (!firstInstall.saveToFile(pinyin_paths::Utf8FromWide(settingsPath))) {
            error = L"无法创建首次安装主题设置";
            return false;
        }
    }

    std::vector<std::wstring> lockedResources;
    for (const wchar_t* name : kCoreFileNames) {
        lockedResources.push_back(pinyin_paths::JoinPath(installDir, name));
        if (_wcsicmp(oldLocation.c_str(), installDir.c_str()) != 0) {
            lockedResources.push_back(pinyin_paths::JoinPath(oldLocation, name));
        }
    }

    // Follow the uninstaller shutdown path before checking file occupancy. The
    // dictionary service must release its executable/dictionary handles first;
    // otherwise every upgrade would be classified as requiring a reboot.
    EnableDebugPrivilegeBestEffort();
    const bool dictionaryServiceWasRunning = IsDictionaryServiceRunning();
    const DWORD runningServiceId = FindServiceProcessId();
    std::vector<std::wstring> serviceDirectories = { installDir };
    if (_wcsicmp(oldLocation.c_str(), installDir.c_str()) != 0) {
        serviceDirectories.push_back(oldLocation);
    }
    std::wstring serviceDirectory = PreferDirectoryForProcess(
        runningServiceId, serviceDirectories);
    if (serviceDirectory.empty()) {
        for (const auto& directory : serviceDirectories) {
            if (FileExists(pinyin_paths::JoinPath(
                    directory, L"PinyinIMEDictService.exe"))) {
                serviceDirectory = directory;
                break;
            }
        }
    }
    std::vector<std::wstring> restartDirectories;
    if (!serviceDirectory.empty()) restartDirectories.push_back(serviceDirectory);
    DictionaryServiceRestartGuard serviceRestart(
        dictionaryServiceWasRunning, restartDirectories);
    sink(8, L"正在停止旧版后台服务...", L"停止 PinyinIMEDictService.exe");
    const bool serviceStopFailed =
        !serviceDirectory.empty() && !StopServiceBestEffort(serviceDirectory);

    RestartManagerSession restartManager;
    if (!restartManager.Open(lockedResources)) {
        error = L"无法检查文件占用，安装已停止";
        return false;
    }
    sink(9, L"正在检查文件占用...", L"调用 Restart Manager");
    RestartManagerSession::AutoCloseOptions autoClose;
    autoClose.directories.push_back(installDir);
    if (_wcsicmp(oldLocation.c_str(), installDir.c_str()) != 0) {
        autoClose.directories.push_back(oldLocation);
    }
    const RestartManagerSession::Resolution resolution =
        restartManager.Resolve(owner, L"安装", false, &autoClose);
    if (resolution == RestartManagerSession::Resolution::Cancelled) {
        error = L"用户取消了安装";
        return false;
    }
    if (resolution == RestartManagerSession::Resolution::Failed ||
        resolution == RestartManagerSession::Resolution::RebootCleanup) {
        error = L"无法处理文件占用，安装已停止";
        return false;
    }
    bool deferCoreFiles =
        resolution == RestartManagerSession::Resolution::ContinueWithPendingReboot ||
        serviceStopFailed || !registeredPendingRoots.empty();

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

    // If a previous deferred install registered files for reboot, the exact
    // registered source paths must all still exist in this payload. Otherwise
    // old PendingFileRenameOperations could resurrect files that the new
    // version intentionally removed.
    if (!registeredPendingRoots.empty()) {
        for (const auto& entry : registeredPendingRoots) {
            const std::wstring newSource = pinyin_paths::JoinPath(staging, entry.first);
            const std::wstring pendingSource = pinyin_paths::JoinPath(entry.second, entry.first);
            if (!FileExists(newSource) || !FileExists(pendingSource)) {
                error = L"上次延迟安装尚未重启且暂存文件不完整；请先重启 Windows 后重试";
                CleanupStaging(staging);
                return false;
            }
            install_state::PendingFile newFingerprint;
            install_state::PendingFile oldFingerprint;
            if (!install_state::ComputeFileFingerprint(newSource, &newFingerprint, nullptr) ||
                !install_state::ComputeFileFingerprint(pendingSource, &oldFingerprint, nullptr) ||
                newFingerprint.size != oldFingerprint.size ||
                newFingerprint.hash != oldFingerprint.hash) {
                error = L"上次延迟安装尚未重启，检测到不同版本的安装包；请先重启 Windows 后重试";
                CleanupStaging(staging);
                return false;
            }
        }
    }

    sink(38, L"正在创建安装目录...", installDir);
    if (!EnsureDirectory(installDir)) {
        error = L"无法创建安装目录: " + installDir;
        CleanupStaging(staging);
        return false;
    }

    // The dictionary service was stopped before the occupancy check. Do not
    // restart it until the new files are in place and registration runs.
    if (!deferCoreFiles) {
        // explorer.exe can be relaunched automatically after a forced kill.
        // Close any such replacement shell now so it cannot re-lock the old
        // DLLs before the copy; the captured original identity is restored
        // immediately after the replacement completes below.
        restartManager.CloseRestartedExplorers();
        if (!CoreFilesReplaceableNow(installDir)) {
            // Restart Manager can miss a short-lived or custom host. Fall back to
            // the non-disruptive path rather than attempting a mixed copy.
            deferCoreFiles = true;
            sink(38, L"核心组件仍被占用，将改为重启后生效",
                 L"保留所有正在运行的程序");
        }
    }

    std::vector<install_state::PendingFile> pendingFiles;
    if (!CopyStagingTree(staging, installDir, pendingRoot, sink, 38, 70,
                         deferCoreFiles, registeredPendingRoots,
                         rebootRequired, pendingFiles, error)) {
        if (rebootRequired || !pendingFiles.empty()) {
            std::wstring stateError;
            if (!SavePendingInstallState(installDir, pendingRoot, install_state::State::RepairRequired,
                    pendingFiles, true, error, stateError) && !stateError.empty()) {
                error += L"\r\n\r\n" + stateError;
            }
        }
        serviceRestart.Release();
        CleanupStaging(staging);
        return false;
    }

    bool coreSetMixedOnDisk = false;
    if (!deferCoreFiles && HasPendingCoreFile(pendingFiles)) {
        if (!StageCoreGroupForReboot(staging, installDir, pendingRoot,
                                     registeredPendingRoots, rebootRequired, pendingFiles)) {
            error = L"核心组件在复制期间变为占用状态，且无法整组暂存，安装已停止";
            if (!pendingFiles.empty()) {
                std::wstring stateError;
                SavePendingInstallState(installDir, pendingRoot, install_state::State::RepairRequired,
                                        pendingFiles, true, error, stateError);
            }
            serviceRestart.Release();
            CleanupStaging(staging);
            return false;
        }
        // A core file became busy during CopyStagingTree and some files may
        // already have been overwritten in place. Treat this as a deferred
        // upgrade and do not restart or invoke maintenance on the mixed set.
        deferCoreFiles = true;
        coreSetMixedOnDisk = true;
    }

    // A normal deferred upgrade kept every core binary in place, so restart
    // the previous service BEFORE writing PendingReboot. That lets the old
    // service keep serving without observing the pending state and trying to
    // rebuild against half-upgraded binaries. If a mid-copy lock forced the
    // group to be staged, leave the service stopped instead.
    if (deferCoreFiles) {
        if (!coreSetMixedOnDisk) serviceRestart.RestartNow();
        serviceRestart.Release();
    }

    if (rebootRequired) {
        std::wstring stateError;
        if (!SavePendingInstallState(installDir, pendingRoot, install_state::State::PendingReboot,
                pendingFiles, true, L"安装文件已暂存，等待重启完成替换", stateError)) {
            CleanupStaging(staging);
            error = stateError;
            return false;
        }
    }

    // If the user chose to force-close explorer.exe, restore it as soon as the
    // core files have been replaced (or staged for reboot). Do not leave the
    // desktop without a shell while dictionary compilation and registration
    // continue in the background.
    restartManager.RestartExplorerApplications();

    const std::wstring appExe = pinyin_paths::JoinPath(installDir, L"PinyinIME.exe");
    auto failInstall = [&](const std::wstring& detail) {
        std::wstring failure = detail;
        if (rebootRequired || !pendingFiles.empty()) {
            std::wstring ignored;
            SavePendingInstallState(installDir, pendingRoot, install_state::State::RepairRequired,
                                    pendingFiles, true, failure, ignored);
        }
        serviceRestart.Release();
        CleanupStaging(staging);
        error = std::move(failure);
        return false;
    };

    if (!FileExists(appExe)) {
        return failInstall(L"安装后缺少 PinyinIME.exe");
    }

    if (createStartMenu || createDesktop) {
        sink(71, L"正在创建快捷方式...",
             (createStartMenu ? L"开始菜单" : L"") +
             std::wstring(createStartMenu && createDesktop ? L" / " : L"") +
             (createDesktop ? L"桌面" : L""));
        std::wstring shortcutError;
        if (!CreateApplicationShortcuts(installDir, createStartMenu, createDesktop,
                                        &shortcutError)) {
            std::wstring message = L"无法创建快捷方式";
            if (!shortcutError.empty()) message += L"\r\n\r\n" + shortcutError;
            return failInstall(message);
        }
    }

    sink(72, L"正在准备词库...", L"dict_compiler.exe");
    if (deferCoreFiles) {
        // The old service may still have dict.bin mapped. The new service rebuilds
        // it after reboot as part of the verified pending-install finalization.
        sink(72, L"词库将在重启后自动重建", L"等待新版服务启动");
    } else {
        const ProcessRunResult compile = RunHiddenAndWait(appExe,
            L"--maintenance-compile-dict --install-dir \"" + installDir + L"\"",
            installDir, 11 * 60 * 1000);
        if (!compile.started || compile.timedOut || compile.exitCode != 0) {
            std::wstring message = compile.timedOut ? L"词库编译超时" : L"词库编译失败";
            const std::wstring log = ReadFileTailUtf8(pinyin_paths::JoinPath(
                pinyin_paths::GetPinyinLogsDirectoryW(), L"maintenance.log"));
            if (!log.empty()) message += L"\r\n\r\n" + log;
            return failInstall(message);
        }
    }
    CleanupStaging(staging);

    if (!deferCoreFiles) {
        sink(85, L"正在注册输入法...", L"COM / TSF / 开机启动 / 后台服务");
        const ProcessRunResult registrationResult = RunHiddenAndWait(appExe,
            L"--maintenance-register --install-dir \"" + installDir + L"\"",
            installDir, 3 * 60 * 1000);
        registrationWarning = !registrationResult.started || registrationResult.timedOut ||
            registrationResult.exitCode != 0;
        if (registrationWarning && !rebootRequired) {
            std::wstring message = L"输入法注册或后台服务启动失败";
            message += L"（退出码 " + std::to_wstring(registrationResult.exitCode) + L"）";
            const std::wstring log = ReadFileTailUtf8(pinyin_paths::JoinPath(
                pinyin_paths::GetPinyinLogsDirectoryW(), L"maintenance.log"));
            const std::wstring serviceLog = ReadFileTailUtf8(pinyin_paths::JoinPath(
                pinyin_paths::GetPinyinLogsDirectoryW(), L"service.log"));
            if (!log.empty()) message += L"\r\n\r\n" + log;
            if (!serviceLog.empty()) message += L"\r\n\r\n" + serviceLog;
            return failInstall(message);
        }
    } else {
        registrationWarning = false;
    }

    sink(95, L"正在写入卸载信息...", L"HKLM\\...\\Uninstall\\PinyinIME");
    const std::wstring uninstaller = pinyin_paths::JoinPath(installDir, L"uninstaller.exe");
    if (!WriteUninstallEntry(installDir, uninstaller)) {
        return failInstall(L"无法写入卸载注册表项");
    }

    if (!registeredLocation.empty() && _wcsicmp(oldLocation.c_str(), installDir.c_str()) != 0 &&
        DirectoryExists(oldLocation) && oldLocation.size() > 3) {
        bool oldRebootRequired = false;
        DeleteTreeWithRebootFallback(oldLocation, oldRebootRequired);
        rebootRequired = rebootRequired || oldRebootRequired;
    }

    if (rebootRequired) {
        std::wstring stateError;
        if (!SavePendingInstallState(installDir, pendingRoot, install_state::State::PendingReboot,
                pendingFiles, true,
                L"安装已完成，等待重启替换正在使用的组件", stateError)) {
            error = stateError;
            return false;
        }
    } else {
        std::wstring stateError;
        if (!install_state::Remove(install_state::DefaultPath(), &stateError)) {
            error = L"无法清除旧的安装状态";
            if (!stateError.empty()) error += L"：\r\n" + stateError;
            return false;
        }
    }

    serviceRestart.Release();
    explorerRestartWarning = !restartManager.RestartApplications();
    sink(100, L"安装完成",
         explorerRestartWarning
             ? L"部分程序未能自动恢复"
             : (rebootRequired ? L"部分文件将在重启后替换" : L"安装成功"));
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
    bool explorerRestartWarning = false;
    std::wstring error;
    bool success = PerformInstall(state->installDir, state->hwnd,
        state->createStartMenu, state->createDesktop,
        [state](int percent, const std::wstring& status, const std::wstring& logLine) {
            SetUiProgress(state, percent, status, logLine);
        }, error, reboot, registrationWarning, explorerRestartWarning);

    EnterCriticalSection(&state->lock);
    state->running = false;
    state->success = success;
    state->rebootRequired = reboot;
    state->registrationWarning = registrationWarning;
    state->explorerRestartWarning = explorerRestartWarning;
    state->error = error;
    if (success) {
        if (reboot) {
            state->finishMessage =
                L"极简拼音输入法已完成安装，但部分正在使用的组件尚未更新。\r\n\r\n"
                L"需要重启 Windows。重启后，新版本输入法才能完整生效。\r\n\r\n"
                L"如果选择稍后重启，请在方便时保存工作并重启计算机。";
            if (explorerRestartWarning) {
                state->finishMessage +=
                    L"\r\n\r\n注意：explorer.exe 未能自动重新启动，"
                    L"请在重启并登录 Windows 后确认桌面已恢复。";
            }
        } else if (registrationWarning && explorerRestartWarning) {
            state->finishMessage =
                L"文件安装与卸载信息已写入，但组件注册和 explorer.exe "
                L"自动重新启动均未完全成功。\r\n\r\n"
                L"请按 Ctrl+Shift+Esc 打开任务管理器，选择“运行新任务”并输入 "
                L"explorer.exe，然后重启 Windows 完成组件注册。";
        } else if (registrationWarning) {
            state->finishMessage =
                L"文件安装与卸载信息已写入，但组件注册未完全成功。\r\n"
                L"请重启 Windows 后再次运行安装程序完成注册。";
        } else if (explorerRestartWarning) {
            state->finishMessage =
                L"极简拼音输入法已安装到本机，但 explorer.exe 未能自动重新启动。\r\n\r\n"
                L"请按 Ctrl+Shift+Esc 打开任务管理器，选择“运行新任务”并输入 "
                L"explorer.exe。";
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

bool EnableShutdownPrivilege(std::wstring& error) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
            TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        error = L"无法获取关机权限: " + FormatError(GetLastError());
        return false;
    }

    TOKEN_PRIVILEGES privileges = {};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    const BOOL found = LookupPrivilegeValueW(
        nullptr, SE_SHUTDOWN_NAME, &privileges.Privileges[0].Luid);
    BOOL adjusted = FALSE;
    if (found) {
        SetLastError(ERROR_SUCCESS);
        adjusted = AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr);
    }
    const DWORD adjustError = GetLastError();
    CloseHandle(token);
    if (!found || !adjusted || adjustError == ERROR_NOT_ALL_ASSIGNED) {
        error = L"无法启用系统重启权限: " + FormatError(adjustError);
        return false;
    }
    return true;
}

bool RestartWindows(HWND owner) {
    std::wstring error;
    if (!EnableShutdownPrivilege(error)) {
        MessageBoxW(owner, error.c_str(), L"无法立即重启", MB_OK | MB_ICONERROR);
        return false;
    }
    if (!ExitWindowsEx(EWX_REBOOT,
            SHTDN_REASON_MAJOR_SOFTWARE | SHTDN_REASON_MINOR_INSTALLATION |
            SHTDN_REASON_FLAG_PLANNED)) {
        const std::wstring message = L"Windows 未能开始重启。请保存工作后手动重启计算机。\r\n\r\n" +
            FormatError(GetLastError());
        MessageBoxW(owner, message.c_str(), L"无法立即重启", MB_OK | MB_ICONERROR);
        return false;
    }
    return true;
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

        install_state::Record pendingRecord;
        std::wstring stateError;
        if (install_state::Load(&pendingRecord, install_state::DefaultPath(), &stateError)) {
            if (pendingRecord.state == install_state::State::RebootCompleted) {
                install_state::Remove(install_state::DefaultPath(), nullptr);
            } else if (pendingRecord.state == install_state::State::PendingReboot) {
                SetDlgItemTextW(dialog, IDC_HEADER_SUBTITLE,
                    L"上次覆盖安装仍在等待重启完成");
                SetDlgItemTextW(dialog, IDC_WELCOME_TITLE,
                    L"继续完成上次安装");
                SetDlgItemTextW(dialog, IDC_MODE_HINT,
                    L"部分正在使用的组件尚未更新。请重启 Windows，或重新运行安装程序进行修复。");
            } else if (pendingRecord.state == install_state::State::RepairRequired) {
                SetDlgItemTextW(dialog, IDC_HEADER_SUBTITLE,
                    L"上次安装需要修复");
                SetDlgItemTextW(dialog, IDC_WELCOME_TITLE,
                    L"修复极简拼音输入法安装");
                SetDlgItemTextW(dialog, IDC_MODE_HINT,
                    L"上次安装未能完整生效。重新运行本安装程序可修复组件，并保留用户词库与设置。");
            }
        }

        installer_theme::MakeFrameless(dialog);
        installer_theme::Apply(dialog);
        LayoutDialog(dialog);
        CenterDialog(dialog);
        SetForegroundWindow(dialog);
        SetFocus(dialog);
        if (state->previewFinishReboot) {
            state->success = true;
            state->rebootRequired = true;
            state->finishMessage =
                L"极简拼音输入法已完成安装，但部分正在使用的组件尚未更新。\r\n\r\n"
                L"需要重启 Windows。重启后，新版本输入法才能完整生效。\r\n\r\n"
                L"如果选择稍后重启，请在方便时保存工作并重启计算机。";
            PostMessageW(dialog, WM_APP_DONE, 0, 0);
        }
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
            if (g_page == Page::Finish) {
                EndDialog(dialog, 1);
                return TRUE;
            }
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
                if (state->rebootRequired) {
                    if (RestartWindows(dialog)) EndDialog(dialog, 1);
                    return TRUE;
                }
                if (installer_theme::GetCheckState(dialog, IDC_LAUNCH_SETTINGS))
                    LaunchSettings(state->installDir);
                EndDialog(dialog, 1);
            } else if (g_page == Page::Error) {
                EndDialog(dialog, 0);
            }
            return TRUE;
        case IDC_CANCEL_BUTTON:
        case IDCANCEL:
            if (g_page == Page::Finish) {
                EndDialog(dialog, 1);
                return TRUE;
            }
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
        warning = state->registrationWarning || state->explorerRestartWarning;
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
            if (reboot) {
                SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"立即重启计算机");
                SetDlgItemTextW(dialog, IDC_CANCEL_BUTTON, L"稍后重启");
                ShowWindow(GetDlgItem(dialog, IDC_CANCEL_BUTTON), SW_SHOW);
                EnableWindow(GetDlgItem(dialog, IDC_CANCEL_BUTTON), TRUE);
            } else {
                SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"完成");
                SetDlgItemTextW(dialog, IDC_CANCEL_BUTTON, L"取消");
                ShowWindow(GetDlgItem(dialog, IDC_CANCEL_BUTTON), SW_HIDE);
            }
            EnableWindow(GetDlgItem(dialog, IDC_PRIMARY_BUTTON), TRUE);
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
        if (g_page == Page::Finish) {
            EndDialog(dialog, 1);
            return TRUE;
        }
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

    PinyinSettings appearanceSettings;
    const std::string settingsPath =
        pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinSettingsPathW());
    if (!appearanceSettings.loadFromFile(settingsPath)) {
        pinyin_theme::ApplyFirstInstallAppearance(appearanceSettings);
    }
#ifdef PINYINIME_UI_PREVIEW
    if (HasArgument(commandLine, L"--ui-preview-dark")) {
        appearanceSettings.followSystemTheme = false;
        appearanceSettings.applySkin(3);
    } else if (HasArgument(commandLine, L"--ui-preview-light")) {
        appearanceSettings.followSystemTheme = false;
        appearanceSettings.applySkin(8);
    }
#endif
    installer_theme::SetPalette(pinyin_theme::ResolveUiPalette(appearanceSettings));

    UiState state;
    InitializeCriticalSection(&state.lock);
    state.instance = instance;
    state.previewFinishReboot = HasArgument(commandLine, L"--ui-preview-finish-reboot");
    g_page = Page::Welcome;
    INT_PTR result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_INSTALLER), nullptr,
        InstallerDialogProc, (LPARAM)&state);
    DeleteCriticalSection(&state.lock);
    CoUninitialize();
    return result == -1 ? 1 : 0;
}
