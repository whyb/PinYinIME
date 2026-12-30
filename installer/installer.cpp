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
#include "uninstall_flow.h"
#include "installer_resources.h"
#include "installer_theme.h"
#include "../shared/pinyin_settings.h"
#include "../shared/theme_utils.h"
#include "../shared/runtime_paths.h"
#include "../shared/windows_architecture.h"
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
    L"PinyinIME.exe", L"PinyinIMEDictService.exe", L"dict_compiler.exe",
    L"uninstaller.exe",
    pinyin_platform::kTsfDllX86, pinyin_platform::kTsfDllX64,
    pinyin_platform::kTsfDllArm64, pinyin_platform::kTsfDllArm64X,
    pinyin_platform::kImeX86,
    // Previous flat payload names remain recognized for replacement installs.
    L"PinyinIMETSF.dll", L"PinyinIMETSF32.dll", L"PinyinIMEIMM32.ime"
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
            L"bin\\x86\\PinyinIME.exe", L"bin\\x86\\PinyinIMEDictService.exe",
            L"bin\\x86\\dict_compiler.exe", L"bin\\x86\\uninstaller.exe",
            L"bin\\x64\\PinyinIME.exe", L"bin\\x64\\PinyinIMEDictService.exe",
            L"bin\\x64\\dict_compiler.exe", L"bin\\x64\\uninstaller.exe",
            L"bin\\arm64\\PinyinIME.exe", L"bin\\arm64\\PinyinIMEDictService.exe",
            L"bin\\arm64\\dict_compiler.exe", L"bin\\arm64\\uninstaller.exe",
            L"PinyinIMETSFx86.dll",
            L"PinyinIMETSFx64.dll",
            L"PinyinIMETSFarm64.dll",
            L"PinyinIMETSFarm64x.dll",
            L"PinyinIMEIMMx86.ime",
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
            L"cn_dicts\\Twemoji.Mozilla.ttf", L"cn_dicts\\pinyin_typo.tsv",
            L"TWEMOJI_LICENSE.md"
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

std::wstring TempStagingDirectory() {
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    wchar_t suffix[64];
    swprintf_s(suffix, L"PinyinIME-Setup-%lu", GetCurrentProcessId());
    return pinyin_paths::JoinPath(temp, suffix);
}

void CleanupStaging(const std::wstring& staging) {
    size_t ignored = 0;
    DeleteTreeImmediately(staging, &ignored);
}

bool HasProductInstallFiles(const std::wstring& directory) {
    for (const wchar_t* name : kCoreFileNames) {
        if (FileExists(pinyin_paths::JoinPath(directory, name))) return true;
    }
    return false;
}

bool SameDirectory(const std::wstring& left, const std::wstring& right) {
    return _wcsicmp(NormalizeDir(left).c_str(), NormalizeDir(right).c_str()) == 0;
}

void AddUniqueDirectory(std::vector<std::wstring>* directories,
                        const std::wstring& directory) {
    const std::wstring normalized = NormalizeDir(directory);
    if (normalized.empty()) return;
    for (const auto& existing : *directories) {
        if (SameDirectory(existing, normalized)) return;
    }
    directories->push_back(normalized);
}

void AppendCoreResources(const std::wstring& directory,
                         std::vector<std::wstring>* resources) {
    for (const wchar_t* name : kCoreFileNames) {
        const std::wstring path = pinyin_paths::JoinPath(directory, name);
        if (FileExists(path)) resources->push_back(path);
    }
}

using RelativePathMapper = std::function<bool(
    const std::wstring& sourceRelative, std::wstring* targetRelative)>;

bool CopyStagingTree(const std::wstring& sourceRoot,
                     const std::wstring& targetRoot,
                     const ProgressSink& sink,
                     int startPercent, int endPercent,
                     std::wstring& error,
                     const RelativePathMapper& mapRelative = {}) {
    auto includeFile = [&](const std::wstring& relative, std::wstring* mapped) {
        if (!mapRelative) {
            if (mapped) *mapped = relative;
            return true;
        }
        return mapRelative(relative, mapped);
    };

    uint64_t total = 0;
    uint64_t copied = 0;
    std::function<void(const std::wstring&, const std::wstring&)> calculate =
        [&](const std::wstring& directory, const std::wstring& relative) {
            WIN32_FIND_DATAW data = {};
            HANDLE find = FindFirstFileW(
                pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
            if (find == INVALID_HANDLE_VALUE) return;
            do {
                if (wcscmp(data.cFileName, L".") == 0 ||
                    wcscmp(data.cFileName, L"..") == 0) {
                    continue;
                }
                const std::wstring child = pinyin_paths::JoinPath(directory, data.cFileName);
                const std::wstring childRelative = relative.empty()
                    ? data.cFileName
                    : pinyin_paths::JoinPath(relative, data.cFileName);
                if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    std::wstring ignored;
                    if (includeFile(childRelative, &ignored)) {
                        calculate(child, childRelative);
                    }
                } else {
                    std::wstring mapped;
                    if (includeFile(childRelative, &mapped)) {
                        total += ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
                    }
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        };
    calculate(sourceRoot, L"");

    std::function<bool(const std::wstring&, const std::wstring&)> copyTree =
        [&](const std::wstring& source, const std::wstring& relative) -> bool {
            WIN32_FIND_DATAW data = {};
            HANDLE find = FindFirstFileW(
                pinyin_paths::JoinPath(source, L"*").c_str(), &data);
            if (find == INVALID_HANDLE_VALUE) {
                const DWORD findError = GetLastError();
                if (findError == ERROR_FILE_NOT_FOUND ||
                    findError == ERROR_PATH_NOT_FOUND) {
                    return true;
                }
                error = L"无法枚举安装文件: " + FormatError(findError);
                return false;
            }
            do {
                if (wcscmp(data.cFileName, L".") == 0 ||
                    wcscmp(data.cFileName, L"..") == 0) {
                    continue;
                }
                const std::wstring childSource =
                    pinyin_paths::JoinPath(source, data.cFileName);
                const std::wstring childRelative = relative.empty()
                    ? data.cFileName
                    : pinyin_paths::JoinPath(relative, data.cFileName);
                std::wstring mappedRelative;
                if (!includeFile(childRelative, &mappedRelative)) continue;
                const std::wstring childTarget =
                    pinyin_paths::JoinPath(targetRoot, mappedRelative);
                if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    if (!EnsureDirectory(childTarget) ||
                        !copyTree(childSource, childRelative)) {
                        FindClose(find);
                        return false;
                    }
                } else {
                    const std::wstring parent = ParentDirectory(childTarget);
                    if (!EnsureDirectory(parent)) {
                        error = L"无法创建目录: " + parent;
                        FindClose(find);
                        return false;
                    }
                    SetFileAttributesW(childTarget.c_str(), FILE_ATTRIBUTE_NORMAL);
                    if (!CopyFileW(childSource.c_str(), childTarget.c_str(), FALSE)) {
                        error = L"复制文件失败: " + mappedRelative + L" (" +
                                FormatError(GetLastError()) + L")";
                        FindClose(find);
                        return false;
                    }
                    copied += ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
                    const int percent = total == 0
                        ? endPercent
                        : startPercent + static_cast<int>(
                            (endPercent - startPercent) * copied / total);
                    sink(percent, L"正在复制文件...", mappedRelative);
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
            return true;
        };
    return copyTree(sourceRoot, L"");
}

bool UseCommonStagingPath(const std::wstring& relative, std::wstring* mapped) {
    if (relative.empty()) return false;
    std::wstring first = relative;
    const size_t separator = first.find_first_of(L"\\/");
    if (separator != std::wstring::npos) first.resize(separator);
    if (_wcsicmp(first.c_str(), L"bin") == 0 ||
        pinyin_platform::IsKnownTsfOrImeName(first)) {
        return false;
    }
    if (mapped) *mapped = relative;
    return true;
}

bool FlattenStagingPath(const std::wstring& relative, std::wstring* mapped) {
    if (mapped) *mapped = FileName(relative);
    return mapped != nullptr && !mapped->empty();
}

bool DeployStagedPayload(const std::wstring& staging,
                         const std::wstring& installDir,
                         const pinyin_platform::PlatformInfo& platform,
                         const ProgressSink& sink,
                         std::wstring& error) {
    const std::wstring binSource = pinyin_paths::JoinPath(
        pinyin_paths::JoinPath(staging, L"bin"),
        pinyin_platform::ArchitectureDirectoryName(platform.native_architecture));
    if (!DirectoryExists(binSource)) {
        error = L"安装包缺少当前系统架构的程序文件: " + binSource;
        return false;
    }

    if (!CopyStagingTree(staging, installDir, sink, 38, 54, error,
                         UseCommonStagingPath)) {
        return false;
    }
    if (!CopyStagingTree(binSource, installDir, sink, 54, 62, error,
                         FlattenStagingPath)) {
        return false;
    }

    const std::vector<std::wstring> components =
        pinyin_platform::RequiredInputComponentNames(platform);
    const int componentSpan = components.empty() ? 0 : 8 / (int)components.size();
    int componentIndex = 0;
    for (const std::wstring& name : components) {
        const std::wstring source = pinyin_paths::JoinPath(staging, name);
        const std::wstring target = pinyin_paths::JoinPath(installDir, name);
        if (!FileExists(source)) {
            error = L"安装包缺少组件: " + name;
            return false;
        }
        SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!CopyFileW(source.c_str(), target.c_str(), FALSE)) {
            error = L"复制输入法组件失败: " + name + L" (" +
                    FormatError(GetLastError()) + L")";
            return false;
        }
        componentIndex += 1;
        sink(62 + componentIndex * componentSpan, L"正在部署输入法组件...", name);
    }
    return true;
}

bool CollectDeployedFilesForReboot(
        const std::wstring& root,
        const std::wstring& relative,
        std::vector<std::pair<std::wstring, std::wstring>>* files,
        std::wstring& error) {
    WIN32_FIND_DATAW data = {};
    const std::wstring pattern = pinyin_paths::JoinPath(root, L"*");
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            return true;
        }
        error = L"无法枚举重启暂存文件: " + FormatError(code);
        return false;
    }
    do {
        if (wcscmp(data.cFileName, L".") == 0 ||
            wcscmp(data.cFileName, L"..") == 0) {
            continue;
        }
        const std::wstring source = pinyin_paths::JoinPath(root, data.cFileName);
        const std::wstring childRelative = relative.empty()
            ? data.cFileName
            : pinyin_paths::JoinPath(relative, data.cFileName);
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!CollectDeployedFilesForReboot(
                    source, childRelative, files, error)) {
                FindClose(find);
                return false;
            }
        } else {
            files->emplace_back(source, childRelative);
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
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
    if (normalizedInstall.empty() || normalizedPending.size() <= normalizedInstall.size() + 1 ||
        _wcsnicmp(normalizedPending.c_str(), normalizedInstall.c_str(),
                  normalizedInstall.size()) != 0 ||
        normalizedPending[normalizedInstall.size()] != L'\\') {
        error = L"待安装暂存目录不在安装目录内";
        return false;
    }

    install_state::Record record;
    record.state = state;
    record.version = pinyin_paths::Utf8FromWide(VersionString());
    record.install_dir = pinyin_paths::Utf8FromWide(normalizedInstall);
    record.pending_root = pinyin_paths::Utf8FromWide(
        normalizedPending.substr(normalizedInstall.size() + 1));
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

bool StageInstallForReboot(const std::wstring& staging,
                           const std::wstring& installDir,
                           bool createStartMenu,
                           bool createDesktop,
                           const ProgressSink& sink,
                           std::wstring& error) {
    if (!EnsureDirectory(installDir)) {
        error = L"无法创建安装目录: " + installDir;
        return false;
    }

    const std::wstring pendingRoot = pinyin_paths::JoinPath(
        pinyin_paths::JoinPath(installDir, L".pending"), VersionString());
    size_t ignored = 0;
    DeleteTreeImmediately(pendingRoot, &ignored);
    if (!EnsureDirectory(pendingRoot)) {
        error = L"无法创建重启暂存目录: " + pendingRoot;
        return false;
    }

    sink(20, L"安装程序由当前输入法占用，改为重启后自动替换",
         L"不会关闭安装程序自身，也不会弹出强制关闭确认");
    if (!DeployStagedPayload(staging, pendingRoot,
                             pinyin_platform::CurrentPlatform(), sink, error)) {
        return false;
    }

    std::vector<std::pair<std::wstring, std::wstring>> files;
    if (!CollectDeployedFilesForReboot(pendingRoot, L"", &files, error)) {
        return false;
    }
    if (files.empty()) {
        error = L"重启暂存目录中没有可部署文件";
        return false;
    }

    std::vector<install_state::PendingFile> pendingFiles;
    pendingFiles.reserve(files.size());
    for (const auto& file : files) {
        const std::wstring target = pinyin_paths::JoinPath(installDir, file.second);
        const std::wstring targetParent = ParentDirectory(target);
        if (!EnsureDirectory(targetParent)) {
            error = L"无法创建重启替换目标目录: " + targetParent;
            return false;
        }

        install_state::PendingFile fingerprint;
        std::wstring fingerprintError;
        if (!install_state::ComputeFileFingerprint(
                file.first, &fingerprint, &fingerprintError)) {
            error = L"无法校验重启暂存文件: " + file.second;
            if (!fingerprintError.empty()) error += L"\r\n" + fingerprintError;
            return false;
        }
        fingerprint.relative_path = pinyin_paths::Utf8FromWide(file.second);
        if (fingerprint.relative_path.empty()) {
            error = L"无法编码重启暂存文件路径: " + file.second;
            return false;
        }
        pendingFiles.push_back(std::move(fingerprint));
    }

    // Persist the transaction before registering any PendingFileRenameOperations
    // so a crash during staging still leaves a recoverable state file.
    if (!SavePendingInstallState(
            installDir, pendingRoot, install_state::State::PendingReboot,
            pendingFiles, false,
            L"正在安排安装程序自锁后的重启替换",
            error)) {
        return false;
    }
    for (const auto& file : files) {
        const std::wstring target = pinyin_paths::JoinPath(installDir, file.second);
        SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!MoveFileExW(file.first.c_str(), target.c_str(),
                         MOVEFILE_DELAY_UNTIL_REBOOT | MOVEFILE_REPLACE_EXISTING)) {
            error = L"无法安排重启后替换文件: " + file.second + L" (" +
                    FormatError(GetLastError()) + L")";
            return false;
        }
    }
    if (!SavePendingInstallState(
            installDir, pendingRoot, install_state::State::PendingReboot,
            pendingFiles, true,
            L"安装程序自身被当前输入法占用；新版本已完整暂存，等待重启替换",
            error)) {
        return false;
    }

    const std::wstring uninstaller =
        pinyin_paths::JoinPath(installDir, L"uninstaller.exe");
    if (!WriteUninstallEntry(installDir, uninstaller)) {
        error = L"无法写入重启升级的卸载信息";
        return false;
    }
    if (!ServiceManager::installAutoStart(installDir)) {
        error = L"无法创建重启后继续安装所需的开机任务";
        return false;
    }
    if (createStartMenu || createDesktop) {
        std::wstring shortcutError;
        if (!CreateApplicationShortcuts(installDir, createStartMenu, createDesktop,
                                        &shortcutError)) {
            error = shortcutError.empty()
                ? L"无法创建重启升级后的快捷方式"
                : shortcutError;
            return false;
        }
    }
    sink(100, L"新版本已暂存，等待重启完成替换",
         L"重启 Windows 后会自动替换文件、重建词库并刷新输入法注册");
    return true;
}

bool PerformInstall(const std::wstring& requestedDirectory, HWND owner,
                    bool createStartMenu, bool createDesktop,
                    const ProgressSink& sink, std::wstring& error,
                    bool& rebootRequired, bool& registrationWarning,
                    bool& explorerRestartWarning) {
    error.clear();
    rebootRequired = false;
    registrationWarning = false;
    explorerRestartWarning = false;

    const std::wstring installDir = NormalizeDir(requestedDirectory);
    if (installDir.empty()) { error = L"安装路径不能为空"; return false; }
    if (installDir.size() >= MAX_PATH) { error = L"安装路径过长"; return false; }
    if (installDir.size() <= 3) { error = L"不能直接安装到磁盘根目录"; return false; }

    const pinyin_platform::PlatformInfo platform = pinyin_platform::CurrentPlatform();
    sink(3, L"正在检查安装环境...",
         std::wstring(L"管理员权限检查通过；目标架构: ") +
             pinyin_platform::ArchitectureDirectoryName(platform.native_architecture));
    std::wstring dataDetail;
    if (!PrepareProgramData(&dataDetail)) { error = dataDetail; return false; }

    const std::wstring registeredLocation = ReadRegistryString(
        HKEY_LOCAL_MACHINE, UninstallKeyPath(), L"InstallLocation");
    const std::wstring oldLocation = registeredLocation.empty()
        ? installDir : NormalizeDir(registeredLocation);

    // Preserve legacy settings/user dictionaries that still lived next to the
    // old binaries before any explicit uninstall deletes that directory.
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

    // Validate and extract the complete new payload before touching the old
    // installation. A broken package must never leave an uninstalled machine.
    PayloadReader payload;
    if (!payload.Open(SelfPath(), error) || !payload.HasRequiredFiles()) {
        if (error.empty()) error = L"安装包缺少必要文件";
        return false;
    }
    const std::wstring staging = TempStagingDirectory();
    CleanupStaging(staging);
    sink(6, L"正在校验新安装包...", L"解压安装 payload");
    if (!payload.Extract(staging, error,
            [&](uint64_t done, uint64_t total, const std::wstring& path) {
                const int percent = 6 + static_cast<int>(
                    12 * done / (total ? total : 1));
                sink(percent, L"正在校验新安装包...", FileName(path));
            })) {
        CleanupStaging(staging);
        return false;
    }

    std::vector<std::wstring> upgradeDirectories;
    auto addUpgradeDirectory = [&](const std::wstring& directory) {
        const std::wstring normalized = NormalizeDir(directory);
        if (normalized.empty() || normalized.size() <= 3) return;
        // Only product-owned files justify deleting a directory. This guard
        // prevents a stale/malicious Uninstall registry value from pointing at
        // an unrelated directory such as Program Files itself.
        if (!HasProductInstallFiles(normalized)) return;
        AddUniqueDirectory(&upgradeDirectories, normalized);
    };
    addUpgradeDirectory(oldLocation);
    addUpgradeDirectory(installDir);

    std::vector<std::wstring> checkedDirectories = upgradeDirectories;
    AddUniqueDirectory(&checkedDirectories, installDir);
    for (const auto& directory : checkedDirectories) {
        if (HasPendingFileRenameOperationsForDirectory(directory)) {
            error = L"Windows 已安排在下次重启时清理或替换 "
                    L"“" + directory + L"”中的文件。\n\n"
                    L"为避免旧的重启任务以后删除新版本文件，安装已停止；"
                    L"请先重启 Windows，再重新运行安装程序。";
            CleanupStaging(staging);
            return false;
        }
    }
    std::vector<std::wstring> legacyImePaths;
    const std::wstring legacyImeDirectory = pinyin_tsf::LegacyImeSystemDirectory();
    for (const wchar_t* name : {pinyin_platform::kImeX86,
                                pinyin_platform::kLegacyIme32,
                                pinyin_platform::kOlderIme32}) {
        const std::wstring path = pinyin_paths::JoinPath(legacyImeDirectory, name);
        if (HasPendingFileRenameOperationsForPath(path)) {
            error = L"Windows 已安排在下次重启时替换或删除 "
                    L"“" + path + L"”。\n\n"
                    L"为避免旧的重启任务删除新版本 IMM32 输入法，安装已停止；"
                    L"请先重启 Windows，再重新运行安装程序。";
            CleanupStaging(staging);
            return false;
        }
        if (FileExists(path)) legacyImePaths.push_back(path);
    }

    RestartManagerSession restartManager;
    if (!upgradeDirectories.empty()) {
        EnableDebugPrivilegeBestEffort();
        for (const auto& directory : upgradeDirectories) {
            StopServiceBestEffort(directory);
        }
        if (!upgradeDirectories.empty() &&
            !SameDirectory(upgradeDirectories.front(), installDir)) {
            StopServiceBestEffort(installDir);
        }

        std::vector<std::wstring> lockedResources;
        std::vector<std::wstring> autoCloseDirectories;
        for (const auto& directory : upgradeDirectories) {
            AppendCoreResources(directory, &lockedResources);
            AddUniqueDirectory(&autoCloseDirectories, directory);
        }
        AddUniqueDirectory(&autoCloseDirectories, installDir);
        // War3 and other 32-bit legacy hosts load the IME from SysWOW64, not
        // from the Program Files copy. Track that path too so a running game
        // cannot leave the replacement file locked or pending reboot deletion.
        for (const std::wstring& legacyImePath : legacyImePaths) {
            lockedResources.push_back(legacyImePath);
        }

        if (!restartManager.Open(lockedResources)) {
            error = L"无法检查旧版本文件占用，安装已停止";
            CleanupStaging(staging);
            return false;
        }
        RestartManagerSession::AutoCloseOptions autoClose;
        autoClose.directories = std::move(autoCloseDirectories);
        sink(20, L"正在准备显式卸载旧版本...",
             L"关闭占用程序；settings.json 和 user.dict 将自动保留");
        const RestartManagerSession::Resolution resolution =
            restartManager.Resolve(owner, L"替换安装", false, &autoClose,
                                   true /*replacementMode*/);
        if (resolution == RestartManagerSession::Resolution::Cancelled) {
            error = L"用户取消了替换安装，当前安装未更改";
            CleanupStaging(staging);
            return false;
        }
        if (resolution ==
            RestartManagerSession::Resolution::RebootRequiredBeforeInstall) {
            if (!StageInstallForReboot(staging, installDir,
                                       createStartMenu, createDesktop,
                                       sink, error)) {
                CleanupStaging(staging);
                return false;
            }
            CleanupStaging(staging);
            rebootRequired = true;
            return true;
        }
        if (resolution != RestartManagerSession::Resolution::Proceed) {
            error = L"无法处理旧版本文件占用，安装已停止；当前安装未替换";
            CleanupStaging(staging);
            return false;
        }
        // explorer.exe can be relaunched automatically after a forced close.
        // Keep it stopped through the explicit uninstall and clean install; the
        // same session restores it after registration succeeds.
        restartManager.CloseRestartedExplorers();

        UninstallOptions uninstallOptions;
        uninstallOptions.preserveData = true;
        uninstallOptions.restartApplicationsAfter = false;
        uninstallOptions.allowRebootCleanup = false;
        uninstallOptions.forceOccupiedWithoutPrompt = true;
        for (const auto& directory : upgradeDirectories) {
            sink(22, L"正在显式卸载旧版本（保留设置和用户词库）...", directory);
            bool uninstallReboot = false;
            bool uninstallExplorerWarning = false;
            std::wstring uninstallError;
            const bool uninstalled = PerformUninstallCore(
                directory, uninstallOptions, owner,
                [&](int percent, const std::wstring& status,
                    const std::wstring& logLine) {
                    const int mapped = 22 + percent * 16 / 100;
                    sink(mapped, status, logLine);
                },
                uninstallError, uninstallReboot, uninstallExplorerWarning);
            if (!uninstalled || uninstallReboot) {
                error = uninstallError.empty()
                    ? L"显式卸载旧版本失败，安装已停止"
                    : uninstallError;
                CleanupStaging(staging);
                return false;
            }
        }
    }

    std::wstring stateError;
    if (!install_state::Remove(install_state::DefaultPath(), &stateError)) {
        error = L"无法清除旧的安装状态";
        if (!stateError.empty()) error += L"\r\n" + stateError;
        CleanupStaging(staging);
        return false;
    }

    sink(38, L"正在创建干净安装目录...", installDir);
    if (!EnsureDirectory(installDir)) {
        error = L"无法创建安装目录: " + installDir;
        CleanupStaging(staging);
        return false;
    }

    if (!DeployStagedPayload(staging, installDir, platform, sink, error)) {
        CleanupStaging(staging);
        return false;
    }

    const std::wstring appExe = pinyin_paths::JoinPath(installDir, L"PinyinIME.exe");
    auto failInstall = [&](const std::wstring& detail) {
        CleanupStaging(staging);
        error = detail;
        return false;
    };
    if (!FileExists(appExe)) {
        return failInstall(L"安装后缺少 PinyinIME.exe");
    }
    for (const std::wstring& name :
         pinyin_platform::RequiredInputComponentNames(platform)) {
        if (!FileExists(pinyin_paths::JoinPath(installDir, name))) {
            return failInstall(L"安装后缺少 " + name);
        }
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

    sink(72, L"正在编译词库...", L"dict_compiler.exe");
    const ProcessRunResult compile = RunHiddenAndWait(
        appExe,
        L"--maintenance-compile-dict --install-dir " +
            pinyin_paths::QuoteCommandLineArgument(installDir),
        installDir, 11 * 60 * 1000);
    if (!compile.started || compile.timedOut || compile.exitCode != 0) {
        std::wstring message = compile.timedOut ? L"词库编译超时" : L"词库编译失败";
        if (compile.started && !compile.timedOut) {
            message += L"（退出码 " + std::to_wstring(compile.exitCode) + L"）";
        }
        const std::wstring log = ReadFileTailUtf8(pinyin_paths::JoinPath(
            pinyin_paths::GetPinyinLogsDirectoryW(), L"maintenance.log"));
        if (!log.empty()) message += L"\r\n\r\n" + log;
        return failInstall(message);
    }
    CleanupStaging(staging);

    sink(85, L"正在注册输入法...", L"COM / TSF / IMM32 / 开机启动 / 后台服务");
    const ProcessRunResult registrationResult = RunHiddenAndWait(
        appExe,
        L"--maintenance-register --install-dir " +
            pinyin_paths::QuoteCommandLineArgument(installDir),
        installDir, 3 * 60 * 1000);
    if (!registrationResult.started || registrationResult.timedOut ||
        registrationResult.exitCode != 0) {
        registrationWarning = true;
        std::wstring message =
            registrationResult.timedOut
                ? L"输入法注册超时"
                : L"输入法注册或后台服务启动失败";
        if (registrationResult.started && !registrationResult.timedOut) {
            message += L"（退出码 " +
                       std::to_wstring(registrationResult.exitCode) + L"）";
        }
        const std::wstring log = ReadFileTailUtf8(pinyin_paths::JoinPath(
            pinyin_paths::GetPinyinLogsDirectoryW(), L"maintenance.log"));
        const std::wstring serviceLog = ReadFileTailUtf8(pinyin_paths::JoinPath(
            pinyin_paths::GetPinyinLogsDirectoryW(), L"service.log"));
        if (!log.empty()) message += L"\r\n\r\n" + log;
        if (!serviceLog.empty()) message += L"\r\n\r\n" + serviceLog;
        return failInstall(message);
    }

    sink(95, L"正在写入卸载信息...", L"HKLM\\...\\Uninstall\\PinyinIME");
    const std::wstring uninstaller =
        pinyin_paths::JoinPath(installDir, L"uninstaller.exe");
    if (!WriteUninstallEntry(installDir, uninstaller)) {
        return failInstall(L"无法写入卸载注册表项");
    }

    if (!install_state::Remove(install_state::DefaultPath(), &stateError)) {
        error = L"无法清除旧的安装状态";
        if (!stateError.empty()) error += L"\r\n" + stateError;
        return false;
    }

    rebootRequired = false;
    explorerRestartWarning = !restartManager.RestartApplications();
    sink(100, L"安装完成",
         explorerRestartWarning ? L"部分程序未能自动恢复" : L"安装成功");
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
            } else if (pendingRecord.state != install_state::State::Normal) {
                SetDlgItemTextW(dialog, IDC_HEADER_SUBTITLE,
                    L"检测到上次安装未完整结束");
                SetDlgItemTextW(dialog, IDC_WELCOME_TITLE,
                    L"重新安装并清理旧状态");
                SetDlgItemTextW(dialog, IDC_MODE_HINT,
                    L"本次安装会先显式卸载旧版本并清理安装状态，再重新安装；"
                    L"settings.json 和 user.dict 会自动保留。"
                    L"若 Windows 仍有待重启删除操作，请先重启。");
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
