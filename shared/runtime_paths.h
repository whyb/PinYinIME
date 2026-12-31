#pragma once
// shared/runtime_paths.h - machine-wide runtime paths for PinyinIME.
//
// Binaries are installed under %ProgramFiles%\PinyinIME. Every file that the
// TSF DLL, settings UI, or dictionary service writes at runtime lives under
// %ProgramData%\PinyinIME instead.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cwchar>
#include <string>
#include <vector>

namespace pinyin_paths {

inline std::wstring JoinPath(const std::wstring& left, const std::wstring& right) {
    if (left.empty()) return right;
    std::wstring result = left;
    if (result.back() != L'\\' && result.back() != L'/') result.push_back(L'\\');
    size_t first = right.find_first_not_of(L"\\/");
    if (first != std::wstring::npos) result.append(right.substr(first));
    return result;
}

inline std::wstring GetEnvironmentPath(const wchar_t* variable) {
    DWORD required = GetEnvironmentVariableW(variable, nullptr, 0);
    if (required == 0) return {};
    std::vector<wchar_t> buffer(required);
    DWORD written = GetEnvironmentVariableW(variable, buffer.data(), required);
    if (written == 0 || written >= required) return {};
    return std::wstring(buffer.data(), written);
}

inline std::wstring GetProgramDataRoot() {
    std::wstring path = GetEnvironmentPath(L"ProgramData");
    if (path.empty()) path = L"C:\\ProgramData";
    return path;
}

inline std::wstring GetProgramFilesRoot() {
    // ProgramW6432 resolves the native Program Files directory even from a
    // 32-bit process under WOW64, where ProgramFiles is redirected to x86.
    std::wstring path = GetEnvironmentPath(L"ProgramW6432");
    if (path.empty()) path = GetEnvironmentPath(L"ProgramFiles");
    if (path.empty()) path = L"C:\\Program Files";
    return path;
}

inline std::wstring GetPinyinDataDirectoryW() {
    // Isolated test/diagnostic runs may point at a temporary data root. The
    // production environment never sets this variable, so normal installs
    // always use %ProgramData%\PinyinIME.
    const std::wstring overridePath = GetEnvironmentPath(L"PINYINIME_DATA_DIR");
    if (!overridePath.empty()) return overridePath;
    return JoinPath(GetProgramDataRoot(), L"PinyinIME");
}

inline std::wstring GetPinyinLogsDirectoryW() {
    return JoinPath(GetPinyinDataDirectoryW(), L"logs");
}

inline std::wstring GetPinyinCacheDirectoryW() {
    return JoinPath(GetPinyinDataDirectoryW(), L"cache");
}

inline std::wstring GetPinyinSettingsPathW() {
    return JoinPath(GetPinyinDataDirectoryW(), L"settings.json");
}

inline std::wstring GetPinyinUserDictPathW() {
    return JoinPath(GetPinyinDataDirectoryW(), L"user.dict");
}

inline std::wstring GetPinyinInstallRootW() {
    return JoinPath(GetProgramFilesRoot(), L"PinyinIME");
}

// Kept as the default-install-root helper for code that has no explicit root
// (for example portable/test launches). Installed binaries live in
// <root>\versions\<version>-<buildId>, not directly under <root>.
inline std::wstring GetPinyinInstallDirectoryW() {
    return GetPinyinInstallRootW();
}

inline std::wstring GetPinyinDictRootW() {
    return JoinPath(GetPinyinDataDirectoryW(), L"dict");
}

inline std::wstring GetPinyinDictDirectoryForVersionW(
    const std::wstring& version_id) {
    if (version_id.empty()) return GetPinyinDataDirectoryW();
    return JoinPath(GetPinyinDictRootW(), version_id);
}

inline std::wstring ModuleDirectoryW(HMODULE module);

inline bool LeafEqualsNoCase(const std::wstring& path, const wchar_t* leaf) {
    std::wstring trimmed = path;
    while (!trimmed.empty() &&
           (trimmed.back() == L'\\' || trimmed.back() == L'/')) {
        trimmed.pop_back();
    }
    const size_t slash = trimmed.find_last_of(L"\\/");
    const std::wstring name = slash == std::wstring::npos
        ? trimmed : trimmed.substr(slash + 1);
    return leaf != nullptr && _wcsicmp(name.c_str(), leaf) == 0;
}

// Return "<version>-<buildId>" when the module is running from
// <InstallRoot>\versions\<id>; otherwise empty (portable/development mode).
inline std::wstring GetPinyinVersionIdFromModuleDirectory(
    const std::wstring& moduleDirectory) {
    std::wstring dir = moduleDirectory;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        dir.pop_back();
    }
    if (dir.empty()) return {};
    const size_t lastSlash = dir.find_last_of(L"\\/");
    if (lastSlash == std::wstring::npos) return {};
    const std::wstring leaf = dir.substr(lastSlash + 1);
    const std::wstring parent = dir.substr(0, lastSlash);
    if (!LeafEqualsNoCase(parent, L"versions")) return {};
    return leaf;
}

inline std::wstring GetPinyinInstallRootFromVersionDirectory(
    const std::wstring& versionDirectory) {
    std::wstring dir = versionDirectory;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        dir.pop_back();
    }
    const size_t leafSlash = dir.find_last_of(L"\\/");
    if (leafSlash == std::wstring::npos) return {};
    const std::wstring versionsDir = dir.substr(0, leafSlash);
    const size_t versionsSlash = versionsDir.find_last_of(L"\\/");
    if (versionsSlash == std::wstring::npos) return {};
    return versionsDir.substr(0, versionsSlash);
}

// Runtime dictionary directory:
//   installed layout: %ProgramData%\PinyinIME\dict\<version>-<buildId>
//   override/test run: PINYINIME_DICT_DIR when explicitly set
//   portable/dev:     %ProgramData%\PinyinIME (legacy direct dict.bin)
inline std::wstring GetPinyinDictDirectoryW(HMODULE module = nullptr) {
    const std::wstring explicitDir = GetEnvironmentPath(L"PINYINIME_DICT_DIR");
    if (!explicitDir.empty()) return explicitDir;
    const std::wstring moduleDirectory = ModuleDirectoryW(module);
    const std::wstring versionId =
        GetPinyinVersionIdFromModuleDirectory(moduleDirectory);
    if (!versionId.empty()) return GetPinyinDictDirectoryForVersionW(versionId);
    return GetPinyinDataDirectoryW();
}

inline std::wstring GetPinyinDictPathW(HMODULE module = nullptr) {
    return JoinPath(GetPinyinDictDirectoryW(module), L"dict.bin");
}

inline std::string Utf8FromWide(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), (int)value.size(),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), (int)value.size(),
                        result.data(), size, nullptr, nullptr);
    return result;
}

inline std::wstring ModuleDirectoryW(HMODULE module = nullptr) {
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        DWORD length = GetModuleFileNameW(module, buffer.data(), (DWORD)buffer.size());
        if (length == 0) return {};
        if (length < buffer.size() - 1) {
            std::wstring path(buffer.data(), length);
            size_t slash = path.find_last_of(L"\\/");
            return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);
        }
        buffer.resize(buffer.size() * 2);
    }
}

inline std::wstring TrimTrailingDirectorySeparators(std::wstring path) {
    while (path.size() > 1 && (path.back() == L'\\' || path.back() == L'/')) {
        // Keep a drive root such as C:\ intact.
        if (path.size() == 3 && path[1] == L':') break;
        path.pop_back();
    }
    return path;
}

// Quote one argument using the standard CommandLineToArgvW / MSVC parsing
// rules. Always quoting and doubling backslashes before the closing quote makes
// directories with spaces or trailing separators safe to pass to child tools.
inline std::wstring QuoteCommandLineArgument(const std::wstring& argument) {
    std::wstring quoted;
    quoted.reserve(argument.size() + 2);
    quoted.push_back(L'"');
    size_t backslashes = 0;
    for (wchar_t ch : argument) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }
        if (ch == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
            backslashes = 0;
            continue;
        }
        quoted.append(backslashes, L'\\');
        backslashes = 0;
        quoted.push_back(ch);
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

inline bool EnsureDirectoryW(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

    std::wstring parent = path;
    while (!parent.empty() && (parent.back() == L'\\' || parent.back() == L'/')) parent.pop_back();
    size_t slash = parent.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2) {
        if (!EnsureDirectoryW(parent.substr(0, slash))) return false;
    }

    if (CreateDirectoryW(path.c_str(), nullptr)) return true;
    attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

inline bool EnsurePinyinDataDirectoriesW() {
    return EnsureDirectoryW(GetPinyinDataDirectoryW()) &&
           EnsureDirectoryW(GetPinyinLogsDirectoryW()) &&
           EnsureDirectoryW(GetPinyinCacheDirectoryW());
}

inline bool EnsurePinyinDictDirectoriesW() {
    return EnsurePinyinDataDirectoriesW() &&
           EnsureDirectoryW(GetPinyinDictRootW()) &&
           EnsureDirectoryW(GetPinyinDictDirectoryW());
}

} // namespace pinyin_paths
