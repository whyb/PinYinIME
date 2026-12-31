#pragma once
// shared/install_state.h - durable install/uninstall transaction state (format 2).
//
// The file lives at <InstallRoot>\maintenance\install-state, inside an
// Administrators/System-only directory. It is a trusted transaction journal,
// never a user-controlled command list: every path is revalidated here and all
// consumers additionally constrain writes to product-owned locations.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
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
    Prepared,
    BackedUp,
    Switching,
    Verifying,
    Committing,
    Cleaning,
    PendingReboot,
    RepairRequired,
    Uninstalling,
    UninstallPendingReboot,
};

enum class Operation {
    None,
    Install,
    Upgrade,
    Repair,
    Downgrade,
    Uninstall,
};

struct FileFingerprint {
    std::string path;
    uint64_t size = 0;
    std::string hash;
};

struct ReplacementRecord {
    std::string original_path;
    std::string backup_path;
};

struct RenameRecord {
    std::string source_path;
    std::string target_path;
    uint64_t target_size = 0;
    std::string target_hash;
};

struct Record {
    State state = State::Normal;
    Operation operation = Operation::None;
    std::string operation_id;
    std::string version;
    std::string version_id;
    std::string install_root;
    // Active version directory (<InstallRoot>\versions\<version>-<buildId> in
    // the new layout; may equal install_root for legacy flat installs).
    std::string install_dir;
    std::string dict_dir;
    std::string user_sid;
    bool preserve_user_data = true;
    bool user_data_modified_by_target = false;
    bool old_service_task_disabled = false;
    bool create_start_menu = true;
    bool create_desktop = true;
    bool user_context_applied = false;
    std::string detail;

    std::string previous_version;
    std::string previous_install_root;
    std::string previous_version_dir;
    std::string previous_dict_dir;
    bool previous_flat_layout = false;
    std::string settings_backup_path;
    std::string user_dict_backup_path;

    std::vector<FileFingerprint> expected_files;
    std::vector<ReplacementRecord> replacements;
    std::vector<RenameRecord> pending_renames;
};

inline std::string FormatFnv1a64(uint64_t value) noexcept;

namespace detail {

constexpr uint64_t kFnv1a64OffsetBasis = 14695981039346656037ull;
constexpr uint64_t kFnv1a64Prime = 1099511628211ull;
constexpr size_t kMaxStateFileBytes = 8u * 1024u * 1024u;
constexpr size_t kMaxRecords = 8192;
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
        try { error->clear(); } catch (...) {}
    }
}

inline void SetError(std::wstring* error, const std::wstring& text) noexcept {
    if (!error) return;
    try {
        *error = text;
    } catch (...) {
        try { error->clear(); } catch (...) {}
    }
}

inline std::wstring FormatWindowsError(DWORD code) {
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

inline bool HasEmbeddedNul(const std::string& value) noexcept {
    return value.find('\0') != std::string::npos;
}

inline bool Utf8ToWide(const std::string& value, std::wstring* output) {
    if (!output || HasEmbeddedNul(value)) return false;
    output->clear();
    if (value.empty()) return true;
    const int length = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
        nullptr, 0);
    if (length <= 0) return false;
    output->resize(static_cast<size_t>(length));
    return MultiByteToWideChar(
               CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
               static_cast<int>(value.size()), output->data(), length) == length;
}

inline bool WideToUtf8(const std::wstring& value, std::string* output) {
    if (!output) return false;
    output->clear();
    if (value.empty()) return true;
    const int length = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
        nullptr, 0, nullptr, nullptr);
    if (length <= 0) return false;
    output->resize(static_cast<size_t>(length));
    return WideCharToMultiByte(
               CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
               static_cast<int>(value.size()), output->data(), length,
               nullptr, nullptr) == length;
}

inline bool IsValidUtf8(const std::string& value) noexcept {
    if (HasEmbeddedNul(value)) return false;
    if (value.empty()) return true;
    int index = 0;
    const int length = static_cast<int>(value.size());
    while (index < length) {
        const unsigned char lead = static_cast<unsigned char>(value[index]);
        if (lead < 0x80) {
            ++index;
            continue;
        }
        int continuation = 0;
        uint32_t codepoint = 0;
        if ((lead & 0xe0) == 0xc0) {
            continuation = 1;
            codepoint = lead & 0x1f;
        } else if ((lead & 0xf0) == 0xe0) {
            continuation = 2;
            codepoint = lead & 0x0f;
        } else if ((lead & 0xf8) == 0xf0) {
            continuation = 3;
            codepoint = lead & 0x07;
        } else {
            return false;
        }
        if (index + continuation >= length) return false;
        for (int i = 1; i <= continuation; ++i) {
            const unsigned char next =
                static_cast<unsigned char>(value[index + i]);
            if ((next & 0xc0) != 0x80) return false;
            codepoint = (codepoint << 6) | (next & 0x3f);
        }
        if (continuation == 1 && codepoint < 0x80) return false;
        if (continuation == 2 && codepoint < 0x800) return false;
        if (continuation == 3 && codepoint < 0x10000) return false;
        if (codepoint > 0x10ffff ||
            (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
            return false;
        }
        index += continuation + 1;
    }
    return true;
}

inline std::wstring JoinPath(const std::wstring& left, const std::wstring& right) {
    if (left.empty()) return right;
    if (right.empty()) return left;
    std::wstring result = left;
    if (result.back() != L'\\' && result.back() != L'/') result.push_back(L'\\');
    result.append(right);
    return result;
}

inline bool EnsureDirectoryRecursive(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    std::wstring parent = path;
    while (!parent.empty() && (parent.back() == L'\\' || parent.back() == L'/')) {
        parent.pop_back();
    }
    const size_t slash = parent.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2 &&
        !EnsureDirectoryRecursive(parent.substr(0, slash))) {
        return false;
    }
    if (CreateDirectoryW(path.c_str(), nullptr)) return true;
    const DWORD error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS) {
        const DWORD current = GetFileAttributesW(path.c_str());
        return current != INVALID_FILE_ATTRIBUTES &&
               (current & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    return false;
}

inline bool EnsureParentDirectory(const std::wstring& filePath) {
    const size_t slash = filePath.find_last_of(L"\\/");
    if (slash == std::wstring::npos || slash == 0) return false;
    return EnsureDirectoryRecursive(filePath.substr(0, slash));
}

inline char AsciiLower(char value) noexcept {
    return (value >= 'A' && value <= 'Z') ? static_cast<char>(value + ('a' - 'A')) : value;
}

inline std::string LowerAscii(const std::string& value) {
    std::string out = value;
    for (char& ch : out) ch = AsciiLower(ch);
    return out;
}

inline bool IsHex(char value) noexcept {
    return (value >= '0' && value <= '9') ||
           (value >= 'a' && value <= 'f') ||
           (value >= 'A' && value <= 'F');
}

inline bool ValidateHash(const std::string& hash) noexcept {
    return hash.size() == 16 &&
           std::all_of(hash.begin(), hash.end(), IsHex);
}

inline bool HashesEqual(const std::string& left, const std::string& right) noexcept {
    if (left.size() != right.size()) return false;
    for (size_t i = 0; i < left.size(); ++i) {
        if (AsciiLower(left[i]) != AsciiLower(right[i])) return false;
    }
    return true;
}

inline bool IsLocalAbsolutePathW(const std::wstring& path) noexcept {
    if (path.size() <= 3) return false;
    if (path.size() > 32767) return false;
    if (path[0] == L'\\' || path[0] == L'/') return false;
    if (!((path[0] >= L'A' && path[0] <= L'Z') ||
          (path[0] >= L'a' && path[0] <= L'z'))) return false;
    if (path[1] != L':') return false;
    if (path[2] != L'\\' && path[2] != L'/') return false;
    // Reject device/namespace prefixes and parent traversal components.
    for (size_t i = 0; i < path.size(); ++i) {
        if (path[i] == L'\0') return false;
        if ((path[i] == L'\\' || path[i] == L'/') && i + 1 < path.size()) {
            const size_t start = i + 1;
            size_t end = start;
            while (end < path.size() && path[end] != L'\\' && path[end] != L'/') ++end;
            if (end - start == 2 && path[start] == L'.' && path[start + 1] == L'.') {
                return false;
            }
        }
    }
    if (path.find(L'?') != std::wstring::npos) return false;
    return true;
}

inline bool IsLocalAbsolutePathUtf8(const std::string& value) noexcept {
    if (!IsValidUtf8(value) || value.size() > kMaxFieldUtf8Bytes) return false;
    std::wstring wide;
    return Utf8ToWide(value, &wide) && IsLocalAbsolutePathW(wide);
}

inline bool PathEqualsOrWithinUtf8(const std::string& child,
                                   const std::string& parent) noexcept {
    if (child.empty() || parent.empty()) return false;
    const std::string c = LowerAscii(child);
    std::string p = LowerAscii(parent);
    while (!p.empty() && (p.back() == '\\' || p.back() == '/')) p.pop_back();
    if (c == p) return true;
    if (c.size() <= p.size()) return false;
    return c.compare(0, p.size(), p) == 0 &&
           (c[p.size()] == '\\' || c[p.size()] == '/');
}

inline bool EqualsNoCase(const std::string& left, const std::string& right) {
    return LowerAscii(left) == LowerAscii(right);
}

inline bool IsValidState(State state) noexcept {
    switch (state) {
        case State::Normal:
        case State::Prepared:
        case State::BackedUp:
        case State::Switching:
        case State::Verifying:
        case State::Committing:
        case State::Cleaning:
        case State::PendingReboot:
        case State::RepairRequired:
        case State::Uninstalling:
        case State::UninstallPendingReboot:
            return true;
    }
    return false;
}

inline const char* StateName(State state) noexcept {
    switch (state) {
        case State::Normal: return "Normal";
        case State::Prepared: return "Prepared";
        case State::BackedUp: return "BackedUp";
        case State::Switching: return "Switching";
        case State::Verifying: return "Verifying";
        case State::Committing: return "Committing";
        case State::Cleaning: return "Cleaning";
        case State::PendingReboot: return "PendingReboot";
        case State::RepairRequired: return "RepairRequired";
        case State::Uninstalling: return "Uninstalling";
        case State::UninstallPendingReboot: return "UninstallPendingReboot";
    }
    return "";
}

inline bool ParseState(const std::string& text, State* state) noexcept {
    if (!state) return false;
    static const State all[] = {
        State::Normal, State::Prepared, State::BackedUp, State::Switching,
        State::Verifying, State::Committing, State::Cleaning,
        State::PendingReboot, State::RepairRequired, State::Uninstalling,
        State::UninstallPendingReboot,
    };
    for (State candidate : all) {
        if (text == StateName(candidate)) {
            *state = candidate;
            return true;
        }
    }
    return false;
}

inline bool IsValidOperation(Operation operation) noexcept {
    switch (operation) {
        case Operation::None:
        case Operation::Install:
        case Operation::Upgrade:
        case Operation::Repair:
        case Operation::Downgrade:
        case Operation::Uninstall:
            return true;
    }
    return false;
}

inline const char* OperationName(Operation operation) noexcept {
    switch (operation) {
        case Operation::None: return "None";
        case Operation::Install: return "Install";
        case Operation::Upgrade: return "Upgrade";
        case Operation::Repair: return "Repair";
        case Operation::Downgrade: return "Downgrade";
        case Operation::Uninstall: return "Uninstall";
    }
    return "";
}

inline bool ParseOperation(const std::string& text, Operation* operation) noexcept {
    if (!operation) return false;
    static const Operation all[] = {
        Operation::None, Operation::Install, Operation::Upgrade,
        Operation::Repair, Operation::Downgrade, Operation::Uninstall,
    };
    for (Operation candidate : all) {
        if (text == OperationName(candidate)) {
            *operation = candidate;
            return true;
        }
    }
    return false;
}

inline bool ValidateText(const std::string& value, size_t maxLength,
                         std::wstring* error, const wchar_t* field) {
    if (value.size() > maxLength || !IsValidUtf8(value)) {
        SetError(error, std::wstring(L"安装状态字段无效: ") + field);
        return false;
    }
    return true;
}

inline bool ValidateOptionalPath(const std::string& value, std::wstring* error,
                                 const wchar_t* field) {
    if (value.empty()) return true;
    if (!IsLocalAbsolutePathUtf8(value)) {
        SetError(error, std::wstring(L"安装状态路径字段无效: ") + field);
        return false;
    }
    return true;
}

inline bool ValidateRecord(const Record& record, std::wstring* error) {
    ClearError(error);
    if (!IsValidState(record.state)) {
        SetError(error, L"安装状态值无效");
        return false;
    }
    if (!IsValidOperation(record.operation)) {
        SetError(error, L"安装操作类型无效");
        return false;
    }
    if (!ValidateText(record.operation_id, 256, error, L"operation_id") ||
        !ValidateText(record.version, kMaxFieldUtf8Bytes, error, L"version") ||
        !ValidateText(record.version_id, kMaxFieldUtf8Bytes, error, L"version_id") ||
        !ValidateText(record.user_sid, kMaxFieldUtf8Bytes, error, L"user_sid") ||
        !ValidateText(record.detail, kMaxFieldUtf8Bytes, error, L"detail") ||
        !ValidateText(record.previous_version, kMaxFieldUtf8Bytes, error, L"previous_version")) {
        return false;
    }
    if (record.operation_id.empty() || record.version.empty() ||
        record.version_id.empty()) {
        SetError(error, L"安装状态缺少操作 ID、版本或版本目录 ID");
        return false;
    }
    if (!IsLocalAbsolutePathUtf8(record.install_root) ||
        !IsLocalAbsolutePathUtf8(record.install_dir) ||
        !IsLocalAbsolutePathUtf8(record.dict_dir)) {
        SetError(error, L"安装状态的安装根目录、版本目录或词库目录无效");
        return false;
    }
    if (!PathEqualsOrWithinUtf8(record.install_dir, record.install_root)) {
        SetError(error, L"版本目录不在安装根目录内");
        return false;
    }
    if (!ValidateOptionalPath(record.previous_install_root, error, L"previous_install_root") ||
        !ValidateOptionalPath(record.previous_version_dir, error, L"previous_version_dir") ||
        !ValidateOptionalPath(record.previous_dict_dir, error, L"previous_dict_dir") ||
        !ValidateOptionalPath(record.settings_backup_path, error, L"settings_backup_path") ||
        !ValidateOptionalPath(record.user_dict_backup_path, error, L"user_dict_backup_path")) {
        return false;
    }
    if (record.expected_files.size() > kMaxRecords ||
        record.replacements.size() > kMaxRecords ||
        record.pending_renames.size() > kMaxRecords) {
        SetError(error, L"安装状态记录数量超出限制");
        return false;
    }

    std::set<std::string> expectedPaths;
    for (const FileFingerprint& file : record.expected_files) {
        if (!IsLocalAbsolutePathUtf8(file.path) || !ValidateHash(file.hash)) {
            SetError(error, L"安装状态期望文件记录无效");
            return false;
        }
        if (!expectedPaths.insert(LowerAscii(file.path)).second) {
            SetError(error, L"安装状态期望文件列表包含重复路径");
            return false;
        }
    }

    std::set<std::string> originalPaths;
    for (const ReplacementRecord& replacement : record.replacements) {
        if (!IsLocalAbsolutePathUtf8(replacement.original_path) ||
            !IsLocalAbsolutePathUtf8(replacement.backup_path)) {
            SetError(error, L"安装状态文件替换记录无效");
            return false;
        }
        if (!originalPaths.insert(LowerAscii(replacement.original_path)).second) {
            SetError(error, L"安装状态文件替换列表包含重复路径");
            return false;
        }
    }

    std::set<std::string> renameTargets;
    for (const RenameRecord& rename : record.pending_renames) {
        if (!IsLocalAbsolutePathUtf8(rename.source_path) ||
            !IsLocalAbsolutePathUtf8(rename.target_path) ||
            EqualsNoCase(rename.source_path, rename.target_path)) {
            SetError(error, L"安装状态重启改名记录无效");
            return false;
        }
        if (rename.target_hash.empty() != (rename.target_size == 0) ||
            (!rename.target_hash.empty() && !ValidateHash(rename.target_hash))) {
            SetError(error, L"安装状态重启改名目标指纹无效");
            return false;
        }
        if (!renameTargets.insert(LowerAscii(rename.target_path)).second) {
            SetError(error, L"安装状态重启改名目标重复");
            return false;
        }
    }
    return true;
}

inline std::string TrimAscii(const std::string& value) {
    size_t begin = 0;
    while (begin < value.size() &&
           (value[begin] == ' ' || value[begin] == '\t' ||
            value[begin] == '\r' || value[begin] == '\n')) {
        ++begin;
    }
    size_t end = value.size();
    while (end > begin &&
           (value[end - 1] == ' ' || value[end - 1] == '\t' ||
            value[end - 1] == '\r' || value[end - 1] == '\n')) {
        --end;
    }
    return value.substr(begin, end - begin);
}

inline bool ParseIni(const std::string& text,
                     std::map<std::string, std::string>* values,
                     std::wstring* error) {
    if (!values) return false;
    values->clear();
    std::string section;
    size_t position = 0;
    size_t lineNumber = 0;
    while (position <= text.size()) {
        size_t end = text.find('\n', position);
        if (end == std::string::npos) end = text.size();
        ++lineNumber;
        std::string line = text.substr(position, end - position);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        line = TrimAscii(line);
        if (!line.empty() && line[0] != ';' && line[0] != '#') {
            if (line.front() == '[') {
                if (line.back() != ']') {
                    SetError(error, L"安装状态文件节头格式无效");
                    return false;
                }
                section = line.substr(1, line.size() - 2);
                if (section.empty() || !IsValidUtf8(section)) {
                    SetError(error, L"安装状态文件节名无效");
                    return false;
                }
            } else {
                const size_t equals = line.find('=');
                if (equals == std::string::npos || equals == 0) {
                    SetError(error, L"安装状态文件行格式无效");
                    return false;
                }
                std::string key = TrimAscii(line.substr(0, equals));
                std::string value = TrimAscii(line.substr(equals + 1));
                if (key.empty() || !IsValidUtf8(key)) {
                    SetError(error, L"安装状态文件字段名无效");
                    return false;
                }
                if (!section.empty()) key = section + "." + key;
                if (!values->emplace(std::move(key), std::move(value)).second) {
                    SetError(error, L"安装状态文件包含重复字段");
                    return false;
                }
            }
        }
        if (end == text.size()) break;
        position = end + 1;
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
    if (!decoded || HasEmbeddedNul(encoded)) return false;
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
        if (parsed > ((std::numeric_limits<uint64_t>::max)() - digit) / 10) {
            return false;
        }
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

inline bool DecodeRequired(const std::map<std::string, std::string>& values,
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

inline bool DecodeOptional(const std::map<std::string, std::string>& values,
                           const std::string& key,
                           std::string* output,
                           std::wstring* error) {
    output->clear();
    const std::string* encoded = FindValue(values, key);
    if (!encoded) return true;
    if (!DecodeValue(*encoded, output)) {
        SetError(error, L"安装状态文件字段编码损坏: " +
                           std::wstring(key.begin(), key.end()));
        return false;
    }
    return true;
}

inline bool ParseBoolField(const std::map<std::string, std::string>& values,
                           const std::string& key,
                           bool* output,
                           std::wstring* error) {
    const std::string* text = FindValue(values, key);
    if (!text || (*text != "0" && *text != "1")) {
        SetError(error, L"安装状态文件布尔字段无效: " +
                           std::wstring(key.begin(), key.end()));
        return false;
    }
    *output = (*text == "1");
    return true;
}

inline bool ParseCountField(const std::map<std::string, std::string>& values,
                            const std::string& key,
                            size_t* output,
                            std::wstring* error) {
    const std::string* text = FindValue(values, key);
    uint64_t parsed = 0;
    if (!text || !ParseUInt64(*text, &parsed) || parsed > kMaxRecords) {
        SetError(error, L"安装状态文件记录数量无效: " +
                           std::wstring(key.begin(), key.end()));
        return false;
    }
    *output = static_cast<size_t>(parsed);
    return true;
}

inline std::string BuildStateFile(const Record& record) {
    std::string output;
    output.reserve(1024 + record.expected_files.size() * 128 +
                   record.replacements.size() * 128 +
                   record.pending_renames.size() * 160);
    const auto appendLine = [&](const char* key, const std::string& value) {
        output += key;
        output.push_back('=');
        output += EncodeValue(value);
        output.push_back('\n');
    };
    const auto appendBool = [&](const char* key, bool value) {
        appendLine(key, value ? "1" : "0");
    };

    output += "[install]\n";
    appendLine("signature", "PinyinIME-install-state");
    appendLine("format", "2");
    appendLine("state", StateName(record.state));
    appendLine("operation", OperationName(record.operation));
    appendLine("operation_id", record.operation_id);
    appendLine("version", record.version);
    appendLine("version_id", record.version_id);
    appendLine("install_root", record.install_root);
    appendLine("install_dir", record.install_dir);
    appendLine("dict_dir", record.dict_dir);
    appendLine("user_sid", record.user_sid);
    appendBool("preserve_user_data", record.preserve_user_data);
    appendBool("user_data_modified_by_target", record.user_data_modified_by_target);
    appendBool("old_service_task_disabled", record.old_service_task_disabled);
    appendBool("create_start_menu", record.create_start_menu);
    appendBool("create_desktop", record.create_desktop);
    appendBool("user_context_applied", record.user_context_applied);
    appendLine("detail", record.detail);
    appendLine("previous_version", record.previous_version);
    appendLine("previous_install_root", record.previous_install_root);
    appendLine("previous_version_dir", record.previous_version_dir);
    appendLine("previous_dict_dir", record.previous_dict_dir);
    appendBool("previous_flat_layout", record.previous_flat_layout);
    appendLine("settings_backup_path", record.settings_backup_path);
    appendLine("user_dict_backup_path", record.user_dict_backup_path);
    appendLine("expected_count", std::to_string(record.expected_files.size()));
    appendLine("replacement_count", std::to_string(record.replacements.size()));
    appendLine("rename_count", std::to_string(record.pending_renames.size()));

    for (size_t i = 0; i < record.expected_files.size(); ++i) {
        const FileFingerprint& file = record.expected_files[i];
        output += "\n[expected." + std::to_string(i) + "]\n";
        appendLine("path", file.path);
        appendLine("size", std::to_string(file.size));
        appendLine("hash", file.hash);
    }
    for (size_t i = 0; i < record.replacements.size(); ++i) {
        const ReplacementRecord& replacement = record.replacements[i];
        output += "\n[replacement." + std::to_string(i) + "]\n";
        appendLine("original_path", replacement.original_path);
        appendLine("backup_path", replacement.backup_path);
    }
    for (size_t i = 0; i < record.pending_renames.size(); ++i) {
        const RenameRecord& rename = record.pending_renames[i];
        output += "\n[rename." + std::to_string(i) + "]\n";
        appendLine("source_path", rename.source_path);
        appendLine("target_path", rename.target_path);
        appendLine("target_size", std::to_string(rename.target_size));
        appendLine("target_hash", rename.target_hash);
    }
    return output;
}

inline bool ReadFileBytes(const std::wstring& path,
                          std::string* bytes,
                          std::wstring* error) {
    if (!bytes) return false;
    bytes->clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (error) {
            *error = L"无法打开安装状态文件: " + FormatWindowsError(code);
        }
        return false;
    }
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<uint64_t>(size.QuadPart) > kMaxStateFileBytes) {
        CloseHandle(file);
        SetError(error, L"安装状态文件大小超出限制");
        return false;
    }
    bytes->resize(static_cast<size_t>(size.QuadPart));
    size_t total = 0;
    while (total < bytes->size()) {
        DWORD read = 0;
        const DWORD chunk = static_cast<DWORD>(
            (std::min<size_t>)(bytes->size() - total, kReadChunkBytes));
        if (!ReadFile(file, bytes->data() + total, chunk, &read, nullptr) ||
            read == 0) {
            const DWORD code = GetLastError();
            CloseHandle(file);
            SetError(error, L"读取安装状态文件失败: " + FormatWindowsError(code));
            return false;
        }
        total += read;
    }
    CloseHandle(file);
    return true;
}

inline bool WriteAll(HANDLE file, const std::string& bytes) {
    size_t total = 0;
    while (total < bytes.size()) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(
            (std::min<size_t>)(bytes.size() - total, kReadChunkBytes));
        if (!WriteFile(file, bytes.data() + total, chunk, &written, nullptr) ||
            written == 0) {
            return false;
        }
        total += written;
    }
    return true;
}

inline bool SaveImpl(const Record& record,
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
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH,
                           nullptr);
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

inline bool LoadImpl(const std::wstring& path,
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
    if (!signature || *signature != "PinyinIME-install-state" || !format) {
        SetError(error, L"安装状态文件签名或格式版本无效");
        return false;
    }
    if (*format != "2") {
        SetError(error, L"安装状态格式版本不受支持（仅支持格式 2）");
        return false;
    }

    Record parsed;
    std::string stateText;
    std::string operationText;
    if (!DecodeRequired(values, "install.state", &stateText, error) ||
        !ParseState(stateText, &parsed.state)) {
        SetError(error, L"安装状态文件中的 State 无效");
        return false;
    }
    if (!DecodeRequired(values, "install.operation", &operationText, error) ||
        !ParseOperation(operationText, &parsed.operation)) {
        SetError(error, L"安装状态文件中的 Operation 无效");
        return false;
    }
    if (!DecodeRequired(values, "install.operation_id", &parsed.operation_id, error) ||
        !DecodeRequired(values, "install.version", &parsed.version, error) ||
        !DecodeRequired(values, "install.version_id", &parsed.version_id, error) ||
        !DecodeRequired(values, "install.install_root", &parsed.install_root, error) ||
        !DecodeRequired(values, "install.install_dir", &parsed.install_dir, error) ||
        !DecodeRequired(values, "install.dict_dir", &parsed.dict_dir, error) ||
        !DecodeRequired(values, "install.user_sid", &parsed.user_sid, error) ||
        !DecodeRequired(values, "install.detail", &parsed.detail, error) ||
        !DecodeOptional(values, "install.previous_version", &parsed.previous_version, error) ||
        !DecodeOptional(values, "install.previous_install_root", &parsed.previous_install_root, error) ||
        !DecodeOptional(values, "install.previous_version_dir", &parsed.previous_version_dir, error) ||
        !DecodeOptional(values, "install.previous_dict_dir", &parsed.previous_dict_dir, error) ||
        !DecodeOptional(values, "install.settings_backup_path", &parsed.settings_backup_path, error) ||
        !DecodeOptional(values, "install.user_dict_backup_path", &parsed.user_dict_backup_path, error)) {
        return false;
    }
    if (!ParseBoolField(values, "install.preserve_user_data",
                        &parsed.preserve_user_data, error) ||
        !ParseBoolField(values, "install.user_data_modified_by_target",
                        &parsed.user_data_modified_by_target, error) ||
        !ParseBoolField(values, "install.old_service_task_disabled",
                        &parsed.old_service_task_disabled, error) ||
        !ParseBoolField(values, "install.create_start_menu",
                        &parsed.create_start_menu, error) ||
        !ParseBoolField(values, "install.create_desktop",
                        &parsed.create_desktop, error) ||
        !ParseBoolField(values, "install.user_context_applied",
                        &parsed.user_context_applied, error) ||
        !ParseBoolField(values, "install.previous_flat_layout",
                        &parsed.previous_flat_layout, error)) {
        return false;
    }

    size_t expectedCount = 0;
    size_t replacementCount = 0;
    size_t renameCount = 0;
    if (!ParseCountField(values, "install.expected_count", &expectedCount, error) ||
        !ParseCountField(values, "install.replacement_count", &replacementCount, error) ||
        !ParseCountField(values, "install.rename_count", &renameCount, error)) {
        return false;
    }

    try {
        parsed.expected_files.reserve(expectedCount);
        for (size_t i = 0; i < expectedCount; ++i) {
            const std::string prefix = "expected." + std::to_string(i) + ".";
            FileFingerprint file;
            if (!DecodeRequired(values, prefix + "path", &file.path, error)) return false;
            const std::string* sizeText = FindValue(values, prefix + "size");
            if (!sizeText || !ParseUInt64(*sizeText, &file.size)) {
                SetError(error, L"安装状态文件中的期望文件大小无效");
                return false;
            }
            if (!DecodeRequired(values, prefix + "hash", &file.hash, error)) return false;
            parsed.expected_files.push_back(std::move(file));
        }

        parsed.replacements.reserve(replacementCount);
        for (size_t i = 0; i < replacementCount; ++i) {
            const std::string prefix = "replacement." + std::to_string(i) + ".";
            ReplacementRecord replacement;
            if (!DecodeRequired(values, prefix + "original_path",
                                &replacement.original_path, error) ||
                !DecodeRequired(values, prefix + "backup_path",
                                &replacement.backup_path, error)) {
                return false;
            }
            parsed.replacements.push_back(std::move(replacement));
        }

        parsed.pending_renames.reserve(renameCount);
        for (size_t i = 0; i < renameCount; ++i) {
            const std::string prefix = "rename." + std::to_string(i) + ".";
            RenameRecord rename;
            if (!DecodeRequired(values, prefix + "source_path",
                                &rename.source_path, error) ||
                !DecodeRequired(values, prefix + "target_path",
                                &rename.target_path, error)) {
                return false;
            }
            const std::string* sizeText = FindValue(values, prefix + "target_size");
            if (!sizeText || !ParseUInt64(*sizeText, &rename.target_size)) {
                SetError(error, L"安装状态文件中的改名目标大小无效");
                return false;
            }
            if (!DecodeOptional(values, prefix + "target_hash",
                                &rename.target_hash, error)) {
                return false;
            }
            parsed.pending_renames.push_back(std::move(rename));
        }
    } catch (...) {
        SetError(error, L"无法分配安装状态记录");
        return false;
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

inline bool ComputeFileFingerprintImpl(const std::wstring& path,
                                       FileFingerprint* output,
                                       std::wstring* error) {
    if (!output) {
        SetError(error, L"文件指纹输出参数为空");
        return false;
    }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        SetError(error, L"无法打开文件: " + FormatWindowsError(GetLastError()));
        return false;
    }
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0) {
        const DWORD code = GetLastError();
        CloseHandle(file);
        SetError(error, L"无法读取文件大小: " + FormatWindowsError(code));
        return false;
    }
    uint64_t hash = kFnv1a64OffsetBasis;
    std::vector<unsigned char> buffer(kReadChunkBytes);
    uint64_t total = 0;
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()),
                      &read, nullptr)) {
            const DWORD code = GetLastError();
            CloseHandle(file);
            SetError(error, L"读取文件失败: " + FormatWindowsError(code));
            return false;
        }
        if (read == 0) break;
        for (DWORD i = 0; i < read; ++i) {
            hash ^= buffer[i];
            hash *= kFnv1a64Prime;
        }
        total += read;
        if (total > static_cast<uint64_t>(size.QuadPart)) {
            CloseHandle(file);
            SetError(error, L"文件在计算指纹期间发生变化");
            return false;
        }
    }
    CloseHandle(file);
    if (total != static_cast<uint64_t>(size.QuadPart)) {
        SetError(error, L"文件在计算指纹期间发生变化");
        return false;
    }
    output->size = total;
    output->hash = FormatFnv1a64(hash);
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

}  // namespace detail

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

inline std::wstring StatePathForRoot(const std::wstring& installRoot) noexcept {
    try {
        if (installRoot.empty()) return {};
        return detail::JoinPath(installRoot, L"maintenance\\install-state");
    } catch (...) {
        return {};
    }
}

inline std::wstring LegacyProgramDataPath() noexcept {
    try {
        std::wstring root = detail::GetEnvironmentPath(L"ProgramData");
        if (root.empty()) root = L"C:\\ProgramData";
        return detail::JoinPath(root, L"PinyinIME\\install-state.ini");
    } catch (...) {
        return {};
    }
}

inline std::wstring DefaultPath() noexcept {
    try {
        std::wstring root = detail::GetEnvironmentPath(L"ProgramW6432");
        if (root.empty()) root = detail::GetEnvironmentPath(L"ProgramFiles");
        if (root.empty()) root = L"C:\\Program Files";
        return StatePathForRoot(detail::JoinPath(root, L"PinyinIME"));
    } catch (...) {
        return {};
    }
}

inline bool ComputeFileFingerprint(
        const std::wstring& path,
        FileFingerprint* output,
        std::wstring* error = nullptr) noexcept {
    try {
        return detail::ComputeFileFingerprintImpl(path, output, error);
    } catch (...) {
        detail::SetError(error, L"计算文件指纹时发生内存或未知错误");
        return false;
    }
}

inline bool Save(const Record& record,
                 const std::wstring& path = DefaultPath(),
                 std::wstring* error = nullptr) noexcept {
    try {
        return detail::SaveImpl(record, path, error);
    } catch (...) {
        detail::SetError(error, L"保存安装状态时发生内存或未知错误");
        return false;
    }
}

inline bool Load(Record* record,
                 const std::wstring& path = DefaultPath(),
                 std::wstring* error = nullptr) noexcept {
    try {
        return detail::LoadImpl(path, record, error);
    } catch (...) {
        detail::SetError(error, L"读取安装状态时发生内存或未知错误");
        return false;
    }
}

inline bool Remove(const std::wstring& path = DefaultPath(),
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
            if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
                return true;
            }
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
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            return true;
        }
        detail::SetError(error, L"删除安装状态文件失败\r\n" +
                                   detail::FormatWindowsError(code));
        return false;
    } catch (...) {
        detail::SetError(error, L"删除安装状态时发生内存或未知错误");
        return false;
    }
}

inline bool VerifyFiles(const Record& record,
                        std::wstring* error = nullptr) noexcept {
    try {
        if (!detail::ValidateRecord(record, error)) return false;
        for (const FileFingerprint& expected : record.expected_files) {
            std::wstring widePath;
            if (!detail::Utf8ToWide(expected.path, &widePath)) {
                detail::SetError(error, L"无法转换期望文件路径编码");
                return false;
            }
            FileFingerprint actual;
            std::wstring fileError;
            if (!detail::ComputeFileFingerprintImpl(widePath, &actual, &fileError)) {
                detail::SetError(error, L"校验安装文件失败: " +
                    std::wstring(expected.path.begin(), expected.path.end()) +
                    L"\r\n" + fileError);
                return false;
            }
            if (actual.size != expected.size ||
                !detail::HashesEqual(actual.hash, expected.hash)) {
                detail::SetError(error, L"安装文件大小或指纹不匹配: " +
                    std::wstring(expected.path.begin(), expected.path.end()));
                return false;
            }
        }
        detail::ClearError(error);
        return true;
    } catch (...) {
        detail::SetError(error, L"校验安装文件时发生内存或未知错误");
        return false;
    }
}

// After a reboot, each staged source should have disappeared and its target
// should match the recorded fingerprint. When all items satisfy this, the
// pending rename phase has been applied by Windows.
inline bool VerifyPendingRenamesApplied(const Record& record,
                                        bool* all_applied,
                                        std::wstring* error = nullptr) noexcept {
    try {
        if (!all_applied) return false;
        *all_applied = false;
        if (!detail::ValidateRecord(record, error)) return false;
        for (const RenameRecord& rename : record.pending_renames) {
            std::wstring source;
            std::wstring target;
            if (!detail::Utf8ToWide(rename.source_path, &source) ||
                !detail::Utf8ToWide(rename.target_path, &target)) {
                detail::SetError(error, L"无法转换待改名路径编码");
                return false;
            }
            if (GetFileAttributesW(source.c_str()) != INVALID_FILE_ATTRIBUTES) {
                detail::ClearError(error);
                return true;
            }
            FileFingerprint actual;
            std::wstring fileError;
            if (!detail::ComputeFileFingerprintImpl(target, &actual, &fileError)) {
                detail::SetError(error, L"重启后目标文件校验失败: " +
                    std::wstring(rename.target_path.begin(), rename.target_path.end()) +
                    L"\r\n" + fileError);
                return false;
            }
            if (!rename.target_hash.empty() &&
                (actual.size != rename.target_size ||
                 !detail::HashesEqual(actual.hash, rename.target_hash))) {
                detail::SetError(error, L"重启后目标文件指纹不匹配: " +
                    std::wstring(rename.target_path.begin(), rename.target_path.end()));
                return false;
            }
        }
        *all_applied = true;
        detail::ClearError(error);
        return true;
    } catch (...) {
        detail::SetError(error, L"校验重启后改名结果时发生内存或未知错误");
        return false;
    }
}

}  // namespace install_state
