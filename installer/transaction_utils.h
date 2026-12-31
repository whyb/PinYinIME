#pragma once
// installer/transaction_utils.h - lightweight utilities for transaction code.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "../shared/runtime_paths.h"

namespace installer_tx {

inline std::wstring Lower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(towlower(ch)); });
    return value;
}

inline std::wstring NormalizeDir(std::wstring path) {
    while (path.size() > 3 &&
           (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    return path;
}

inline std::wstring FileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

inline std::wstring ParentDir(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

inline bool FileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool DirExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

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

inline bool PathWithinDirectory(const std::wstring& path,
                                const std::wstring& directory) {
    if (path.empty() || directory.empty()) return false;
    const std::wstring normalizedPath = Lower(NormalizeDir(path));
    const std::wstring normalizedDir = Lower(NormalizeDir(directory));
    if (normalizedPath.size() < normalizedDir.size()) return false;
    if (normalizedPath.compare(0, normalizedDir.size(), normalizedDir) != 0) {
        return false;
    }
    return normalizedPath.size() == normalizedDir.size() ||
           normalizedPath[normalizedDir.size()] == L'\\' ||
           normalizedPath[normalizedDir.size()] == L'/';
}

inline std::wstring ReadRegistryString(HKEY root,
                                       const wchar_t* subkey,
                                       const wchar_t* valueName,
                                       REGSAM viewFlags = KEY_WOW64_64KEY) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_QUERY_VALUE | viewFlags, &key) !=
        ERROR_SUCCESS) {
        return {};
    }
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, valueName, nullptr, &type, nullptr, &bytes) !=
            ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ) ||
        bytes < sizeof(wchar_t) || bytes > 32768 * sizeof(wchar_t)) {
        RegCloseKey(key);
        return {};
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD actual = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    if (RegQueryValueExW(key, valueName, nullptr, &type,
                         reinterpret_cast<BYTE*>(buffer.data()), &actual) !=
        ERROR_SUCCESS) {
        RegCloseKey(key);
        return {};
    }
    RegCloseKey(key);
    buffer.back() = L'\0';
    return std::wstring(buffer.data());
}

inline std::wstring NormalizePendingPath(std::wstring path) {
    if (path.size() >= 2 && path[0] == L'*') {
        size_t digits = 1;
        while (digits < path.size() && path[digits] >= L'0' && path[digits] <= L'9') {
            ++digits;
        }
        if (digits > 1) path.erase(0, digits);
    }
    if (path.rfind(L"\\??\\", 0) == 0 ||
        path.rfind(L"\\\\?\\", 0) == 0) {
        path.erase(0, 4);
    }
    return NormalizeDir(path);
}

inline std::vector<std::wstring> ParsePendingFileRenameOperations(
        const wchar_t* buffer, size_t chars) {
    std::vector<std::wstring> entries;
    if (buffer == nullptr || chars == 0) return entries;
    size_t offset = 0;
    while (offset < chars) {
        size_t length = 0;
        while (offset + length < chars && buffer[offset + length] != L'\0') {
            ++length;
        }
        if (length == 0) {
            bool more = false;
            for (size_t i = offset + 1; i < chars; ++i) {
                if (buffer[i] != L'\0') {
                    more = true;
                    break;
                }
            }
            if (!more) break;
            entries.emplace_back();
            ++offset;
            continue;
        }
        entries.emplace_back(buffer + offset, length);
        offset += length + 1;
    }
    if (entries.size() % 2 != 0) entries.emplace_back();
    return entries;
}

// Exact path match only. Installer preflight uses this for stable paths that
// will be written in the current operation; unique old-version paths do not
// block a new installation.
inline bool HasPendingRenameForPath(const std::wstring& targetPath) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Session Manager",
                      0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD bytes = 0;
    LONG query = RegQueryValueExW(
        key, L"PendingFileRenameOperations", nullptr, &type, nullptr, &bytes);
    if (query != ERROR_SUCCESS ||
        (type != REG_MULTI_SZ && type != REG_SZ) ||
        bytes < sizeof(wchar_t)) {
        RegCloseKey(key);
        return false;
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2, L'\0');
    DWORD actual = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    query = RegQueryValueExW(
        key, L"PendingFileRenameOperations", nullptr, &type,
        reinterpret_cast<BYTE*>(buffer.data()), &actual);
    RegCloseKey(key);
    if (query != ERROR_SUCCESS) return false;
    const auto entries = ParsePendingFileRenameOperations(
        buffer.data(), std::min<size_t>(buffer.size(), actual / sizeof(wchar_t)));
    const std::wstring wanted = Lower(NormalizeDir(targetPath));
    for (size_t i = 0; i + 1 < entries.size(); i += 2) {
        if (!entries[i].empty() &&
            Lower(NormalizePendingPath(entries[i])) == wanted) {
            return true;
        }
        if (!entries[i + 1].empty() &&
            Lower(NormalizePendingPath(entries[i + 1])) == wanted) {
            return true;
        }
    }
    return false;
}

inline bool RemoveScheduledRenameBySource(const std::wstring& sourcePath) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Session Manager",
                      0, KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY,
                      &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD bytes = 0;
    LONG query = RegQueryValueExW(
        key, L"PendingFileRenameOperations", nullptr, &type, nullptr, &bytes);
    if (query != ERROR_SUCCESS ||
        (type != REG_MULTI_SZ && type != REG_SZ) || bytes < sizeof(wchar_t)) {
        RegCloseKey(key);
        return query == ERROR_FILE_NOT_FOUND || query == ERROR_PATH_NOT_FOUND;
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2, L'\0');
    DWORD actual = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    query = RegQueryValueExW(
        key, L"PendingFileRenameOperations", nullptr, &type,
        reinterpret_cast<BYTE*>(buffer.data()), &actual);
    if (query != ERROR_SUCCESS) {
        RegCloseKey(key);
        return false;
    }
    const size_t chars = std::min<size_t>(
        buffer.size(), actual / sizeof(wchar_t));
    const auto entries = ParsePendingFileRenameOperations(buffer.data(), chars);
    const std::wstring wanted = Lower(NormalizeDir(sourcePath));
    std::vector<std::wstring> kept;
    bool removed = false;
    for (size_t i = 0; i + 1 < entries.size(); i += 2) {
        if (!entries[i].empty() &&
            Lower(NormalizePendingPath(entries[i])) == wanted) {
            removed = true;
            continue;
        }
        kept.push_back(entries[i]);
        kept.push_back(entries[i + 1]);
    }
    if (!removed) {
        RegCloseKey(key);
        return true;
    }
    if (kept.empty()) {
        const LONG del = RegDeleteValueW(key, L"PendingFileRenameOperations");
        RegCloseKey(key);
        return del == ERROR_SUCCESS || del == ERROR_FILE_NOT_FOUND;
    }
    std::vector<wchar_t> out;
    for (const std::wstring& entry : kept) {
        out.insert(out.end(), entry.begin(), entry.end());
        out.push_back(L'\0');
    }
    out.push_back(L'\0');
    const DWORD outBytes = static_cast<DWORD>(out.size() * sizeof(wchar_t));
    const LONG set = RegSetValueExW(
        key, L"PendingFileRenameOperations", 0, REG_MULTI_SZ,
        reinterpret_cast<const BYTE*>(out.data()), outBytes);
    RegCloseKey(key);
    return set == ERROR_SUCCESS;
}
struct ProcessRunResult {
    bool started = false;
    bool timed_out = false;
    DWORD exit_code = 1;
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
    STARTUPINFOW startup = { sizeof(startup) };
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process = {};
    result.started = CreateProcessW(
        nullptr, buffer.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
        nullptr, workingDirectory.empty() ? nullptr : workingDirectory.c_str(),
        &startup, &process) != FALSE;
    if (!result.started) return result;
    CloseHandle(process.hThread);
    const DWORD wait = WaitForSingleObject(process.hProcess, timeoutMs);
    if (wait == WAIT_TIMEOUT) {
        result.timed_out = true;
        TerminateProcess(process.hProcess, 124);
        WaitForSingleObject(process.hProcess, 5000);
    }
    GetExitCodeProcess(process.hProcess, &result.exit_code);
    CloseHandle(process.hProcess);
    return result;
}

inline std::wstring ReadFileTailUtf8(const std::wstring& path,
                                     size_t maxBytes = 8192) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0) {
        CloseHandle(file);
        return {};
    }
    const uint64_t bytes = std::min<uint64_t>(
        static_cast<uint64_t>(size.QuadPart), maxBytes);
    LARGE_INTEGER start = {};
    start.QuadPart = size.QuadPart - static_cast<LONGLONG>(bytes);
    if (!SetFilePointerEx(file, start, nullptr, FILE_BEGIN)) {
        CloseHandle(file);
        return {};
    }
    std::string utf8(static_cast<size_t>(bytes), '\0');
    DWORD read = 0;
    const BOOL ok = ReadFile(file, utf8.data(), static_cast<DWORD>(utf8.size()),
                             &read, nullptr);
    CloseHandle(file);
    if (!ok) return {};
    utf8.resize(read);
    const int length = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                        wide.data(), length);
    return wide;
}

enum class DirectoryUse {
    Unused,
    InUse,
    Unknown,
};

inline DirectoryUse QueryDirectoryUse(const std::wstring& directory) {
    if (directory.empty() || !DirExists(directory)) return DirectoryUse::Unused;
    bool uncertain = false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return DirectoryUse::Unknown;
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID <= 4 || entry.th32ProcessID == GetCurrentProcessId()) {
                continue;
            }
            wchar_t image[MAX_PATH] = {};
            DWORD imageLength = MAX_PATH;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                         entry.th32ProcessID);
            if (process != nullptr) {
                if (QueryFullProcessImageNameW(process, 0, image, &imageLength) &&
                    PathWithinDirectory(image, directory)) {
                    CloseHandle(process);
                    CloseHandle(snapshot);
                    return DirectoryUse::InUse;
                }
            }
            HANDLE modules = INVALID_HANDLE_VALUE;
            DWORD moduleError = ERROR_SUCCESS;
            for (int attempt = 0; attempt < 4; ++attempt) {
                modules = CreateToolhelp32Snapshot(
                    TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, entry.th32ProcessID);
                if (modules != INVALID_HANDLE_VALUE) break;
                moduleError = GetLastError();
                if (moduleError != ERROR_BAD_LENGTH) break;
                Sleep(2);
            }
            if (modules == INVALID_HANDLE_VALUE) {
                DWORD session = 0;
                const bool interactive =
                    ProcessIdToSessionId(entry.th32ProcessID, &session) && session != 0;
                // ERROR_ACCESS_DENIED is expected for protected system
                // processes; for accessible interactive-session processes,
                // inability to inspect the module list means we cannot prove
                // the directory is idle, so clean it on reboot instead.
                if (interactive && moduleError != ERROR_ACCESS_DENIED) {
                    uncertain = true;
                }
            } else {
                MODULEENTRY32W module = {};
                module.dwSize = sizeof(module);
                if (Module32FirstW(modules, &module)) {
                    do {
                        if (PathWithinDirectory(module.szExePath, directory)) {
                            CloseHandle(modules);
                            if (process != nullptr) CloseHandle(process);
                            CloseHandle(snapshot);
                            return DirectoryUse::InUse;
                        }
                    } while (Module32NextW(modules, &module));
                }
                CloseHandle(modules);
            }
            if (process != nullptr) CloseHandle(process);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return uncertain ? DirectoryUse::Unknown : DirectoryUse::Unused;
}

inline bool IsValidBuildId(const std::wstring& value) {
    if (value.empty() || value.size() > 96) return false;
    for (wchar_t ch : value) {
        const bool ok = (ch >= L'0' && ch <= L'9') ||
                        (ch >= L'a' && ch <= L'z') ||
                        (ch >= L'A' && ch <= L'Z') ||
                        ch == L'.' || ch == L'_' || ch == L'-';
        if (!ok) return false;
    }
    return value.find(L"..") == std::wstring::npos;
}

inline std::wstring NewBuildId() {
    SYSTEMTIME time = {};
    GetSystemTime(&time);
    LARGE_INTEGER counter = {};
    QueryPerformanceCounter(&counter);
    wchar_t buffer[96] = {};
    swprintf_s(buffer, L"%04u%02u%02u%02u%02u%02u-%08lx",
               time.wYear, time.wMonth, time.wDay, time.wHour,
               time.wMinute, time.wSecond,
               static_cast<unsigned long>(counter.LowPart ^ (counter.HighPart << 16) ^
                                          GetCurrentProcessId()));
    return buffer;
}

}  // namespace installer_tx
