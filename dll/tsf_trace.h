// dll/tsf_trace.h — opt-in, non-blocking TSF diagnostics.
//
// Set PINYINIME_TSF_TRACE=1 in the host process environment and capture
// OutputDebugString (DebugView, WinDbg, or the local IMM32 probe). Nothing is
// written to disk on the TSF hot path, and the disabled path is a single cached
// boolean check.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace pinyin_trace {

inline bool Enabled() {
    static const bool enabled = []() {
        wchar_t value[16] = {};
        const DWORD length = GetEnvironmentVariableW(
            L"PINYINIME_TSF_TRACE", value, static_cast<DWORD>(sizeof(value) / sizeof(value[0])));
        return length > 0 && length < static_cast<DWORD>(sizeof(value) / sizeof(value[0]));
    }();
    return enabled;
}

inline void Write(const char* format, ...) {
    if (!Enabled() || format == nullptr) return;

    char buffer[768];
    const int prefix = std::snprintf(
        buffer, sizeof(buffer), "[PinyinIME][TSF][pid=%lu][tid=%lu] ",
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long>(GetCurrentThreadId()));
    if (prefix <= 0 || static_cast<size_t>(prefix) >= sizeof(buffer)) return;

    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer + prefix, sizeof(buffer) - static_cast<size_t>(prefix), format, args);
    va_end(args);

    size_t length = std::strlen(buffer);
    if (length + 1 < sizeof(buffer)) {
        buffer[length++] = '\n';
        buffer[length] = '\0';
    }
    OutputDebugStringA(buffer);
}

} // namespace pinyin_trace

#define PINYIN_TSF_TRACE(...) do { if (::pinyin_trace::Enabled()) ::pinyin_trace::Write(__VA_ARGS__); } while (0)
