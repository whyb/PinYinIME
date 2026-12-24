// shared/utf_utils.h — UTF 编码转换工具函数
// 纯函数, 无外部依赖 (仅需 Windows.h 中的 MultiByteToWideChar / WideCharToMultiByte)
#pragma once
#include <windows.h>
#include <algorithm>
#include <string>

inline std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), -1, nullptr, 0);
    UINT codePage = CP_UTF8;
    if (len <= 0) {
        codePage = CP_ACP;
        len = MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, nullptr, 0);
    }
    if (len <= 0) return L"";
    std::wstring result(len - 1, 0);
    MultiByteToWideChar(codePage, 0, s.c_str(), -1, &result[0], len);
    return result;
}

inline std::string wideToUtf8(const std::wstring& s) {
    if (s.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return "";
    std::string result(len - 1, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, &result[0], len, nullptr, nullptr);
    return result;
}

// Convert a character index in a UTF-8 buffer to its byte offset without
// allocating. Invalid sequences follow the legacy edit-control rule: advance
// one byte for the invalid unit and return byteLength for a truncated tail.
inline int utf8CharacterIndexToByteOffset(const unsigned char* buffer,
                                          int byteLength,
                                          int characterIndex) {
    if (!buffer || byteLength <= 0 || characterIndex <= 0) return 0;
    int offset = 0;
    for (int i = 0; i < characterIndex && offset < byteLength; ++i) {
        const unsigned char lead = buffer[offset];
        int width = 1;
        if ((lead & 0xE0) == 0xC0) {
            width = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            width = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            width = 4;
        }
        if (offset + width > byteLength) return byteLength;

        bool valid = width > 1;
        for (int continuation = 1; continuation < width; ++continuation) {
            if ((buffer[offset + continuation] & 0xC0) != 0x80) {
                valid = false;
                break;
            }
        }
        offset += valid ? width : 1;
    }
    return std::min(offset, byteLength);
}

// 获取模块所在目录 (用于定位配置文件/词典)
// 传入 GetModuleHandle(nullptr) 或 g_hDllInst 均可
inline std::string getModuleDirectory(HMODULE hModule) {
    char path[MAX_PATH];
    GetModuleFileNameA(hModule, path, MAX_PATH);
    std::string s(path);
    size_t pos = s.find_last_of("\\/");
    if (pos != std::string::npos) s = s.substr(0, pos + 1);
    return s;
}
