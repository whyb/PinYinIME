#pragma once
// shared/file_operations.h - transactional file replacement/deletion primitives.
//
// Installer, uninstaller and PinyinIME maintenance commands all operate on
// files that may be loaded by long-lived processes. Stable paths other than a
// final same-volume replacement are never scheduled directly for deletion:
// they are first renamed to a unique sibling, and only the unique path is
// passed to MOVEFILE_DELAY_UNTIL_REBOOT.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <string>
#include <vector>

namespace pinyin_file_ops {

enum class ReplaceOutcome {
    Replaced,
    FallbackRequired,
    Failed,
};

struct ReplaceResult {
    ReplaceOutcome outcome = ReplaceOutcome::Failed;
    std::wstring backup_path;
    DWORD error = 0;
};

enum class RemoveOutcome {
    Removed,
    Deferred,
    Failed,
};

struct RemoveResult {
    RemoveOutcome outcome = RemoveOutcome::Failed;
    std::wstring deferred_path;
    DWORD error = 0;
};

inline std::wstring FormatWin32Error(DWORD code) {
    if (code == 0) return {};
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring result;
    if (length > 0 && buffer != nullptr) {
        result.assign(buffer, length);
        while (!result.empty() &&
               (result.back() == L'\r' || result.back() == L'\n' ||
                result.back() == L' ' || result.back() == L'\t')) {
            result.pop_back();
        }
    } else {
        result = L"Win32 error " + std::to_wstring(code);
    }
    if (buffer != nullptr) LocalFree(buffer);
    return result;
}

inline bool IsSharingOrAccessFailure(DWORD error) {
    return error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION ||
           error == ERROR_LOCK_VIOLATION || error == ERROR_USER_MAPPED_FILE;
}

inline std::wstring GuidHex() {
    GUID guid = {};
    if (FAILED(CoCreateGuid(&guid))) {
        LARGE_INTEGER counter = {};
        QueryPerformanceCounter(&counter);
        guid.Data1 = GetCurrentProcessId();
        guid.Data2 = static_cast<WORD>(counter.LowPart);
        guid.Data3 = static_cast<WORD>(counter.HighPart);
        for (size_t i = 0; i < 8; ++i) {
            guid.Data4[i] = static_cast<BYTE>(counter.QuadPart >> ((i % 8) * 8));
        }
    }
    wchar_t text[33] = {};
    swprintf_s(text, L"%08lx%04x%04x%02x%02x%02x%02x%02x%02x%02x%02x",
               static_cast<unsigned long>(guid.Data1),
               static_cast<unsigned int>(guid.Data2),
               static_cast<unsigned int>(guid.Data3),
               static_cast<unsigned int>(guid.Data4[0]),
               static_cast<unsigned int>(guid.Data4[1]),
               static_cast<unsigned int>(guid.Data4[2]),
               static_cast<unsigned int>(guid.Data4[3]),
               static_cast<unsigned int>(guid.Data4[4]),
               static_cast<unsigned int>(guid.Data4[5]),
               static_cast<unsigned int>(guid.Data4[6]),
               static_cast<unsigned int>(guid.Data4[7]));
    return text;
}

inline std::wstring UniqueSiblingPath(const std::wstring& path,
                                      const wchar_t* suffix) {
    const std::wstring tag = suffix != nullptr ? suffix : L"old";
    for (int attempt = 0; attempt < 32; ++attempt) {
        std::wstring candidate = path + L"." + tag + L"-" + GuidHex();
        if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) {
            return candidate;
        }
    }
    return {};
}

inline bool FlushFileToDisk(const std::wstring& path) {
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const BOOL flushed = FlushFileBuffers(file);
    const DWORD error = flushed ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (!flushed) SetLastError(error);
    return flushed != FALSE;
}

inline bool CopyFileDurable(const std::wstring& source,
                            const std::wstring& target,
                            DWORD* error = nullptr) {
    if (error != nullptr) *error = 0;
    if (!CopyFileW(source.c_str(), target.c_str(), TRUE)) {
        if (error != nullptr) *error = GetLastError();
        return false;
    }
    if (!FlushFileToDisk(target)) {
        const DWORD flushError = GetLastError();
        DeleteFileW(target.c_str());
        if (error != nullptr) *error = flushError;
        return false;
    }
    return true;
}

inline DWORD FileAttributesNoThrow(const std::wstring& path) {
    return GetFileAttributesW(path.c_str());
}

inline bool IsExistingFile(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool IsExistingDirectory(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool IsReparsePoint(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

// Rename the existing destination first, then copy the new file into place.
// A rename failure that looks like a sharing/access lock is reported as
// FallbackRequired so the transaction can schedule a reboot rename without
// ever touching the stable destination path in PendingFileRenameOperations.
inline ReplaceResult ReplaceFileInUse(const std::wstring& source,
                                      const std::wstring& destination,
                                      const std::wstring& preferred_backup = {}) {
    ReplaceResult result;
    if (source.empty() || destination.empty()) {
        result.error = ERROR_INVALID_PARAMETER;
        return result;
    }
    if (!IsExistingFile(source)) {
        result.error = GetLastError();
        if (result.error == ERROR_SUCCESS) result.error = ERROR_FILE_NOT_FOUND;
        return result;
    }

    const DWORD destinationAttributes = FileAttributesNoThrow(destination);
    if (destinationAttributes == INVALID_FILE_ATTRIBUTES) {
        DWORD copyError = 0;
        if (CopyFileDurable(source, destination, &copyError)) {
            result.outcome = ReplaceOutcome::Replaced;
            return result;
        }
        result.error = copyError;
        return result;
    }
    if (destinationAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        result.error = ERROR_DIRECTORY;
        return result;
    }

    const std::wstring backup = preferred_backup.empty()
        ? UniqueSiblingPath(destination, L"old") : preferred_backup;
    if (backup.empty()) {
        result.error = ERROR_FILE_EXISTS;
        return result;
    }
    if (!MoveFileExW(destination.c_str(), backup.c_str(), 0)) {
        result.error = GetLastError();
        result.outcome = IsSharingOrAccessFailure(result.error)
            ? ReplaceOutcome::FallbackRequired
            : ReplaceOutcome::Failed;
        return result;
    }

    DWORD copyError = 0;
    if (CopyFileDurable(source, destination, &copyError)) {
        result.outcome = ReplaceOutcome::Replaced;
        result.backup_path = backup;
        return result;
    }

    SetLastError(0);
    const BOOL restored = MoveFileExW(backup.c_str(), destination.c_str(), 0);
    const DWORD restoreError = restored ? ERROR_SUCCESS : GetLastError();
    if (!restored) {
        result.backup_path = backup;
    }
    result.error = copyError != 0 ? copyError : restoreError;
    result.outcome = ReplaceOutcome::Failed;
    return result;
}

inline void ScheduleDeletePathAtReboot(const std::wstring& path,
                                       bool directory,
                                       size_t* scheduled,
                                       DWORD* first_error) {
    if (path.empty()) return;
    SetLastError(0);
    if (MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
        if (scheduled != nullptr) ++*scheduled;
        return;
    }
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return;
    if (first_error != nullptr && *first_error == 0) *first_error = error;
    // Directory entries can legitimately reject MOVEFILE_DELAY_UNTIL_REBOOT
    // on older systems; the child files have already been scheduled.
    (void)directory;
}

inline void CollectDirectoryFilesAndDirsPostOrder(
        const std::wstring& directory,
        std::vector<std::wstring>* files,
        std::vector<std::wstring>* directories) {
    if (files == nullptr || directories == nullptr) return;
    const std::wstring pattern = directory + L"\\*";
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(data.cFileName, L".") == 0 ||
            wcscmp(data.cFileName, L"..") == 0) {
            continue;
        }
        const std::wstring child = directory + L"\\" + data.cFileName;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                // Never traverse a reparse point while deleting a tree.
                continue;
            }
            CollectDirectoryFilesAndDirsPostOrder(child, files, directories);
        } else {
            files->push_back(child);
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
    directories->push_back(directory);
}

inline size_t ScheduleTreeDeleteAtReboot(const std::wstring& directory,
                                         DWORD* first_error = nullptr) {
    if (first_error != nullptr) *first_error = 0;
    if (!IsExistingDirectory(directory)) return 0;
    std::vector<std::wstring> files;
    std::vector<std::wstring> directories;
    CollectDirectoryFilesAndDirsPostOrder(directory, &files, &directories);
    size_t scheduled = 0;
    DWORD localError = 0;
    for (const std::wstring& path : files) {
        ScheduleDeletePathAtReboot(path, false, &scheduled, &localError);
    }
    for (const std::wstring& path : directories) {
        ScheduleDeletePathAtReboot(path, true, &scheduled, &localError);
    }
    if (first_error != nullptr) *first_error = localError;
    return scheduled;
}

inline bool DeleteTreeImmediate(const std::wstring& directory,
                                size_t* failures = nullptr) {
    if (failures != nullptr) *failures = 0;
    if (directory.empty() || !IsExistingDirectory(directory)) return true;
    if (IsReparsePoint(directory)) {
        if (failures != nullptr) ++*failures;
        return false;
    }
    std::vector<std::wstring> files;
    std::vector<std::wstring> directories;
    CollectDirectoryFilesAndDirsPostOrder(directory, &files, &directories);
    bool ok = true;
    for (const std::wstring& file : files) {
        SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!DeleteFileW(file.c_str())) {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                ok = false;
                if (failures != nullptr) ++*failures;
            }
        }
    }
    for (const std::wstring& dir : directories) {
        SetFileAttributesW(dir.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!RemoveDirectoryW(dir.c_str())) {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                ok = false;
                if (failures != nullptr) ++*failures;
            }
        }
    }
    return ok;
}

inline RemoveResult RemoveOrDefer(const std::wstring& path,
                                  bool allow_reboot_defer = true) {
    RemoveResult result;
    if (path.empty()) {
        result.error = ERROR_INVALID_PARAMETER;
        return result;
    }
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            result.outcome = RemoveOutcome::Removed;
            return result;
        }
        result.error = error;
        return result;
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        if (!allow_reboot_defer) {
            const bool ok = DeleteTreeImmediate(path);
            result.outcome = ok ? RemoveOutcome::Removed : RemoveOutcome::Failed;
            result.error = ok ? 0 : GetLastError();
            return result;
        }
        const std::wstring pattern = path + L"\\*";
        WIN32_FIND_DATAW data = {};
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        bool empty = find == INVALID_HANDLE_VALUE;
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(data.cFileName, L".") != 0 &&
                    wcscmp(data.cFileName, L"..") != 0) {
                    empty = false;
                    break;
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
        if (empty && RemoveDirectoryW(path.c_str())) {
            result.outcome = RemoveOutcome::Removed;
            return result;
        }
        DWORD scheduleError = 0;
        const size_t scheduled = ScheduleTreeDeleteAtReboot(path, &scheduleError);
        if (scheduled > 0 && scheduleError == 0) {
            result.outcome = RemoveOutcome::Deferred;
            result.deferred_path = path;
            return result;
        }
        result.error = scheduleError != 0 ? scheduleError : GetLastError();
        return result;
    }

    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(path.c_str())) {
        result.outcome = RemoveOutcome::Removed;
        return result;
    }
    DWORD deleteError = GetLastError();
    if (deleteError == ERROR_FILE_NOT_FOUND || deleteError == ERROR_PATH_NOT_FOUND) {
        result.outcome = RemoveOutcome::Removed;
        return result;
    }
    if (!allow_reboot_defer) {
        result.error = deleteError;
        return result;
    }

    const std::wstring unique = UniqueSiblingPath(path, L"old");
    if (unique.empty()) {
        result.error = ERROR_FILE_EXISTS;
        return result;
    }
    if (!MoveFileExW(path.c_str(), unique.c_str(), 0)) {
        result.error = GetLastError();
        return result;
    }
    if (!MoveFileExW(unique.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
        const DWORD scheduleError = GetLastError();
        if (!MoveFileExW(unique.c_str(), path.c_str(), 0)) {
            result.deferred_path = unique;
        }
        result.error = scheduleError;
        return result;
    }
    result.outcome = RemoveOutcome::Deferred;
    result.deferred_path = unique;
    return result;
}

inline bool GetVolumePathForFile(const std::wstring& path, std::wstring* root) {
    if (root == nullptr) return false;
    wchar_t buffer[MAX_PATH] = {};
    if (!GetVolumePathNameW(path.c_str(), buffer, MAX_PATH)) return false;
    *root = buffer;
    return true;
}

inline bool SameVolume(const std::wstring& left, const std::wstring& right) {
    std::wstring leftRoot;
    std::wstring rightRoot;
    if (!GetVolumePathForFile(left, &leftRoot) ||
        !GetVolumePathForFile(right, &rightRoot)) {
        return false;
    }
    return _wcsicmp(leftRoot.c_str(), rightRoot.c_str()) == 0;
}

inline bool ScheduleRenameReplaceAtReboot(const std::wstring& staged_path,
                                          const std::wstring& target_path,
                                          std::wstring* error = nullptr) {
    if (error != nullptr) error->clear();
    if (!IsExistingFile(staged_path)) {
        if (error != nullptr) *error = L"待替换的暂存文件不存在";
        return false;
    }
    if (!SameVolume(staged_path, target_path)) {
        if (error != nullptr) *error = L"重启替换的暂存文件必须与目标位于同一卷";
        return false;
    }
    if (!MoveFileExW(staged_path.c_str(), target_path.c_str(),
                     MOVEFILE_DELAY_UNTIL_REBOOT | MOVEFILE_REPLACE_EXISTING)) {
        const DWORD code = GetLastError();
        if (error != nullptr) {
            *error = L"注册重启替换失败: " + FormatWin32Error(code);
        }
        return false;
    }
    return true;
}

inline bool StageFileForRebootReplace(const std::wstring& source_path,
                                      const std::wstring& target_path,
                                      std::wstring* staged_path,
                                      std::wstring* error = nullptr) {
    if (staged_path != nullptr) staged_path->clear();
    if (error != nullptr) error->clear();
    if (!IsExistingFile(source_path)) {
        if (error != nullptr) *error = L"替换源文件不存在";
        return false;
    }
    if (!SameVolume(source_path, target_path)) {
        std::wstring root;
        if (!GetVolumePathForFile(target_path, &root)) {
            if (error != nullptr) *error = L"无法确定目标卷";
            return false;
        }
        const std::wstring targetDir = target_path.substr(0, target_path.find_last_of(L"\\/"));
        if (targetDir.empty()) {
            if (error != nullptr) *error = L"目标目录无效";
            return false;
        }
        const std::wstring staged = UniqueSiblingPath(target_path, L"new");
        DWORD copyError = 0;
        if (!CopyFileDurable(source_path, staged, &copyError)) {
            if (error != nullptr) {
                *error = L"复制重启暂存文件失败: " + FormatWin32Error(copyError);
            }
            return false;
        }
        if (staged_path != nullptr) *staged_path = staged;
        return true;
    }
    const std::wstring staged = UniqueSiblingPath(target_path, L"new");
    DWORD copyError = 0;
    if (!CopyFileDurable(source_path, staged, &copyError)) {
        if (error != nullptr) {
            *error = L"复制重启暂存文件失败: " + FormatWin32Error(copyError);
        }
        return false;
    }
    if (staged_path != nullptr) *staged_path = staged;
    return true;
}

}  // namespace pinyin_file_ops

