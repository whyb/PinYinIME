#pragma once
// shared/dictionary_manifest.h — immutable dictionary generations and integrity checks.
//
// A dictionary set is compiled into a private staging directory, validated, and
// then moved as a complete directory to <ProgramData>\PinyinIME\dicts\<generation>.
// The root .dict-manifest is the single atomic commit pointer. A service that
// already mapped an older generation can keep using it safely while a newer
// generation is published; no mapped dict.bin is ever overwritten in place.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "dict_binary.h"
#include "dictionary_build.h"
#include "hot_dict.h"
#include "mixed_index.h"
#include "runtime_paths.h"
#include "professional_dictionaries.h"

namespace pinyin_dict {

inline constexpr wchar_t kVersionFileName[] = L".dict-version";
inline constexpr wchar_t kManifestFileName[] = L".dict-manifest";
inline constexpr wchar_t kGenerationsDirectoryName[] = L"dicts";
inline constexpr char kManifestSignature[] = "PinyinIME-dict-manifest";
inline constexpr uint32_t kManifestFormat = 4;

inline constexpr const wchar_t* kCoreGeneratedFiles[] = {
    L"dict.bin",
    L"dict_hotwords.bin",
    L"dict_mixed.bin",
    L"en_dict.bin",
    L"cn_en.bin",
    L"cn_en_double_pinyin.bin",
    L"cn_en_flypy.bin",
    L"cn_en_mspy.bin",
    L"cn_en_sogou.bin",
    L"cn_en_abc.bin",
    L"cn_en_jiajia.bin",
    L"cn_en_ziguang.bin"
};
inline constexpr size_t kCoreGeneratedFileCount =
    sizeof(kCoreGeneratedFiles) / sizeof(kCoreGeneratedFiles[0]);
inline constexpr size_t kGeneratedFileCount =
    kCoreGeneratedFileCount + kProfessionalDictionaryCount;

inline std::wstring GeneratedFileName(size_t index) {
    if (index < kCoreGeneratedFileCount) return kCoreGeneratedFiles[index];
    const size_t professionalIndex = index - kCoreGeneratedFileCount;
    if (professionalIndex >= kProfessionalDictionaryCount) return {};
    return std::wstring(L"professional/") +
           kProfessionalDictionaries[professionalIndex].compiledFileName;
}

inline void SetError(std::wstring* error, const std::wstring& message) {
    if (error) *error = message;
}

inline std::wstring FormatWin32Error(DWORD code) {
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring result;
    if (length > 0 && buffer) {
        result.assign(buffer, length);
        while (!result.empty() &&
               (result.back() == L'\r' || result.back() == L'\n' ||
                result.back() == L' ' || result.back() == L'\t')) {
            result.pop_back();
        }
    } else {
        result = L"Win32 error " + std::to_wstring(code);
    }
    if (buffer) LocalFree(buffer);
    return result;
}

inline std::string Hex64(uint64_t value) {
    static const char kHex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<size_t>(i)] = kHex[value & 0xFu];
        value >>= 4;
    }
    return out;
}

inline bool ParseUint64(const std::string& text, uint64_t* value) {
    if (!value || text.empty()) return false;
    uint64_t result = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return false;
        const uint64_t digit = static_cast<uint64_t>(ch - '0');
        if (result > (UINT64_MAX - digit) / 10) return false;
        result = result * 10 + digit;
    }
    *value = result;
    return true;
}

inline std::string TrimAscii(std::string value) {
    while (!value.empty() &&
           (value.back() == '\r' || value.back() == '\n' ||
            value.back() == ' ' || value.back() == '\t')) {
        value.pop_back();
    }
    size_t first = 0;
    while (first < value.size() &&
           (value[first] == ' ' || value[first] == '\t')) {
        ++first;
    }
    return first == 0 ? value : value.substr(first);
}

inline bool IsSafeGenerationName(const std::string& name) {
    if (name.empty() || name.size() > 128 || name == "." || name == "..") {
        return false;
    }
    for (unsigned char ch : name) {
        const bool allowed = (ch >= '0' && ch <= '9') ||
                             (ch >= 'A' && ch <= 'Z') ||
                             (ch >= 'a' && ch <= 'z') ||
                             ch == '.' || ch == '-' || ch == '_';
        if (!allowed) return false;
    }
    return true;
}

inline std::wstring VersionPath(const std::wstring& directory) {
    return pinyin_paths::JoinPath(directory, kVersionFileName);
}

inline std::wstring ManifestPath(const std::wstring& directory) {
    return pinyin_paths::JoinPath(directory, kManifestFileName);
}

inline std::wstring GenerationsRoot(const std::wstring& directory) {
    return pinyin_paths::JoinPath(directory, kGenerationsDirectoryName);
}

inline std::wstring GenerationPath(const std::wstring& directory,
                                   const std::wstring& generation) {
    return pinyin_paths::JoinPath(GenerationsRoot(directory), generation);
}

inline bool ReadSmallFile(const std::wstring& path, std::string* text,
                          DWORD* errorOut = nullptr, size_t maxBytes = 128 * 1024) {
    if (text) text->clear();
    DWORD lastError = ERROR_SUCCESS;
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        lastError = GetLastError();
        if (errorOut) *errorOut = lastError;
        return false;
    }
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<uint64_t>(size.QuadPart) > maxBytes) {
        lastError = GetLastError();
        if (lastError == ERROR_SUCCESS) lastError = ERROR_FILE_INVALID;
        CloseHandle(file);
        if (errorOut) *errorOut = lastError;
        return false;
    }
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    size_t total = 0;
    while (total < bytes.size()) {
        DWORD read = 0;
        const DWORD chunk = static_cast<DWORD>((std::min)(
            bytes.size() - total, static_cast<size_t>(65536)));
        if (!ReadFile(file, bytes.data() + total, chunk, &read, nullptr) ||
            read == 0) {
            lastError = GetLastError();
            if (lastError == ERROR_SUCCESS) lastError = ERROR_READ_FAULT;
            CloseHandle(file);
            if (errorOut) *errorOut = lastError;
            return false;
        }
        total += read;
    }
    CloseHandle(file);
    if (text) *text = std::move(bytes);
    if (errorOut) *errorOut = ERROR_SUCCESS;
    return true;
}

inline bool ComputeFileFingerprint(const std::wstring& path, uint64_t* size,
                                   std::string* hash, std::wstring* error = nullptr) {
    if (size) *size = 0;
    if (hash) hash->clear();
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        SetError(error, L"cannot open " + path + L": " +
                            FormatWin32Error(GetLastError()));
        return false;
    }
    LARGE_INTEGER fileSize = {};
    if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart < 0) {
        const DWORD code = GetLastError();
        CloseHandle(file);
        SetError(error, L"cannot size " + path + L": " + FormatWin32Error(code));
        return false;
    }
    uint64_t fnv = 14695981039346656037ull;
    std::vector<uint8_t> buffer(64 * 1024);
    uint64_t total = 0;
    while (total < static_cast<uint64_t>(fileSize.QuadPart)) {
        const DWORD wanted = static_cast<DWORD>((std::min)(
            static_cast<uint64_t>(buffer.size()),
            static_cast<uint64_t>(fileSize.QuadPart) - total));
        DWORD read = 0;
        if (!ReadFile(file, buffer.data(), wanted, &read, nullptr)) {
            const DWORD code = GetLastError();
            CloseHandle(file);
            SetError(error, L"cannot read " + path + L": " + FormatWin32Error(code));
            return false;
        }
        if (read == 0) {
            CloseHandle(file);
            SetError(error, L"unexpected EOF while hashing " + path);
            return false;
        }
        for (DWORD i = 0; i < read; ++i) {
            fnv ^= buffer[i];
            fnv *= 1099511628211ull;
        }
        total += read;
    }
    CloseHandle(file);
    if (size) *size = total;
    if (hash) *hash = Hex64(fnv);
    return true;
}

inline bool WriteTextAtomic(const std::wstring& path, const std::string& text,
                            std::wstring* error = nullptr) {
    const std::wstring temp = path + L".tmp-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64());
    HANDLE file = CreateFileW(
        temp.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        SetError(error, L"cannot create " + temp + L": " +
                            FormatWin32Error(GetLastError()));
        return false;
    }
    size_t total = 0;
    while (total < text.size()) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>((std::min)(
            text.size() - total, static_cast<size_t>(65536)));
        if (!WriteFile(file, text.data() + total, chunk, &written, nullptr) ||
            written == 0) {
            const DWORD code = GetLastError();
            CloseHandle(file);
            DeleteFileW(temp.c_str());
            SetError(error, L"cannot write " + temp + L": " + FormatWin32Error(code));
            return false;
        }
        total += written;
    }
    if (!FlushFileBuffers(file)) {
        const DWORD code = GetLastError();
        CloseHandle(file);
        DeleteFileW(temp.c_str());
        SetError(error, L"cannot flush " + temp + L": " + FormatWin32Error(code));
        return false;
    }
    CloseHandle(file);
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    bool moved = false;
    DWORD lastError = ERROR_SUCCESS;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (MoveFileExW(temp.c_str(), path.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            moved = true;
            break;
        }
        lastError = GetLastError();
        if (lastError != ERROR_SHARING_VIOLATION &&
            lastError != ERROR_LOCK_VIOLATION &&
            lastError != ERROR_ACCESS_DENIED) {
            break;
        }
        Sleep(50);
    }
    if (!moved) {
        DeleteFileW(temp.c_str());
        SetError(error, L"cannot publish " + path + L": " +
                            FormatWin32Error(lastError));
        return false;
    }
    return true;
}

inline bool ValidateMixedIndexFile(const std::wstring& mixedPath,
                                   const std::wstring& dictPath,
                                   std::wstring* error = nullptr) {
    auto map_readonly = [](const std::wstring& path, HANDLE* fileOut,
                           HANDLE* mappingOut, void** viewOut,
                           uint64_t* sizeOut) -> bool {
        *fileOut = INVALID_HANDLE_VALUE;
        *mappingOut = nullptr;
        *viewOut = nullptr;
        *sizeOut = 0;
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        *fileOut = file;
        LARGE_INTEGER size = {};
        if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
            static_cast<uint64_t>(size.QuadPart) > (std::numeric_limits<size_t>::max)()) {
            return false;
        }
        HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping) return false;
        *mappingOut = mapping;
        void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        if (!view) return false;
        *viewOut = view;
        *sizeOut = static_cast<uint64_t>(size.QuadPart);
        return true;
    };

    HANDLE mixedFile = INVALID_HANDLE_VALUE;
    HANDLE mixedMapping = nullptr;
    HANDLE dictFile = INVALID_HANDLE_VALUE;
    HANDLE dictMapping = nullptr;
    void* mixedView = nullptr;
    void* dictView = nullptr;
    uint64_t mixedSize = 0;
    uint64_t dictSize = 0;

    bool ok = map_readonly(mixedPath, &mixedFile, &mixedMapping, &mixedView, &mixedSize) &&
              map_readonly(dictPath, &dictFile, &dictMapping, &dictView, &dictSize);
    if (!ok) {
        SetError(error, L"cannot map mixed index or source dict.bin for validation");
    } else {
        pinyin_mixed::MixedIndexReader reader;
        std::string mixedError;
        ok = reader.attach(mixedView, static_cast<size_t>(mixedSize),
                           dictView, static_cast<size_t>(dictSize), &mixedError);
        if (!ok) {
            std::wstring message = L"invalid mixed index: ";
            message.append(mixedError.begin(), mixedError.end());
            SetError(error, message);
        }
    }

    if (mixedView) UnmapViewOfFile(mixedView);
    if (dictView) UnmapViewOfFile(dictView);
    if (mixedMapping) CloseHandle(mixedMapping);
    if (dictMapping) CloseHandle(dictMapping);
    if (mixedFile != INVALID_HANDLE_VALUE) CloseHandle(mixedFile);
    if (dictFile != INVALID_HANDLE_VALUE) CloseHandle(dictFile);
    return ok;
}
inline bool ValidateStagedDictionary(const std::wstring& path,
                                     const std::wstring& name,
                                     std::wstring* error = nullptr) {
    const bool hotwords = _wcsicmp(name.c_str(), L"dict_hotwords.bin") == 0;
    const bool mixedIndex = _wcsicmp(name.c_str(), L"dict_mixed.bin") == 0;
    uint64_t size = 0;
    std::string hash;
    if (!ComputeFileFingerprint(path, &size, &hash, error)) return false;
    if (size == 0) {
        SetError(error, L"generated dictionary is empty: " + name);
        return false;
    }
    if (hotwords) {
        std::string bytes;
        DWORD readError = ERROR_SUCCESS;
        if (!ReadSmallFile(path, &bytes, &readError, 64 * 1024 * 1024)) {
            SetError(error, L"cannot read hotword cache " + name + L": " +
                                FormatWin32Error(readError));
            return false;
        }
        HotWordCache cache;
        if (!cache.loadBytes(bytes.data(), bytes.size()) || !cache.isLoaded()) {
            SetError(error, L"invalid hotword cache: " + name);
            return false;
        }
        return true;
    }
    if (mixedIndex) {
        const size_t slash = path.find_last_of(L"\\/");
        const std::wstring dictPath = slash == std::wstring::npos
            ? std::wstring(L"dict.bin")
            : path.substr(0, slash + 1) + L"dict.bin";
        return ValidateMixedIndexFile(path, dictPath, error);
    }

    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        SetError(error, L"cannot open generated dictionary " + name + L": " +
                            FormatWin32Error(GetLastError()));
        return false;
    }
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping) {
        SetError(error, L"cannot map generated dictionary " + name + L": " +
                            FormatWin32Error(GetLastError()));
        return false;
    }
    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(mapping);
    if (!view) {
        SetError(error, L"cannot view generated dictionary " + name + L": " +
                            FormatWin32Error(GetLastError()));
        return false;
    }
    BinaryDictReader reader;
    const bool attached = reader.attach(view);
    const size_t entries = attached ? reader.entryCount() : 0;
    UnmapViewOfFile(view);
    if (!attached || entries == 0) {
        SetError(error, L"inline dictionary validation failed: " + name);
        return false;
    }
    return true;
}

inline bool ValidateStagedDictionarySet(const std::wstring& stagingDir,
                                        std::wstring* error = nullptr) {
    for (size_t i = 0; i < kGeneratedFileCount; ++i) {
        const std::wstring name = GeneratedFileName(i);
        const std::wstring path = pinyin_paths::JoinPath(stagingDir, name);
        if (!ValidateStagedDictionary(path, name, error)) return false;
    }
    return true;
}

inline bool BuildManifestText(const std::wstring& directory,
                              const std::wstring& stamp,
                              const std::wstring& generation,
                              std::string* manifest,
                              std::wstring* error = nullptr) {
    if (!manifest) return false;
    const std::string generationUtf8 = pinyin_paths::Utf8FromWide(generation);
    if (!IsSafeGenerationName(generationUtf8)) {
        SetError(error, L"dictionary generation name is invalid");
        return false;
    }
    manifest->clear();
    std::string output;
    output += "signature=";
    output += kManifestSignature;
    output += "\nformat=" + std::to_string(kManifestFormat) + "\n";
    output += "stamp=" + pinyin_paths::Utf8FromWide(stamp) + "\n";
    output += "generation=" + generationUtf8 + "\n";
    for (size_t i = 0; i < kGeneratedFileCount; ++i) {
        const std::wstring name = GeneratedFileName(i);
        const std::wstring path = pinyin_paths::JoinPath(directory, name);
        uint64_t size = 0;
        std::string hash;
        if (!ComputeFileFingerprint(path, &size, &hash, error)) return false;
        if (size == 0) {
            SetError(error, L"dictionary artifact is empty: " + name);
            return false;
        }
        output += "file=";
        output += pinyin_paths::Utf8FromWide(name);
        output += "|" + std::to_string(size) + "|" + hash + "\n";
    }
    *manifest = std::move(output);
    return true;
}

struct ManifestFile {
    uint64_t size = 0;
    std::string hash;
};

inline bool ParseManifest(const std::string& text,
                          const std::wstring& expectedStamp,
                          std::wstring* generationOut,
                          std::vector<ManifestFile>* files,
                          std::wstring* error = nullptr) {
    if (!files || !generationOut) return false;
    files->assign(kGeneratedFileCount, {});
    generationOut->clear();
    std::vector<bool> seen(kGeneratedFileCount, false);
    bool sawSignature = false;
    bool sawFormat = false;
    bool sawStamp = false;
    bool sawGeneration = false;
    const std::string expectedStampUtf8 = pinyin_paths::Utf8FromWide(expectedStamp);

    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = TrimAscii(text.substr(start, end - start));
        start = end + 1;
        if (line.empty()) continue;

        if (line.rfind("signature=", 0) == 0) {
            if (line != std::string("signature=") + kManifestSignature) {
                SetError(error, L"dictionary manifest signature mismatch");
                return false;
            }
            sawSignature = true;
            continue;
        }
        if (line.rfind("format=", 0) == 0) {
            if (line != "format=" + std::to_string(kManifestFormat)) {
                SetError(error, L"dictionary manifest format mismatch");
                return false;
            }
            sawFormat = true;
            continue;
        }
        if (line.rfind("stamp=", 0) == 0) {
            if (line.substr(6) != expectedStampUtf8) {
                SetError(error, L"dictionary manifest stamp mismatch");
                return false;
            }
            sawStamp = true;
            continue;
        }
        if (line.rfind("generation=", 0) == 0) {
            const std::string generation = line.substr(11);
            if (!IsSafeGenerationName(generation)) {
                SetError(error, L"dictionary manifest generation is invalid");
                return false;
            }
            *generationOut = std::wstring(generation.begin(), generation.end());
            sawGeneration = true;
            continue;
        }
        if (line.rfind("file=", 0) != 0) {
            SetError(error, L"dictionary manifest contains an unknown field");
            return false;
        }
        const std::string body = line.substr(5);
        const size_t sep1 = body.find('|');
        const size_t sep2 = sep1 == std::string::npos
            ? std::string::npos : body.find('|', sep1 + 1);
        if (sep1 == std::string::npos || sep2 == std::string::npos) {
            SetError(error, L"dictionary manifest file entry is malformed");
            return false;
        }
        const std::string name = body.substr(0, sep1);
        uint64_t size = 0;
        if (!ParseUint64(body.substr(sep1 + 1, sep2 - sep1 - 1), &size)) {
            SetError(error, L"dictionary manifest file size is invalid");
            return false;
        }
        const std::string hash = body.substr(sep2 + 1);
        if (hash.size() != 16) {
            SetError(error, L"dictionary manifest file hash is invalid");
            return false;
        }
        size_t index = kGeneratedFileCount;
        for (size_t i = 0; i < kGeneratedFileCount; ++i) {
            if (name == pinyin_paths::Utf8FromWide(GeneratedFileName(i))) {
                index = i;
                break;
            }
        }
        if (index == kGeneratedFileCount) {
            SetError(error, L"dictionary manifest contains an unexpected file: " +
                                std::wstring(name.begin(), name.end()));
            return false;
        }
        if (seen[index]) {
            SetError(error, L"dictionary manifest contains a duplicate file entry");
            return false;
        }
        seen[index] = true;
        (*files)[index] = {size, hash};
    }

    if (!sawSignature || !sawFormat || !sawStamp || !sawGeneration) {
        SetError(error, L"dictionary manifest is incomplete");
        return false;
    }
    for (bool present : seen) {
        if (!present) {
            SetError(error, L"dictionary manifest is missing required artifacts");
            return false;
        }
    }
    return true;
}

inline bool VerifyManifest(const std::wstring& dataDir,
                           const std::wstring& expectedStamp,
                           std::wstring* generationOut,
                           std::wstring* error = nullptr) {
    std::string text;
    DWORD readError = ERROR_SUCCESS;
    if (!ReadSmallFile(ManifestPath(dataDir), &text, &readError)) {
        SetError(error, L"dictionary manifest not found or unreadable: " +
                            FormatWin32Error(readError));
        return false;
    }
    std::wstring generation;
    std::vector<ManifestFile> expected;
    if (!ParseManifest(text, expectedStamp, &generation, &expected, error)) {
        return false;
    }
    const std::wstring generationDir = GenerationPath(dataDir, generation);
    for (size_t i = 0; i < kGeneratedFileCount; ++i) {
        const std::wstring name = GeneratedFileName(i);
        const std::wstring path = pinyin_paths::JoinPath(generationDir, name);
        uint64_t actualSize = 0;
        std::string actualHash;
        if (!ComputeFileFingerprint(path, &actualSize, &actualHash, error)) {
            return false;
        }
        if (actualSize != expected[i].size ||
            actualHash != expected[i].hash) {
            SetError(error, L"dictionary artifact mismatch: " + name);
            return false;
        }
    }
    if (generationOut) *generationOut = generation;
    return true;
}

inline bool VerifyManifestCore(const std::wstring& dataDir,
                               const std::wstring& expectedStamp,
                               std::wstring* generationOut,
                               bool* mixedOkOut,
                               std::wstring* error = nullptr) {
    if (mixedOkOut) *mixedOkOut = false;
    if (generationOut) generationOut->clear();
    std::string text;
    DWORD readError = ERROR_SUCCESS;
    if (!ReadSmallFile(ManifestPath(dataDir), &text, &readError)) {
        SetError(error, L"dictionary manifest not found or unreadable: " +
                            FormatWin32Error(readError));
        return false;
    }
    std::wstring generation;
    std::vector<ManifestFile> expected;
    if (!ParseManifest(text, expectedStamp, &generation, &expected, error)) {
        return false;
    }
    const std::wstring generationDir = GenerationPath(dataDir, generation);
    bool mixedOk = true;
    for (size_t i = 0; i < kGeneratedFileCount; ++i) {
        const std::wstring name = GeneratedFileName(i);
        const std::wstring path = pinyin_paths::JoinPath(generationDir, name);
        uint64_t actualSize = 0;
        std::string actualHash;
        if (_wcsicmp(name.c_str(), L"dict_mixed.bin") == 0) {
            std::wstring mixedError;
            if (!ComputeFileFingerprint(path, &actualSize, &actualHash, &mixedError) ||
                actualSize != expected[i].size || actualHash != expected[i].hash) {
                mixedOk = false;
            }
            continue;
        }
        if (!ComputeFileFingerprint(path, &actualSize, &actualHash, error)) {
            return false;
        }
        if (actualSize != expected[i].size || actualHash != expected[i].hash) {
            SetError(error, L"dictionary artifact mismatch: " + name);
            return false;
        }
    }
    if (generationOut) *generationOut = generation;
    if (mixedOkOut) *mixedOkOut = mixedOk;
    return true;
}

inline bool VerifyDictionarySetWithGeneration(const std::wstring& dataDir,
                                              const std::wstring& expectedStamp,
                                              std::wstring* generationOut,
                                              std::wstring* error = nullptr) {
    return VerifyManifest(dataDir, expectedStamp, generationOut, error);
}

inline bool VerifyDictionarySet(const std::wstring& dataDir,
                                const std::wstring& expectedStamp,
                                std::wstring* error = nullptr) {
    return VerifyManifest(dataDir, expectedStamp, nullptr, error);
}

inline void DeleteFlatDirectory(const std::wstring& directory) {
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(
        pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = pinyin_paths::JoinPath(directory, data.cFileName);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteFlatDirectory(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(directory.c_str());
}

inline void CleanupDictionaryStaging(const std::wstring& directory) {
    if (directory.empty()) return;
    DeleteFlatDirectory(directory);
}

inline void CleanupOtherDictionaryGenerations(const std::wstring& dataDir,
                                              const std::wstring& keepGeneration) {
    if (keepGeneration.empty()) return;
    const std::wstring root = GenerationsRoot(dataDir);
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(pinyin_paths::JoinPath(root, L"*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(data.cFileName, L".") == 0 ||
            wcscmp(data.cFileName, L"..") == 0) continue;
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (_wcsnicmp(data.cFileName, L"gen-", 4) != 0) continue;
        if (_wcsicmp(data.cFileName, keepGeneration.c_str()) == 0) continue;
        DeleteFlatDirectory(pinyin_paths::JoinPath(root, data.cFileName));
    } while (FindNextFileW(find, &data));
    FindClose(find);
}

inline bool PublishDictionaryStaging(const std::wstring& stagingDir,
                                     const std::wstring& dataDir,
                                     const std::wstring& stamp,
                                     std::wstring* error = nullptr) {
    if (!ValidateStagedDictionarySet(stagingDir, error)) return false;

    const std::wstring generationsRoot = GenerationsRoot(dataDir);
    if (!pinyin_paths::EnsureDirectoryW(generationsRoot)) {
        SetError(error, L"cannot create dictionary generations directory");
        return false;
    }

    std::wstring generation;
    std::wstring generationDir;
    for (int attempt = 0; attempt < 10; ++attempt) {
        generation = L"gen-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetTickCount64()) +
            (attempt == 0 ? L"" : L"-" + std::to_wstring(attempt));
        generationDir = GenerationPath(dataDir, generation);
        if (GetFileAttributesW(generationDir.c_str()) == INVALID_FILE_ATTRIBUTES) break;
        generation.clear();
    }
    if (generation.empty()) {
        SetError(error, L"cannot allocate a unique dictionary generation");
        return false;
    }

    std::string manifest;
    if (!BuildManifestText(stagingDir, stamp, generation, &manifest, error)) {
        return false;
    }
    if (!MoveFileExW(stagingDir.c_str(), generationDir.c_str(),
                     MOVEFILE_COPY_ALLOWED)) {
        SetError(error, L"cannot publish dictionary generation: " +
                            FormatWin32Error(GetLastError()));
        return false;
    }

    // The manifest is the single commit pointer. Until this atomic replace
    // succeeds, the previous complete generation remains authoritative.
    if (!WriteTextAtomic(ManifestPath(dataDir), manifest, error)) {
        DeleteFlatDirectory(generationDir);
        return false;
    }
    // Compatibility/readability marker; validation uses the manifest.
    std::wstring ignored;
    WriteTextAtomic(VersionPath(dataDir), pinyin_paths::Utf8FromWide(stamp), &ignored);
    return true;
}

inline bool AcquireDictionaryCompileMutex(HANDLE* out, DWORD timeoutMs,
                                          std::wstring* error = nullptr) {
    if (!out) return false;
    *out = nullptr;
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Global\\PinyinIME_DictCompileMutex");
    if (!mutex) {
        mutex = CreateMutexW(nullptr, FALSE, L"Local\\PinyinIME_DictCompileMutex");
    }
    if (!mutex) {
        SetError(error, L"cannot create dictionary compile mutex: " +
                            FormatWin32Error(GetLastError()));
        return false;
    }
    const DWORD wait = WaitForSingleObject(mutex, timeoutMs);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        CloseHandle(mutex);
        SetError(error, L"dictionary compile mutex timeout");
        return false;
    }
    *out = mutex;
    return true;
}

inline void ReleaseDictionaryCompileMutex(HANDLE* mutex) {
    if (!mutex || !*mutex) return;
    ReleaseMutex(*mutex);
    CloseHandle(*mutex);
    *mutex = nullptr;
}

}  // namespace pinyin_dict
