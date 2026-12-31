#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <imm.h>
#include <string>
#include <vector>
#include <functional>
#include <algorithm>
#include <cstdint>
#include <map>

#include "installer_common.h"
#include "install_transaction.h"
#include "security_helpers.h"
#include "transaction_utils.h"
#include "../shared/file_operations.h"
#include "../shared/install_state.h"
#include "../shared/dictionary_manifest.h"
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
constexpr char kTrailerMagic[16] = { 'P','Y','I','M','E','_','S','E','T','U','P','_','V','1','!','!' };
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

    uint64_t ArchiveSize() const { return archiveSize_; }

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
        installer_tx::ProcessRunResult extract = installer_tx::RunHiddenAndWait(tarPath, arguments, destination,
            10 * 60 * 1000);
        DeleteFileW(zipPath.c_str());
        if (!extract.started || extract.timed_out || extract.exit_code != 0) {
            error = extract.timed_out ? L"解压安装文件超时" : L"解压安装文件失败";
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
            L"cn_dicts\\8105.dict.yaml", L"cn_dicts\\41448.dict.yaml",
            L"cn_dicts\\base.dict.yaml", L"cn_dicts\\ext.dict.yaml",
            L"cn_dicts\\others.dict.yaml", L"cn_dicts\\tencent.dict.yaml",
            L"en_dicts\\en.dict.yaml", L"en_dicts\\en_ext.dict.yaml",
            L"en_dicts\\cn_en.txt", L"en_dicts\\cn_en_abc.txt",
            L"en_dicts\\cn_en_double_pinyin.txt", L"en_dicts\\cn_en_flypy.txt",
            L"en_dicts\\cn_en_jiajia.txt", L"en_dicts\\cn_en_mspy.txt",
            L"en_dicts\\cn_en_sogou.txt", L"en_dicts\\cn_en_ziguang.txt",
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
    bool handedOff = false;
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

void CleanupStaging(const std::wstring& staging) {
    size_t ignored = 0;
    pinyin_file_ops::DeleteTreeImmediate(staging, &ignored);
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

bool CollectFilesRecursive(const std::wstring& directory,
                           std::vector<std::wstring>* files,
                           std::wstring& error) {
    if (files == nullptr) return false;
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(
        pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        error = L"无法枚举目录: " + directory;
        return false;
    }
    do {
        if (wcscmp(data.cFileName, L".") == 0 ||
            wcscmp(data.cFileName, L"..") == 0) {
            continue;
        }
        const std::wstring child = pinyin_paths::JoinPath(directory, data.cFileName);
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                FindClose(find);
                error = L"部署目录包含重解析点: " + child;
                return false;
            }
            if (!CollectFilesRecursive(child, files, error)) {
                FindClose(find);
                return false;
            }
        } else {
            files->push_back(child);
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return true;
}

bool CaptureDeployedFileHashes(install_state::Record* record,
                               const std::wstring& versionDir,
                               std::wstring& error) {
    if (record == nullptr || !DirectoryExists(versionDir)) return false;
    std::vector<std::wstring> files;
    if (!CollectFilesRecursive(versionDir, &files, error)) return false;
    record->expected_files.clear();
    record->expected_files.reserve(files.size());
    for (const std::wstring& file : files) {
        install_state::FileFingerprint fingerprint;
        if (!install_state::ComputeFileFingerprint(file, &fingerprint, &error)) {
            error = L"计算部署文件指纹失败: " + file + L"\r\n" + error;
            return false;
        }
        fingerprint.path = pinyin_paths::Utf8FromWide(file);
        record->expected_files.push_back(std::move(fingerprint));
    }
    return true;
}

bool CheckFreeSpace(const std::wstring& targetDirectory,
                    uint64_t requiredBytes,
                    std::wstring& error) {
    std::wstring volume = targetDirectory;
    if (volume.size() >= 3 && volume[1] == L':') {
        volume.resize(3);
    }
    ULARGE_INTEGER freeBytes = {};
    ULARGE_INTEGER totalBytes = {};
    ULARGE_INTEGER totalFree = {};
    if (!GetDiskFreeSpaceExW(volume.c_str(), &freeBytes, &totalBytes, &totalFree)) {
        error = L"无法检查目标磁盘可用空间: " + volume;
        return false;
    }
    if (freeBytes.QuadPart < requiredBytes) {
        error = L"目标磁盘可用空间不足，至少需要 " +
                std::to_wstring((requiredBytes + 1024 * 1024 - 1) / (1024 * 1024)) +
                L" MiB";
        return false;
    }
    return true;
}

bool PerformInstall(const std::wstring& requestedDirectory, HWND owner,
                    bool createStartMenu, bool createDesktop,
                    const ProgressSink& sink, std::wstring& error,
                    bool& rebootRequired, std::wstring& warning,
                    bool& explorerRestartWarning,
                    bool deferredMode = false,
                    bool* handedOffOut = nullptr) {
    (void)owner;
    (void)deferredMode;
    error.clear();
    warning.clear();
    rebootRequired = false;
    explorerRestartWarning = false;
    if (handedOffOut) *handedOffOut = false;

    std::wstring installRoot;
    if (!installer_security::NormalizeLocalPath(
            requestedDirectory, &installRoot, &error)) {
        return false;
    }
    if (!installer_security::RejectReparsePointsInPath(installRoot, &error)) {
        return false;
    }

    const pinyin_platform::PlatformInfo platform = pinyin_platform::CurrentPlatform();
    sink(3, L"正在检查安装环境...",
         std::wstring(L"目标架构: ") +
             pinyin_platform::ArchitectureDirectoryName(platform.native_architecture));

    PayloadReader payload;
    if (!payload.Open(SelfPath(), error) || !payload.HasRequiredFiles()) {
        if (error.empty()) error = L"安装包缺少必要文件";
        return false;
    }
    const uint64_t archiveBytes = payload.ArchiveSize();
    const uint64_t requiredSpace =
        (std::max<uint64_t>)(128ull * 1024ull * 1024ull, archiveBytes * 6ull);
    if (!CheckFreeSpace(installRoot, requiredSpace, error) ||
        !CheckFreeSpace(pinyin_paths::GetPinyinDataDirectoryW(), requiredSpace, error)) {
        return false;
    }

    // Recover an interrupted transaction before making any new changes.
    const std::wstring registeredRoot = InstalledLocation();
    if (!registeredRoot.empty() && DirectoryExists(registeredRoot)) {
        std::wstring recoveryDetail;
        const installer_tx::RecoveryResult recovered =
            installer_tx::RecoverInstallTransaction(registeredRoot, &recoveryDetail);
        if (recovered == installer_tx::RecoveryResult::PendingReboot) {
            rebootRequired = true;
            warning = L"上一次安装正在等待重启完成，请重启 Windows 后再次运行安装程序。";
            sink(100, L"等待重启完成...", warning);
            return true;
        }
        if (recovered == installer_tx::RecoveryResult::Failed) {
            error = L"恢复上一次安装失败: " + recoveryDetail;
            return false;
        }
        if (recovered == installer_tx::RecoveryResult::Recovered) {
            sink(8, L"已恢复上次安装事务", recoveryDetail);
        }
    }

    installer_tx::CleanupStaleAtInstallStart(installRoot);
    if (!registeredRoot.empty() &&
        _wcsicmp(installer_tx::NormalizeDir(registeredRoot).c_str(),
                  installRoot.c_str()) != 0) {
        installer_tx::CleanupStaleAtInstallStart(registeredRoot);
    }

    install_state::Record record;
    record.operation_id = pinyin_paths::Utf8FromWide(pinyin_file_ops::GuidHex());
    const std::wstring version = PINYINIME_VERSION;
    record.version = pinyin_paths::Utf8FromWide(version);
    const std::wstring buildId = installer_tx::NewBuildId();
    const std::wstring versionId = version + L"-" + buildId;
    if (!installer_tx::IsValidBuildId(versionId)) {
        error = L"无法生成有效的版本目录名";
        return false;
    }
    record.version_id = pinyin_paths::Utf8FromWide(versionId);
    record.install_root = pinyin_paths::Utf8FromWide(installRoot);
    const std::wstring versionDir = pinyin_paths::JoinPath(
        pinyin_paths::JoinPath(installRoot, L"versions"), versionId);
    const std::wstring dictDir =
        pinyin_paths::GetPinyinDictDirectoryForVersionW(versionId);
    record.install_dir = pinyin_paths::Utf8FromWide(versionDir);
    record.dict_dir = pinyin_paths::Utf8FromWide(dictDir);
    record.create_start_menu = createStartMenu;
    record.create_desktop = createDesktop;

    std::wstring currentSessionSid;
    DWORD currentSession = 0;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &currentSession) &&
        installer_user_context::SessionUserSid(
            currentSession, &currentSessionSid, nullptr, nullptr)) {
        record.user_sid = pinyin_paths::Utf8FromWide(currentSessionSid);
    } else {
        installer_user_context::CurrentUserSid(&currentSessionSid, nullptr);
        record.user_sid = pinyin_paths::Utf8FromWide(currentSessionSid);
    }

    if (!installer_tx::CapturePreviousInstallation(&record, &error)) return false;
    const bool hasPrevious = !record.previous_version_dir.empty();
    const std::wstring previousVersion =
        hasPrevious ? installer_tx::WidePath(record.previous_version) : std::wstring();
    record.operation = installer_tx::ClassifyInstallOperation(
        hasPrevious, previousVersion, version);

    if (record.operation == install_state::Operation::Downgrade) {
        int existingConfigVersion = 0;
        const int targetConfigVersion = PinyinSettings().configVersion;
        if (installer_tx::ReadSettingsConfigVersion(&existingConfigVersion) &&
            existingConfigVersion > targetConfigVersion) {
            error = L"当前 settings.json 来自更新的格式版本（" +
                std::to_wstring(existingConfigVersion) +
                L"），目标版本最高支持 " + std::to_wstring(targetConfigVersion) +
                L"，不能安全降级。";
            return false;
        }
#ifndef PINYINIME_UI_PREVIEW
        if (owner && IsWindow(owner)) {
            const int answer = MessageBoxW(
                owner,
                L"检测到正在安装较旧版本的极简拼音输入法。\r\n\r\n"
                L"用户设置和词库格式经检查兼容；将继续覆盖安装并保留用户数据。",
                L"确认降级安装", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
            if (answer != IDYES) {
                error = L"用户取消了降级安装";
                return false;
            }
        }
#endif
    }

    std::wstring normalizedRoot;
    if (!installer_security::PrepareInstallRoot(installRoot, &normalizedRoot, &error)) {
        return false;
    }
    installRoot = normalizedRoot;
    std::wstring maintenanceDir;
    if (!installer_security::PrepareMaintenanceDirectory(
            installRoot, &maintenanceDir, &error)) {
        return false;
    }
    const std::wstring versionsRoot = pinyin_paths::JoinPath(installRoot, L"versions");
    if (!installer_security::EnsureLocalDirectories(versionsRoot, &error) ||
        !installer_security::ApplyInstallAcl(versionsRoot, &error)) {
        return false;
    }

    const std::wstring statePath = installer_tx::StatePathFor(installRoot);
    record.state = install_state::State::Prepared;
    record.detail = "deploying new version";
    if (!installer_tx::SaveState(record, statePath, &error)) return false;

    const std::wstring staging = pinyin_paths::JoinPath(
        maintenanceDir, L"staging-" + pinyin_file_ops::GuidHex());
    if (!installer_security::EnsureLocalDirectories(staging, &error) ||
        !installer_security::ApplyMaintenanceAcl(staging, &error)) {
        CleanupStaging(staging);
        install_state::Remove(statePath, nullptr);
        return false;
    }

    auto failTransaction = [&](const std::wstring& detail) {
        CleanupStaging(staging);
        size_t failures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(versionDir, &failures)) {
            pinyin_file_ops::ScheduleTreeDeleteAtReboot(versionDir);
        }
        failures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(dictDir, &failures)) {
            pinyin_file_ops::ScheduleTreeDeleteAtReboot(dictDir);
        }
        const std::wstring backupDir = pinyin_paths::JoinPath(
            pinyin_paths::JoinPath(installRoot, L"maintenance\\backups"),
            installer_tx::WidePath(record.operation_id));
        pinyin_file_ops::DeleteTreeImmediate(backupDir, &failures);
        install_state::Remove(statePath, nullptr);
        error = detail;
        return false;
    };
    sink(8, L"正在解压安装包...", L"验证并读取自包含 payload");
    if (!payload.Extract(staging, error,
            [&](uint64_t done, uint64_t total, const std::wstring& path) {
                const int percent = 8 + static_cast<int>(
                    12 * done / (total ? total : 1));
                sink(percent, L"正在解压安装包...", FileName(path));
            })) {
        return failTransaction(error);
    }

    if (!installer_security::EnsureLocalDirectories(versionDir, &error) ||
        !installer_security::ApplyInstallAcl(versionDir, &error)) {
        return failTransaction(error);
    }
    sink(22, L"正在部署新版本目录...", versionDir);
    if (!DeployStagedPayload(staging, versionDir, platform, sink, error)) {
        return failTransaction(error);
    }
    if (!CaptureDeployedFileHashes(&record, versionDir, error)) {
        return failTransaction(error);
    }
    record.detail = "new version deployed";
    if (!installer_tx::SaveState(record, statePath, &error)) {
        return failTransaction(error);
    }

    if (!installer_security::EnsureLocalDirectories(dictDir, &error) ||
        !installer_security::ApplyInstallAcl(dictDir, &error)) {
        return failTransaction(error);
    }
    sink(64, L"正在编译词库...", dictDir);
    const std::wstring appExe = pinyin_paths::JoinPath(versionDir, L"PinyinIME.exe");
    const std::wstring compileArgs =
        L"--maintenance-compile-dict --install-dir " +
        pinyin_paths::QuoteCommandLineArgument(versionDir) +
        L" --dict-dir " + pinyin_paths::QuoteCommandLineArgument(dictDir) +
        L" --version-id " + pinyin_paths::QuoteCommandLineArgument(versionId);
    const installer_tx::ProcessRunResult compile = installer_tx::RunHiddenAndWait(
        appExe, compileArgs, versionDir, 11 * 60 * 1000);
    if (!compile.started || compile.timed_out || compile.exit_code != 0) {
        std::wstring message = compile.timed_out ? L"词库编译超时"
                                                 : L"词库编译失败";
        if (compile.started && !compile.timed_out) {
            message += L"（退出码 " + std::to_wstring(compile.exit_code) + L"）";
        }
        const std::wstring log = installer_tx::ReadFileTailUtf8(pinyin_paths::JoinPath(
            pinyin_paths::GetPinyinLogsDirectoryW(), L"maintenance.log"));
        if (!log.empty()) message += L"\r\n\r\n" + log;
        return failTransaction(message);
    }
    std::wstring generation;
    bool mixedOk = false;
    std::wstring manifestError;
    if (!pinyin_dict::VerifyManifestCore(
            dictDir, PinyinDictionaryVersionStamp(versionId.c_str()),
            &generation, &mixedOk, &manifestError)) {
        return failTransaction(L"词库编译结果校验失败: " + manifestError);
    }
    record.detail = "dictionary compiled";
    if (!installer_tx::SaveState(record, statePath, &error)) {
        return failTransaction(error);
    }

    sink(76, L"正在备份用户数据...", L"settings.json / user.dict");
    if (!installer_tx::BackupUserData(&record, &error)) {
        return failTransaction(error);
    }
    if (record.previous_flat_layout && !record.previous_version_dir.empty()) {
        installer_tx::MigrateLegacyFlatData(installer_tx::WidePath(record.previous_version_dir));
    }
    record.state = install_state::State::BackedUp;
    record.detail = "user data backed up";
    if (!installer_tx::SaveState(record, statePath, &error)) {
        return failTransaction(error);
    }

    sink(82, L"正在切换注册并自检...", L"版本目录已就绪，旧版本保持可回滚");
    const installer_tx::InstallSwitchResult switchResult =
        installer_tx::ExecutePreparedInstall(&record, statePath, &warning, &error);
    CleanupStaging(staging);
    if (switchResult == installer_tx::InstallSwitchResult::Failed) {
        return false;
    }
    if (switchResult == installer_tx::InstallSwitchResult::PendingReboot) {
        rebootRequired = true;
        sink(100, L"等待重启完成安装...", L"系统将在重启后自动收尾");
        return true;
    }
    rebootRequired = false;
    sink(100, L"安装完成", L"新版本已切换，旧版本将在空闲时清理");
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
    bool explorerRestartWarning = false;
    bool handedOff = false;
    std::wstring error;
    std::wstring warning;
    const bool success = PerformInstall(
        state->installDir, state->hwnd,
        state->createStartMenu, state->createDesktop,
        [state](int percent, const std::wstring& status,
                const std::wstring& logLine) {
            SetUiProgress(state, percent, status, logLine);
        },
        error, reboot, warning, explorerRestartWarning, false, &handedOff);

    EnterCriticalSection(&state->lock);
    state->running = false;
    state->success = success;
    state->handedOff = handedOff;
    state->rebootRequired = reboot;
    state->registrationWarning = !warning.empty();
    state->explorerRestartWarning = explorerRestartWarning;
    state->error = error;
    if (success) {
        if (reboot) {
            state->finishMessage =
                L"安装尚未完成，重启后自动完成。\r\n\r\n"
                L"新版本文件已经部署，Windows 将在下次启动时完成注册切换和旧版本清理；"
                L"无需立即重启，可以继续当前工作。";
        } else {
            state->finishMessage =
                L"极简拼音输入法已安装到新版本目录。\r\n\r\n"
                L"settings.json 和 user.dict 已保留，旧版本会在空闲时清理。";
        }
        if (!warning.empty()) {
            state->finishMessage += L"\r\n\r\n" + warning;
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

        install_state::Record pendingRecord;
        std::wstring stateError;
        const std::wstring statePath = install_state::StatePathForRoot(installed);
        if (install_state::Load(&pendingRecord, statePath, &stateError) &&
            pendingRecord.state != install_state::State::Normal) {
            SetDlgItemTextW(dialog, IDC_HEADER_SUBTITLE,
                L"检测到上次安装事务尚未完成");
            SetDlgItemTextW(dialog, IDC_WELCOME_TITLE,
                L"恢复并重新安装极简拼音输入法");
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
                L"安装尚未完成，重启后自动完成。\r\n\r\n"
                L"新版本文件已经部署，Windows 将在下次启动时完成注册切换和旧版本清理；"
                L"无需立即重启，可以继续当前工作。";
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
                if (!state->rebootRequired &&
                    installer_theme::GetCheckState(dialog, IDC_LAUNCH_SETTINGS)) {
                    LaunchSettings(InstalledVersionDirectory());
                }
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
        bool success = false, handedOff = false, reboot = false, warning = false;
        std::wstring error, finish;
        EnterCriticalSection(&state->lock);
        success = state->success;
        handedOff = state->handedOff;
        reboot = state->rebootRequired;
        warning = state->registrationWarning || state->explorerRestartWarning;
        error = state->error;
        finish = state->finishMessage;
        LeaveCriticalSection(&state->lock);
        if (success && handedOff) {
            EndDialog(dialog, 1);
            return TRUE;
        }
        if (success) {
            g_page = Page::Finish;
            ShowProgress(dialog, false);
            ShowFinish(dialog, true);
            SetDlgItemTextW(dialog, IDC_FINISH_TITLE,
                            reboot ? L"安装尚未完成，重启后自动完成" : L"安装完成");
            SetDlgItemTextW(dialog, IDC_FINISH_MESSAGE, finish.c_str());
            installer_theme::SetCheckState(dialog, IDC_LAUNCH_SETTINGS, !(reboot || warning));
            EnableWindow(GetDlgItem(dialog, IDC_LAUNCH_SETTINGS), reboot || warning ? FALSE : TRUE);
            SetDlgItemTextW(dialog, IDC_PRIMARY_BUTTON, L"完成");
            SetDlgItemTextW(dialog, IDC_CANCEL_BUTTON, L"取消");
            ShowWindow(GetDlgItem(dialog, IDC_CANCEL_BUTTON), SW_HIDE);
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
    if (commandLine == nullptr || argument == nullptr || *argument == L'\0') return false;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(commandLine, &argc);
    if (argv == nullptr) return false;
    bool found = false;
    for (int i = 0; i < argc; ++i) {
        if (_wcsicmp(argv[i], argument) == 0) {
            found = true;
            break;
        }
    }
    LocalFree(argv);
    return found;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR commandLine, int) {
    // The setup process itself must never load the IME it is replacing.
    ImmDisableIME(static_cast<DWORD>(-1));
    ImmDisableTextFrameService(static_cast<DWORD>(-1));

    if (HasArgument(commandLine, L"--verify-payload")) {
        PayloadReader payload;
        std::wstring error;
        return payload.Open(SelfPath(), error) && payload.HasRequiredFiles() ? 0 : 1;
    }

#ifndef PINYINIME_UI_PREVIEW
    if (!IsUserAdmin()) {
        RelaunchElevated(instance, commandLine ? commandLine : L"");
        return 0;
    }
#endif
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
