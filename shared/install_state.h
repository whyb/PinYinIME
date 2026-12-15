#pragma once
// shared/install_state.h - durable pending-installation state.
//
// The state file is intentionally self-contained and dependency-free beyond
// Windows and the C++17 standard library. All persisted strings are stored as
// UTF-8; Windows filesystem access uses wide-character APIs.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace install_state {

enum class State {
    Normal,
    PendingReboot,
    RebootCompleted,
    RepairRequired,
};

struct PendingFile {
    std::string relative_path;
    uint64_t size = 0;
    std::string hash;
};

struct Record {
    State state = State::Normal;
    std::string version;
    std::string install_dir;
    // Relative directory under install_dir that contains the exact staged
    // source paths already registered in PendingFileRenameOperations. Empty
    // for older state files; callers can fall back to .pending\<version>.
    std::string pending_root;
    bool rename_registered = false;
    std::string detail;
    std::vector<PendingFile> pending_files;
};

namespace detail {

constexpr uint64_t kFnv1a64OffsetBasis = 14695981039346656037ull;
constexpr uint64_t kFnv1a64Prime = 1099511628211ull;
constexpr size_t kMaxStateFileBytes = 8u * 1024u * 1024u;
constexpr size_t kMaxPendingFiles = 4096;
constexpr size_t kMaxFieldUtf8Bytes = 32768;
constexpr size_t kReadChunkBytes = 64u * 1024u;

inline void ClearError(std::wstring* error) noexcept {
    if (error) error->clear();
}

inline void SetError(std::wstring* error, const wchar_t* text) noexcept {
    if (!error) return;
    try {
        *error = text ? text : L"";
    } catch (...) {
        try {
            error->clear();
        } catch (...) {
        }
    }
}

inline void SetError(std::wstring* error, const std::wstring& text) noexcept {
    if (!error) return;
    try {
        *error = text;
    } catch (...) {
        try {
            error->clear();
        } catch (...) {
        }
    }
}

inline std::wstring FormatWindowsError(DWORD code) {
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text;
    if (length != 0 && buffer) {
        text.assign(buffer, length);
        while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n')) {
            text.pop_back();
        }
    }
    if (buffer) LocalFree(buffer);
    if (text.empty()) text = L"未知系统错误";
    text += L"（错误码 ";
    text += std::to_wstring(code);
    text += L"）";
    return text;
}

inline bool HasEmbeddedNul(const std::string& value) noexcept {
    return value.find('\0') != std::string::npos;
}

inline bool Utf8ToWide(const std::string& value, std::wstring* output) {
    if (!output) return false;
    output->clear();
    if (value.empty()) return true;
    if (value.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) return false;
    const int length = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (length <= 0) return false;
    try {
        output->resize(static_cast<size_t>(length));
    } catch (...) {
        return false;
    }
    return MultiByteToWideChar(
               CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
               static_cast<int>(value.size()), output->data(), length) == length;
}

inline bool WideToUtf8(const std::wstring& value, std::string* output) {
    if (!output) return false;
    output->clear();
    if (value.empty()) return true;
    if (value.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) return false;
    const int length = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return false;
    try {
        output->resize(static_cast<size_t>(length));
    } catch (...) {
        return false;
    }
    return WideCharToMultiByte(
               CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
               static_cast<int>(value.size()), output->data(), length,
               nullptr, nullptr) == length;
}

inline bool IsValidUtf8(const std::string& value) noexcept {
    if (value.empty()) return true;
    if (HasEmbeddedNul(value)) return false;
    if (value.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) return false;
    return MultiByteToWideChar(
               CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
               static_cast<int>(value.size()), nullptr, 0) > 0;
}

inline bool IsAbsoluteWindowsPathW(const std::wstring& path) noexcept {
    if (path.size() >= 3 &&
        ((path[0] >= L'A' && path[0] <= L'Z') ||
         (path[0] >= L'a' && path[0] <= L'z')) &&
        path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) {
        return true;
    }
    return path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\';
}

inline std::wstring JoinPath(const std::wstring& left, const std::wstring& right) {
    if (left.empty()) return right;
    if (right.empty()) return left;
    std::wstring result = left;
    if (result.back() != L'\\' && result.back() != L'/') result.push_back(L'\\');
    const size_t first = right.find_first_not_of(L"\\/");
    if (first != std::wstring::npos) result.append(right.substr(first));
    return result;
}

inline bool EnsureDirectoryRecursive(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

    std::wstring trimmed = path;
    while (trimmed.size() > 3 &&
           (trimmed.back() == L'\\' || trimmed.back() == L'/')) {
        trimmed.pop_back();
    }
    const size_t slash = trimmed.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2) {
        if (!EnsureDirectoryRecursive(trimmed.substr(0, slash))) return false;
    }
    if (CreateDirectoryW(trimmed.c_str(), nullptr)) return true;
    const DWORD createdAttributes = GetFileAttributesW(trimmed.c_str());
    return createdAttributes != INVALID_FILE_ATTRIBUTES &&
           (createdAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

inline bool EnsureParentDirectory(const std::wstring& filePath) {
    if (filePath.empty()) return false;
    const size_t slash = filePath.find_last_of(L"\\/");
    if (slash == std::wstring::npos || slash == 0 ||
        slash + 1 >= filePath.size()) {
        return false;
    }
    return EnsureDirectoryRecursive(filePath.substr(0, slash));
}

inline char AsciiLower(char value) noexcept {
    return value >= 'A' && value <= 'Z'
        ? static_cast<char>(value - 'A' + 'a') : value;
}

inline std::string LowerAscii(const std::string& value) {
    std::string result = value;
    for (char& ch : result) ch = AsciiLower(ch);
    return result;
}

inline bool EqualsAsciiNoCase(const std::string& left, const std::string& right) noexcept {
    if (left.size() != right.size()) return false;
    for (size_t i = 0; i < left.size(); ++i) {
        if (AsciiLower(left[i]) != AsciiLower(right[i])) return false;
    }
    return true;
}

inline bool IsHex(char value) noexcept {
    return (value >= '0' && value <= '9') ||
           (value >= 'a' && value <= 'f') ||
           (value >= 'A' && value <= 'F');
}

inline bool ValidateHash(const std::string& hash) noexcept {
    if (hash.size() != 16) return false;
    for (char ch : hash) {
        if (!IsHex(ch)) return false;
    }
    return true;
}

inline bool HashesEqual(const std::string& left, const std::string& right) noexcept {
    return left.size() == right.size() && EqualsAsciiNoCase(left, right);
}

inline bool IsReservedDosName(const std::string& component) {
    std::string base;
    for (char ch : component) {
        if (ch == '.') break;
        base.push_back(AsciiLower(ch));
    }
    if (base == "con" || base == "prn" || base == "aux" || base == "nul") {
        return true;
    }
    if (base.size() == 4 &&
        (base.compare(0, 3, "com") == 0 || base.compare(0, 3, "lpt") == 0) &&
        base[3] >= '1' && base[3] <= '9') {
        return true;
    }
    return false;
}

inline bool IsSafeRelativePathUtf8(const std::string& value) {
    if (value.empty() || value.size() > kMaxFieldUtf8Bytes ||
        HasEmbeddedNul(value) || !IsValidUtf8(value)) {
        return false;
    }
    if (value[0] == '/' || value[0] == '\\' || value.find(':') != std::string::npos) {
        return false;
    }

    const char forbidden[] = "<>\"|?*";
    for (unsigned char ch : value) {
        if (ch < 0x20 || ch == 0x7f || std::strchr(forbidden, ch)) return false;
    }

    size_t start = 0;
    while (start <= value.size()) {
        const size_t end = value.find_first_of("/\\", start);
        const std::string component = value.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        if (component.empty() || component == "." || component == ".." ||
            component.back() == '.' || component.back() == ' ' ||
            IsReservedDosName(component)) {
            return false;
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}

inline bool IsValidState(State state) noexcept {
    switch (state) {
    case State::Normal:
    case State::PendingReboot:
    case State::RebootCompleted:
    case State::RepairRequired:
        return true;
    }
    return false;
}

inline const char* StateName(State state) noexcept {
    switch (state) {
    case State::Normal: return "Normal";
    case State::PendingReboot: return "PendingReboot";
    case State::RebootCompleted: return "RebootCompleted";
    case State::RepairRequired: return "RepairRequired";
    }
    return "";
}

inline bool ParseState(const std::string& text, State* state) noexcept {
    if (!state) return false;
    if (text == "Normal") *state = State::Normal;
    else if (text == "PendingReboot") *state = State::PendingReboot;
    else if (text == "RebootCompleted") *state = State::RebootCompleted;
    else if (text == "RepairRequired") *state = State::RepairRequired;
    else return false;
    return true;
}

inline bool ValidateRecord(const Record& record, std::wstring* error) {
    ClearError(error);
    if (!IsValidState(record.state)) {
        SetError(error, L"安装状态值无效");
        return false;
    }
    if (record.version.empty() || record.version.size() > kMaxFieldUtf8Bytes ||
        !IsValidUtf8(record.version)) {
        SetError(error, L"安装版本字段无效");
        return false;
    }
    if (record.install_dir.empty() || record.install_dir.size() > kMaxFieldUtf8Bytes ||
        !IsValidUtf8(record.install_dir)) {
        SetError(error, L"安装目录字段无效");
        return false;
    }
    if (!record.pending_root.empty() &&
        !IsSafeRelativePathUtf8(record.pending_root)) {
        SetError(error, L"待安装暂存目录字段无效");
        return false;
    }
    if (record.detail.size() > kMaxFieldUtf8Bytes || !IsValidUtf8(record.detail)) {
        SetError(error, L"安装详情字段无效");
        return false;
    }

    std::wstring installDir;
    if (!Utf8ToWide(record.install_dir, &installDir) ||
        !IsAbsoluteWindowsPathW(installDir)) {
        SetError(error, L"安装目录必须是绝对 Windows 路径");
        return false;
    }
    if (record.pending_files.size() > kMaxPendingFiles) {
        SetError(error, L"待替换文件数量超出限制");
        return false;
    }

    std::set<std::string> paths;
    for (const PendingFile& file : record.pending_files) {
        if (!IsSafeRelativePathUtf8(file.relative_path)) {
            SetError(error, L"待替换文件的相对路径不安全或无效");
            return false;
        }
        if (!ValidateHash(file.hash)) {
            SetError(error, L"待替换文件的 FNV-1a 指纹无效");
            return false;
        }
        if (!paths.insert(LowerAscii(file.relative_path)).second) {
            SetError(error, L"待替换文件列表包含重复路径");
            return false;
        }
    }
    return true;
}

inline std::string TrimAscii(const std::string& value) {
    size_t first = 0;
    while (first < value.size() &&
           (value[first] == ' ' || value[first] == '\t')) {
        ++first;
    }
    size_t last = value.size();
    while (last > first &&
           (value[last - 1] == ' ' || value[last - 1] == '\t')) {
        --last;
    }
    return value.substr(first, last - first);
}

inline bool ParseIni(
        const std::string& text,
        std::map<std::string, std::string>* values,
        std::wstring* error) {
    if (!values) return false;
    values->clear();
    if (text.empty() || text.size() > kMaxStateFileBytes || HasEmbeddedNul(text)) {
        SetError(error, L"安装状态文件为空、过大或包含 NUL 字符");
        return false;
    }

    std::string section;
    size_t position = 0;
    size_t lineNumber = 1;
    while (position < text.size()) {
        size_t end = text.find('\n', position);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(position, end - position);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        line = TrimAscii(line);

        if (!line.empty() && line[0] != '#' && line[0] != ';') {
            if (line[0] == '[') {
                if (line.size() < 3 || line.back() != ']') {
                    SetError(error, L"安装状态文件第 " + std::to_wstring(lineNumber) +
                                       L" 行节名损坏");
                    return false;
                }
                section = TrimAscii(line.substr(1, line.size() - 2));
                if (section.empty()) {
                    SetError(error, L"安装状态文件包含空节名");
                    return false;
                }
            } else {
                const size_t equals = line.find('=');
                if (equals == std::string::npos) {
                    SetError(error, L"安装状态文件第 " + std::to_wstring(lineNumber) +
                                       L" 行缺少等号");
                    return false;
                }
                const std::string key = TrimAscii(line.substr(0, equals));
                const std::string value = TrimAscii(line.substr(equals + 1));
                if (section.empty() || key.empty()) {
                    SetError(error, L"安装状态文件第 " + std::to_wstring(lineNumber) +
                                       L" 行键值无效");
                    return false;
                }
                const std::string fullKey = section + "." + key;
                if (!values->emplace(fullKey, value).second) {
                    SetError(error, L"安装状态文件包含重复键: " +
                                       std::wstring(fullKey.begin(), fullKey.end()));
                    return false;
                }
            }
        }

        if (end == text.size()) break;
        position = end + 1;
        ++lineNumber;
    }
    return true;
}

inline int HexDigit(char value) noexcept {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

inline std::string EncodeValue(const std::string& value) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(value.size());
    for (unsigned char ch : value) {
        if (ch == '%' || ch == '\r' || ch == '\n' || ch < 0x20 || ch == 0x7f) {
            encoded.push_back('%');
            encoded.push_back(kHex[(ch >> 4) & 0x0f]);
            encoded.push_back(kHex[ch & 0x0f]);
        } else {
            encoded.push_back(static_cast<char>(ch));
        }
    }
    return encoded;
}

inline bool DecodeValue(const std::string& encoded, std::string* decoded) {
    if (!decoded) return false;
    decoded->clear();
    decoded->reserve(encoded.size());
    for (size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] != '%') {
            decoded->push_back(encoded[i]);
            continue;
        }
        if (i + 2 >= encoded.size()) return false;
        const int high = HexDigit(encoded[i + 1]);
        const int low = HexDigit(encoded[i + 2]);
        if (high < 0 || low < 0) return false;
        decoded->push_back(static_cast<char>((high << 4) | low));
        i += 2;
    }
    return IsValidUtf8(*decoded);
}

inline bool ParseUInt64(const std::string& text, uint64_t* value) noexcept {
    if (!value || text.empty()) return false;
    uint64_t parsed = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return false;
        const uint64_t digit = static_cast<uint64_t>(ch - '0');
        if (parsed > ((std::numeric_limits<uint64_t>::max)() - digit) / 10) return false;
        parsed = parsed * 10 + digit;
    }
    *value = parsed;
    return true;
}

inline const std::string* FindValue(
        const std::map<std::string, std::string>& values,
        const std::string& key) noexcept {
    const auto found = values.find(key);
    return found == values.end() ? nullptr : &found->second;
}

inline bool DecodeRequired(
        const std::map<std::string, std::string>& values,
        const std::string& key,
        std::string* output,
        std::wstring* error) {
    const std::string* encoded = FindValue(values, key);
    if (!encoded) {
        SetError(error, L"安装状态文件缺少必要字段: " +
                           std::wstring(key.begin(), key.end()));
        return false;
    }
    if (!DecodeValue(*encoded, output)) {
        SetError(error, L"安装状态文件字段编码损坏: " +
                           std::wstring(key.begin(), key.end()));
        return false;
    }
    return true;
}

inline std::string BuildStateFile(const Record& record) {
    std::string output;
    output.reserve(512 + record.pending_files.size() * 128);
    const auto appendLine = [&](const char* key, const std::string& value) {
        output += key;
        output.push_back('=');
        output += EncodeValue(value);
        output.push_back('\n');
    };

    output += "[install]\n";
    appendLine("signature", "PinyinIME-install-state");
    appendLine("format", "1");
    appendLine("state", StateName(record.state));
    appendLine("version", record.version);
    appendLine("install_dir", record.install_dir);
    appendLine("pending_root", record.pending_root);
    appendLine("rename_registered", record.rename_registered ? "1" : "0");
    appendLine("detail", record.detail);
    appendLine("pending_count", std::to_string(record.pending_files.size()));

    for (size_t i = 0; i < record.pending_files.size(); ++i) {
        const PendingFile& file = record.pending_files[i];
        output.push_back('\n');
        output += "[pending.";
        output += std::to_string(i);
        output += "]\n";
        appendLine("relative_path", file.relative_path);
        appendLine("size", std::to_string(file.size));
        appendLine("hash", file.hash);
    }
    return output;
}

inline bool ReadFileBytes(
        const std::wstring& path,
        std::string* bytes,
        std::wstring* error) {
    if (!bytes) return false;
    bytes->clear();
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE |
            FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        SetError(error, L"无法打开安装状态文件: " + path + L"\r\n" +
                           FormatWindowsError(GetLastError()));
        return false;
    }

    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<uint64_t>(size.QuadPart) > kMaxStateFileBytes) {
        const DWORD code = GetLastError();
        CloseHandle(file);
        SetError(error, L"安装状态文件大小无效或超出限制" +
                           (code ? L"\r\n" + FormatWindowsError(code) : L""));
        return false;
    }

    try {
        bytes->resize(static_cast<size_t>(size.QuadPart));
    } catch (...) {
        CloseHandle(file);
        SetError(error, L"无法分配安装状态文件缓冲区");
        return false;
    }

    size_t total = 0;
    while (total < bytes->size()) {
        const DWORD request = static_cast<DWORD>(std::min<size_t>(
            bytes->size() - total, kReadChunkBytes));
        DWORD read = 0;
        if (!ReadFile(file, bytes->data() + total, request, &read, nullptr) ||
            read == 0) {
            const DWORD code = GetLastError();
            CloseHandle(file);
            SetError(error, L"读取安装状态文件失败" +
                               (code ? L"\r\n" + FormatWindowsError(code) : L""));
            return false;
        }
        total += read;
    }

    LARGE_INTEGER finalSize = {};
    const bool sizeStable =
        GetFileSizeEx(file, &finalSize) && finalSize.QuadPart == size.QuadPart;
    CloseHandle(file);
    if (!sizeStable) {
        SetError(error, L"安装状态文件在读取过程中发生变化");
        return false;
    }
    return true;
}

inline bool WriteAll(HANDLE file, const std::string& bytes) {
    size_t total = 0;
    while (total < bytes.size()) {
        const DWORD request = static_cast<DWORD>(std::min<size_t>(
            bytes.size() - total, kReadChunkBytes));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + total, request, &written, nullptr) ||
            written == 0) {
            return false;
        }
        total += written;
    }
    return true;
}

inline bool SaveImpl(
        const Record& record,
        const std::wstring& path,
        std::wstring* error) {
    if (path.empty() || !EnsureParentDirectory(path)) {
        SetError(error, L"无法创建安装状态目录或状态文件路径无效");
        return false;
    }
    if (!ValidateRecord(record, error)) return false;

    const std::string bytes = BuildStateFile(record);
    if (bytes.size() > kMaxStateFileBytes) {
        SetError(error, L"安装状态内容超出大小限制");
        return false;
    }

    std::wstring temporary;
    HANDLE file = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        temporary = path + L".tmp-" + std::to_wstring(GetCurrentProcessId()) +
                    L"-" + std::to_wstring(GetTickCount64()) +
                    L"-" + std::to_wstring(attempt);
        file = CreateFileW(
            temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
        if (file != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS) {
            SetError(error, L"无法创建安装状态临时文件\r\n" +
                               FormatWindowsError(GetLastError()));
            return false;
        }
    }
    if (file == INVALID_HANDLE_VALUE) {
        SetError(error, L"无法创建唯一的安装状态临时文件");
        return false;
    }

    const bool wrote = WriteAll(file, bytes);
    const DWORD writeError = wrote ? ERROR_SUCCESS : GetLastError();
    const bool flushed = wrote && FlushFileBuffers(file) != FALSE;
    const DWORD flushError = flushed ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);

    if (!wrote || !flushed) {
        DeleteFileW(temporary.c_str());
        SetError(error, L"写入安装状态临时文件失败\r\n" +
                           FormatWindowsError(wrote ? flushError : writeError));
        return false;
    }

    if (!MoveFileExW(temporary.c_str(), path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD moveError = GetLastError();
        DeleteFileW(temporary.c_str());
        SetError(error, L"原子替换安装状态文件失败\r\n" +
                           FormatWindowsError(moveError));
        return false;
    }
    return true;
}

inline bool LoadImpl(
        const std::wstring& path,
        Record* record,
        std::wstring* error) {
    if (!record) {
        SetError(error, L"安装状态输出参数为空");
        return false;
    }
    std::string bytes;
    if (!ReadFileBytes(path, &bytes, error)) return false;

    std::map<std::string, std::string> values;
    if (!ParseIni(bytes, &values, error)) return false;

    const std::string* signature = FindValue(values, "install.signature");
    const std::string* format = FindValue(values, "install.format");
    if (!signature || *signature != "PinyinIME-install-state" ||
        !format || *format != "1") {
        SetError(error, L"安装状态文件签名或格式版本无效");
        return false;
    }

    Record parsed;
    std::string stateText;
    if (!DecodeRequired(values, "install.state", &stateText, error) ||
        !ParseState(stateText, &parsed.state)) {
        SetError(error, L"安装状态文件中的 State 无效");
        return false;
    }
    if (!DecodeRequired(values, "install.version", &parsed.version, error) ||
        !DecodeRequired(values, "install.install_dir", &parsed.install_dir, error) ||
        !DecodeRequired(values, "install.detail", &parsed.detail, error)) {
        return false;
    }
    if (const std::string* pendingRootEncoded = FindValue(values, "install.pending_root")) {
        if (!DecodeValue(*pendingRootEncoded, &parsed.pending_root)) {
            SetError(error, L"安装状态文件中的待安装暂存目录编码损坏");
            return false;
        }
    }

    const std::string* renameText = FindValue(values, "install.rename_registered");
    if (!renameText || (*renameText != "0" && *renameText != "1")) {
        SetError(error, L"安装状态文件中的 RenameRegistered 无效");
        return false;
    }
    parsed.rename_registered = *renameText == "1";

    uint64_t pendingCount = 0;
    const std::string* countText = FindValue(values, "install.pending_count");
    if (!countText || !ParseUInt64(*countText, &pendingCount) ||
        pendingCount > kMaxPendingFiles) {
        SetError(error, L"安装状态文件中的 PendingCount 无效");
        return false;
    }

    try {
        parsed.pending_files.reserve(static_cast<size_t>(pendingCount));
    } catch (...) {
        SetError(error, L"无法分配待替换文件列表");
        return false;
    }

    for (uint64_t i = 0; i < pendingCount; ++i) {
        const std::string prefix = "pending." + std::to_string(i) + ".";
        PendingFile file;
        if (!DecodeRequired(values, prefix + "relative_path",
                            &file.relative_path, error)) {
            return false;
        }
        const std::string* sizeText = FindValue(values, prefix + "size");
        if (!sizeText || !ParseUInt64(*sizeText, &file.size)) {
            SetError(error, L"安装状态文件中的待替换文件大小无效");
            return false;
        }
        if (!DecodeRequired(values, prefix + "hash", &file.hash, error) ||
            !ValidateHash(file.hash)) {
            SetError(error, L"安装状态文件中的待替换文件指纹无效");
            return false;
        }
        try {
            parsed.pending_files.push_back(std::move(file));
        } catch (...) {
            SetError(error, L"无法保存待替换文件记录");
            return false;
        }
    }

    if (!ValidateRecord(parsed, error)) return false;
    try {
        *record = std::move(parsed);
    } catch (...) {
        SetError(error, L"无法复制安装状态结果");
        return false;
    }
    return true;
}

inline bool ComputeFileFingerprintImpl(
        const std::wstring& path,
        PendingFile* output,
        std::wstring* error) {
    if (!output || path.empty()) {
        SetError(error, L"文件路径或指纹输出参数为空");
        return false;
    }

    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        SetError(error, L"无法打开待校验文件: " + path + L"\r\n" +
                           FormatWindowsError(GetLastError()));
        return false;
    }

    LARGE_INTEGER initialSize = {};
    if (!GetFileSizeEx(file, &initialSize) || initialSize.QuadPart < 0) {
        const DWORD code = GetLastError();
        CloseHandle(file);
        SetError(error, L"无法获取待校验文件大小\r\n" + FormatWindowsError(code));
        return false;
    }

    uint64_t hash = kFnv1a64OffsetBasis;
    uint64_t total = 0;
    std::vector<unsigned char> buffer;
    try {
        buffer.resize(kReadChunkBytes);
    } catch (...) {
        CloseHandle(file);
        SetError(error, L"无法分配文件校验缓冲区");
        return false;
    }

    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()),
                      &read, nullptr)) {
            const DWORD code = GetLastError();
            CloseHandle(file);
            SetError(error, L"读取待校验文件失败\r\n" + FormatWindowsError(code));
            return false;
        }
        if (read == 0) break;
        for (DWORD i = 0; i < read; ++i) {
            hash ^= buffer[i];
            hash *= kFnv1a64Prime;
        }
        total += read;
    }

    LARGE_INTEGER finalSize = {};
    if (!GetFileSizeEx(file, &finalSize) ||
        finalSize.QuadPart != initialSize.QuadPart ||
        total != static_cast<uint64_t>(initialSize.QuadPart)) {
        CloseHandle(file);
        SetError(error, L"待校验文件在读取过程中发生变化");
        return false;
    }
    CloseHandle(file);

    static const char kHex[] = "0123456789abcdef";
    std::string fingerprint(16, '0');
    for (size_t i = 0; i < 16; ++i) {
        fingerprint[15 - i] = kHex[(hash >> (i * 4)) & 0x0f];
    }

    output->size = total;
    output->hash = std::move(fingerprint);
    ClearError(error);
    return true;
}

inline std::wstring GetEnvironmentPath(const wchar_t* name) {
    const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
    if (required == 0) return {};
    std::vector<wchar_t> buffer(required);
    const DWORD written = GetEnvironmentVariableW(name, buffer.data(), required);
    if (written == 0 || written >= required) return {};
    return std::wstring(buffer.data(), written);
}

} // namespace detail

inline uint64_t Fnv1a64(const void* data, size_t size) noexcept {
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    uint64_t hash = detail::kFnv1a64OffsetBasis;
    if (!bytes && size != 0) return 0;
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= detail::kFnv1a64Prime;
    }
    return hash;
}

inline std::string FormatFnv1a64(uint64_t value) noexcept {
    try {
        static const char kHex[] = "0123456789abcdef";
        std::string result(16, '0');
        for (size_t i = 0; i < 16; ++i) {
            result[15 - i] = kHex[(value >> (i * 4)) & 0x0f];
        }
        return result;
    } catch (...) {
        return {};
    }
}

inline std::wstring DefaultPath() noexcept {
    try {
        std::wstring root = detail::GetEnvironmentPath(L"ProgramData");
        if (root.empty()) root = L"C:\\ProgramData";
        return detail::JoinPath(root, L"PinyinIME\\install-state.ini");
    } catch (...) {
        return {};
    }
}

inline bool ComputeFileFingerprint(
        const std::wstring& path,
        PendingFile* output,
        std::wstring* error = nullptr) noexcept {
    try {
        return detail::ComputeFileFingerprintImpl(path, output, error);
    } catch (...) {
        detail::SetError(error, L"计算文件指纹时发生内存或未知错误");
        return false;
    }
}

inline bool Save(
        const Record& record,
        const std::wstring& path = DefaultPath(),
        std::wstring* error = nullptr) noexcept {
    try {
        return detail::SaveImpl(record, path, error);
    } catch (...) {
        detail::SetError(error, L"保存安装状态时发生内存或未知错误");
        return false;
    }
}

inline bool Load(
        Record* record,
        const std::wstring& path = DefaultPath(),
        std::wstring* error = nullptr) noexcept {
    try {
        return detail::LoadImpl(path, record, error);
    } catch (...) {
        detail::SetError(error, L"读取安装状态时发生内存或未知错误");
        return false;
    }
}

inline bool Remove(
        const std::wstring& path = DefaultPath(),
        std::wstring* error = nullptr) noexcept {
    try {
        detail::ClearError(error);
        if (path.empty()) {
            detail::SetError(error, L"安装状态文件路径为空");
            return false;
        }
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD code = GetLastError();
            if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
            detail::SetError(error, L"无法检查安装状态文件\r\n" +
                               detail::FormatWindowsError(code));
            return false;
        }
        if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
            detail::SetError(error, L"安装状态文件路径指向目录");
            return false;
        }
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(path.c_str())) return true;
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
        detail::SetError(error, L"删除安装状态文件失败\r\n" +
                           detail::FormatWindowsError(code));
        return false;
    } catch (...) {
        detail::SetError(error, L"删除安装状态时发生内存或未知错误");
        return false;
    }
}

inline bool VerifyFiles(const Record& record, std::wstring* error = nullptr) noexcept {
    try {
        if (!detail::ValidateRecord(record, error)) return false;
        if (record.pending_files.empty()) {
            detail::ClearError(error);
            return true;
        }

        std::wstring installDir;
        if (!detail::Utf8ToWide(record.install_dir, &installDir)) {
            detail::SetError(error, L"无法转换安装目录编码");
            return false;
        }

        for (const PendingFile& expected : record.pending_files) {
            std::wstring relative;
            if (!detail::Utf8ToWide(expected.relative_path, &relative)) {
                detail::SetError(error, L"无法转换待替换文件路径编码");
                return false;
            }
            const std::wstring fullPath = detail::JoinPath(installDir, relative);
            PendingFile actual;
            std::wstring fileError;
            if (!detail::ComputeFileFingerprintImpl(fullPath, &actual, &fileError)) {
                detail::SetError(error, L"待替换文件校验失败: " +
                                   std::wstring(expected.relative_path.begin(),
                                                expected.relative_path.end()) +
                                   L"\r\n" + fileError);
                return false;
            }
            if (actual.size != expected.size ||
                !detail::HashesEqual(actual.hash, expected.hash)) {
                detail::SetError(error, L"待替换文件大小或 FNV-1a 指纹不匹配: " +
                                   std::wstring(expected.relative_path.begin(),
                                                expected.relative_path.end()));
                return false;
            }
        }
        detail::ClearError(error);
        return true;
    } catch (...) {
        detail::SetError(error, L"校验待安装文件时发生内存或未知错误");
        return false;
    }
}

} // namespace install_state
