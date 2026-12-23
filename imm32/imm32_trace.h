#pragma once
// Optional, zero-cost-by-default diagnostics for the legacy IMM32 backend.
// Enable with PINYINIME_IMM32_TRACE=1 (OutputDebugString) and optionally
// PINYINIME_IMM32_LOG=<path> (append a compact line-oriented chain log).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace pinyin_imm32 {

struct Imm32TraceState {
    std::once_flag once;
    bool enabled = false;
    std::wstring logPath;
    std::mutex mutex;
};

inline Imm32TraceState& TraceState() {
    static Imm32TraceState* state = new Imm32TraceState();
    return *state;
}

inline std::wstring ReadEnvironmentString(const wchar_t* name) {
    const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
    if (required == 0) return {};
    std::wstring value(required, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), required);
    if (written == 0 || written >= required) return {};
    value.resize(written);
    return value;
}

inline void InitializeTraceOnce() {
    auto& state = TraceState();
    const std::wstring enabled = ReadEnvironmentString(L"PINYINIME_IMM32_TRACE");
    state.logPath = ReadEnvironmentString(L"PINYINIME_IMM32_LOG");
    state.enabled = (!enabled.empty() && enabled != L"0") || !state.logPath.empty();
}

inline bool Imm32TraceEnabled() {
    auto& state = TraceState();
    std::call_once(state.once, InitializeTraceOnce);
    return state.enabled;
}

inline void Imm32Trace(const char* format, ...) {
    auto& state = TraceState();
    std::call_once(state.once, InitializeTraceOnce);
    if (!state.enabled) return;

    char buffer[768] = {};
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer) - 2, format, args);
    va_end(args);
    const size_t length = std::strlen(buffer);
    if (length + 2 < sizeof(buffer)) {
        buffer[length] = '\n';
        buffer[length + 1] = '\0';
    }

    OutputDebugStringA(buffer);
    if (state.logPath.empty()) return;

    std::lock_guard<std::mutex> lock(state.mutex);
    HANDLE file = CreateFileW(state.logPath.c_str(), FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, buffer, static_cast<DWORD>(std::strlen(buffer)), &written, nullptr);
    CloseHandle(file);
}

} // namespace pinyin_imm32