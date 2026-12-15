// dll/text_resource_io.h — UTF-8 text resource loading helpers for runtime
// dictionaries staged under ./cn_dicts.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pinyin_text_io {

inline bool readUtf8File(const std::wstring& path, std::string& content) {
    constexpr uint64_t kMaxResourceBytes = 16ULL * 1024ULL * 1024ULL;
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<uint64_t>(size.QuadPart) > kMaxResourceBytes) {
        CloseHandle(file);
        return false;
    }

    content.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t total = 0;
    while (total < content.size()) {
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(content.size() - total, 1024 * 1024));
        DWORD read = 0;
        if (!ReadFile(file, content.data() + total, chunk, &read, nullptr) ||
            read == 0) {
            break;
        }
        total += read;
    }
    CloseHandle(file);
    content.resize(total);
    return total == static_cast<std::size_t>(size.QuadPart);
}

inline void stripUtf8Bom(std::string& content) {
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        content.erase(0, 3);
    }
}

inline std::vector<std::string> splitLines(const std::string& content) {
    std::vector<std::string> lines;
    std::string line;
    for (std::size_t i = 0; i < content.size(); ++i) {
        const char c = content[i];
        if (c == '\r' || c == '\n') {
            if (!line.empty()) lines.push_back(std::move(line));
            line.clear();
            if (c == '\r' && i + 1 < content.size() && content[i + 1] == '\n') {
                ++i;
            }
        } else {
            line.push_back(c);
        }
    }
    if (!line.empty()) lines.push_back(std::move(line));
    return lines;
}

}  // namespace pinyin_text_io
