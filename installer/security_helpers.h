#pragma once
// installer/security_helpers.h - path validation, secure ACLs and global
// installer mutex helpers shared by installer/uninstaller/maintenance.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include <aclapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <string>
#include <vector>

#include "../shared/runtime_paths.h"
#include "../shared/unique_handle.h"

namespace installer_security {

inline std::wstring FormatWin32(DWORD error) {
    if (error == 0) return {};
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring result;
    if (length > 0 && buffer != nullptr) {
        result.assign(buffer, length);
        while (!result.empty() &&
               (result.back() == L'\r' || result.back() == L'\n' ||
                result.back() == L' ' || result.back() == L'\t')) {
            result.pop_back();
        }
    } else {
        result = L"Win32 error " + std::to_wstring(error);
    }
    if (buffer != nullptr) LocalFree(buffer);
    return result;
}

inline std::wstring TrimDirectorySeparators(std::wstring path) {
    while (path.size() > 3 &&
           (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    return path;
}

inline bool IsDriveRoot(const std::wstring& path) {
    return path.size() == 3 && path[1] == L':' &&
           (path[2] == L'\\' || path[2] == L'/');
}

inline bool IsUncOrDevicePath(const std::wstring& path) {
    return path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\';
}

inline bool NormalizeLocalPath(const std::wstring& input,
                               std::wstring* normalized,
                               std::wstring* error = nullptr,
                               bool allow_root = false) {
    if (normalized == nullptr) return false;
    normalized->clear();
    if (error != nullptr) error->clear();
    if (input.empty() || input.size() > 32767) {
        if (error != nullptr) *error = L"安装路径为空或过长";
        return false;
    }
    if (IsUncOrDevicePath(input)) {
        if (error != nullptr) *error = L"不支持 UNC、网络路径或设备路径";
        return false;
    }
    std::vector<wchar_t> buffer(input.size() + MAX_PATH);
    const DWORD length = GetFullPathNameW(
        input.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
    if (length == 0 || length >= buffer.size()) {
        if (error != nullptr) *error = L"无法规范化安装路径";
        return false;
    }
    std::wstring result(buffer.data(), length);
    result = TrimDirectorySeparators(result);
    if (!allow_root && IsDriveRoot(result)) {
        if (error != nullptr) *error = L"不能直接使用磁盘根目录";
        return false;
    }
    if (result.size() < 3 ||
        !((result[0] >= L'A' && result[0] <= L'Z') ||
          (result[0] >= L'a' && result[0] <= L'z')) ||
        result[1] != L':' ||
        (result[2] != L'\\' && result[2] != L'/')) {
        if (error != nullptr) *error = L"仅支持本地绝对路径";
        return false;
    }
    *normalized = result;
    return true;
}

// Reject reparse points in every existing component from the drive root to the
// requested path. This blocks junction/symlink redirection of SYSTEM writes.
inline bool RejectReparsePointsInPath(const std::wstring& fullPath,
                                      std::wstring* error = nullptr) {
    if (error != nullptr) error->clear();
    if (fullPath.size() < 3) return true;
    const size_t start = 3;
    size_t position = start;
    while (position <= fullPath.size()) {
        size_t slash = fullPath.find_first_of(L"\\/", position);
        if (slash == std::wstring::npos) slash = fullPath.size();
        const std::wstring component = fullPath.substr(0, slash);
        const DWORD attributes = GetFileAttributesW(component.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            if (error != nullptr) *error = L"路径包含重解析点: " + component;
            return false;
        }
        if (slash == fullPath.size()) break;
        position = slash + 1;
    }
    return true;
}

inline bool EnsureLocalDirectories(const std::wstring& fullPath,
                                   std::wstring* error = nullptr) {
    if (!RejectReparsePointsInPath(fullPath, error)) return false;
    if (pinyin_paths::EnsureDirectoryW(fullPath)) return true;
    if (error != nullptr) {
        *error = L"无法创建目录: " + fullPath + L"\r\n" +
                 FormatWin32(GetLastError());
    }
    return false;
}

inline bool ApplySddlToPath(const std::wstring& path,
                            const wchar_t* sddl,
                            std::wstring* error = nullptr) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl, SDDL_REVISION_1, &descriptor, nullptr)) {
        if (error != nullptr) {
            *error = L"无法构造安全描述符: " + FormatWin32(GetLastError());
        }
        return false;
    }
    const BOOL ok = SetFileSecurityW(
        path.c_str(), DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        descriptor);
    const DWORD code = ok ? ERROR_SUCCESS : GetLastError();
    LocalFree(descriptor);
    if (!ok && error != nullptr) {
        *error = L"无法设置目录 ACL: " + path + L"\r\n" + FormatWin32(code);
    }
    return ok != FALSE;
}

// InstallRoot and version directories: only Administrators/SYSTEM may write;
// Authenticated Users and AppContainer hosts get read/execute access.
inline bool ApplyInstallAcl(const std::wstring& path,
                            std::wstring* error = nullptr) {
    static constexpr wchar_t kSddl[] =
        L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
        L"(A;OICI;0x1200a9;;;AU)(A;OICI;0x1200a9;;;AC)";
    return ApplySddlToPath(path, kSddl, error);
}

// maintenance\ and its state file: only Administrators/SYSTEM may read/write.
inline bool ApplyMaintenanceAcl(const std::wstring& path,
                                std::wstring* error = nullptr) {
    static constexpr wchar_t kSddl[] =
        L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
    return ApplySddlToPath(path, kSddl, error);
}

inline bool ApplyMaintenanceFileAcl(const std::wstring& path,
                                    std::wstring* error = nullptr) {
    static constexpr wchar_t kSddl[] =
        L"D:P(A;;FA;;;SY)(A;;FA;;;BA)";
    return ApplySddlToPath(path, kSddl, error);
}

inline bool PrepareInstallRoot(const std::wstring& requestedRoot,
                               std::wstring* normalizedRoot,
                               std::wstring* error = nullptr) {
    if (!NormalizeLocalPath(requestedRoot, normalizedRoot, error)) return false;
    if (!EnsureLocalDirectories(*normalizedRoot, error)) return false;
    if (!ApplyInstallAcl(*normalizedRoot, error)) return false;
    return true;
}

inline bool PrepareMaintenanceDirectory(const std::wstring& installRoot,
                                        std::wstring* path,
                                        std::wstring* error = nullptr) {
    const std::wstring maintenance =
        pinyin_paths::JoinPath(installRoot, L"maintenance");
    if (!EnsureLocalDirectories(maintenance, error)) return false;
    if (!ApplyMaintenanceAcl(maintenance, error)) return false;
    if (path != nullptr) *path = maintenance;
    return true;
}

// Global mutex prevents concurrent install/uninstall transactions. The mutex
// itself is namespaced by product name, not by version.
class InstallerMutex {
public:
    bool Acquire(std::wstring* error = nullptr) {
        handle_.reset(CreateMutexW(nullptr, FALSE,
                                   L"Global\\PinyinIME_InstallerMutex"));
        if (!handle_.valid()) {
            handle_.reset(CreateMutexW(nullptr, FALSE,
                                       L"Local\\PinyinIME_InstallerMutex"));
        }
        if (!handle_.valid()) {
            if (error != nullptr) {
                *error = L"无法创建安装互斥量: " + FormatWin32(GetLastError());
            }
            return false;
        }
        const DWORD wait = WaitForSingleObject(handle_.get(), 0);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
            acquired_ = true;
            return true;
        }
        if (error != nullptr) {
            *error = wait == WAIT_TIMEOUT
                ? L"另一个安装或卸载程序正在运行"
                : L"等待安装互斥量失败: " + FormatWin32(GetLastError());
        }
        return false;
    }

    ~InstallerMutex() {
        if (acquired_ && handle_.valid()) ReleaseMutex(handle_.get());
    }

private:
    unique_handle handle_;
    bool acquired_ = false;
};

}  // namespace installer_security
