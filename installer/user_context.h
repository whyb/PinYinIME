#pragma once
// installer/user_context.h - run narrow maintenance helpers in the actual
// interactive user context instead of an elevated administrator's HKCU.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wtsapi32.h>
#include <userenv.h>
#include <tlhelp32.h>
#include <sddl.h>
#include <cwchar>

#include <string>
#include <vector>

#include "../shared/unique_handle.h"

#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "userenv.lib")
#pragma comment(lib, "advapi32.lib")

namespace installer_user_context {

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

inline bool ProcessUserSid(HANDLE process,
                           std::wstring* sid,
                           std::wstring* error = nullptr) {
    if (sid == nullptr) return false;
    sid->clear();
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) {
        if (error != nullptr) *error = L"OpenProcessToken: " + FormatWin32(GetLastError());
        return false;
    }
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    std::vector<BYTE> buffer(bytes);
    if (bytes == 0 ||
        !GetTokenInformation(token, TokenUser, buffer.data(), bytes, &bytes)) {
        const DWORD code = GetLastError();
        CloseHandle(token);
        if (error != nullptr) *error = L"GetTokenInformation: " + FormatWin32(code);
        return false;
    }
    CloseHandle(token);
    const TOKEN_USER* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
    wchar_t* text = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &text) || text == nullptr) {
        if (error != nullptr) *error = L"ConvertSidToStringSid: " + FormatWin32(GetLastError());
        return false;
    }
    *sid = text;
    LocalFree(text);
    return true;
}

inline bool CurrentUserSid(std::wstring* sid, std::wstring* error = nullptr) {
    return ProcessUserSid(GetCurrentProcess(), sid, error);
}

inline bool SessionUserSid(DWORD sessionId,
                           std::wstring* sid,
                           std::wstring* account = nullptr,
                           std::wstring* error = nullptr) {
    if (sid == nullptr) return false;
    sid->clear();
    if (account != nullptr) account->clear();

    auto query = [&](WTS_INFO_CLASS info, std::wstring* value) -> bool {
        LPWSTR raw = nullptr;
        DWORD bytes = 0;
        if (!WTSQuerySessionInformationW(
                WTS_CURRENT_SERVER_HANDLE, sessionId, info, &raw, &bytes) ||
            raw == nullptr || bytes < sizeof(wchar_t)) {
            if (raw != nullptr) WTSFreeMemory(raw);
            return false;
        }
        *value = raw;
        WTSFreeMemory(raw);
        return true;
    };

    std::wstring user;
    std::wstring domain;
    if (!query(WTSUserName, &user) || user.empty()) {
        if (error != nullptr) *error = L"无法查询当前会话用户名";
        return false;
    }
    query(WTSDomainName, &domain);
    const std::wstring qualified = domain.empty() ? user : domain + L"\\" + user;
    if (account != nullptr) *account = qualified;

    DWORD sidBytes = 0;
    DWORD domainChars = 0;
    SID_NAME_USE use = SidTypeUnknown;
    LookupAccountNameW(nullptr, qualified.c_str(), nullptr, &sidBytes,
                       nullptr, &domainChars, &use);
    if (sidBytes == 0) {
        if (error != nullptr) *error = L"无法解析会话用户 SID";
        return false;
    }
    std::vector<BYTE> sidBuffer(sidBytes);
    std::vector<wchar_t> domainBuffer(domainChars == 0 ? 1 : domainChars);
    DWORD actualSid = sidBytes;
    DWORD actualDomain = domainChars;
    if (!LookupAccountNameW(nullptr, qualified.c_str(), sidBuffer.data(),
                            &actualSid, domainBuffer.data(), &actualDomain, &use)) {
        if (error != nullptr) *error = L"LookupAccountName: " + FormatWin32(GetLastError());
        return false;
    }
    wchar_t* text = nullptr;
    if (!ConvertSidToStringSidW(sidBuffer.data(), &text) || text == nullptr) {
        if (error != nullptr) *error = L"ConvertSidToStringSid: " + FormatWin32(GetLastError());
        return false;
    }
    *sid = text;
    LocalFree(text);
    return true;
}

inline bool ProcessSessionId(DWORD processId, DWORD* sessionId) {
    return sessionId != nullptr && ProcessIdToSessionId(processId, sessionId) != FALSE;
}

struct ExplorerCandidate {
    DWORD process_id = 0;
    DWORD session_id = 0;
    std::wstring image;
};

inline std::vector<ExplorerCandidate> FindExplorerProcesses() {
    std::vector<ExplorerCandidate> result;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return result;
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"explorer.exe") != 0) continue;
            DWORD session = 0;
            if (!ProcessSessionId(entry.th32ProcessID, &session)) continue;
            ExplorerCandidate candidate;
            candidate.process_id = entry.th32ProcessID;
            candidate.session_id = session;
            unique_handle process(OpenProcess(
                PROCESS_QUERY_LIMITED_INFORMATION, FALSE, candidate.process_id));
            if (!process.valid()) continue;
            wchar_t image[MAX_PATH] = {};
            DWORD length = MAX_PATH;
            if (QueryFullProcessImageNameW(process.get(), 0, image, &length)) {
                candidate.image.assign(image, length);
            }
            result.push_back(std::move(candidate));
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return result;
}

inline bool DuplicateExplorerToken(DWORD explorerPid,
                                   HANDLE* primaryToken,
                                   std::wstring* error = nullptr) {
    if (primaryToken == nullptr) return false;
    *primaryToken = nullptr;
    unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, explorerPid));
    if (!process.valid()) {
        if (error != nullptr) *error = L"无法打开 Explorer 进程";
        return false;
    }
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(process.get(),
                          TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_QUERY,
                          &rawToken)) {
        if (error != nullptr) *error = L"无法读取 Explorer 令牌: " + FormatWin32(GetLastError());
        return false;
    }
    unique_handle token(rawToken);
    HANDLE duplicated = nullptr;
    if (!DuplicateTokenEx(token.get(), MAXIMUM_ALLOWED, nullptr,
                          SecurityImpersonation, TokenPrimary, &duplicated)) {
        if (error != nullptr) *error = L"无法复制 Explorer 令牌: " + FormatWin32(GetLastError());
        return false;
    }
    *primaryToken = duplicated;
    return true;
}

struct ChildResult {
    bool started = false;
    bool timed_out = false;
    DWORD exit_code = 1;
};

inline ChildResult RunProcessAsToken(HANDLE primaryToken,
                                     const std::wstring& application,
                                     const std::wstring& arguments,
                                     const std::wstring& workingDirectory,
                                     DWORD timeoutMs) {
    ChildResult result;
    std::wstring commandLine = L"\"" + application + L"\"";
    if (!arguments.empty()) commandLine += L" " + arguments;
    std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
    mutableCommand.push_back(L'\0');

    LPVOID environment = nullptr;
    const bool haveEnvironment =
        CreateEnvironmentBlock(&environment, primaryToken, FALSE) != FALSE;

    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process = {};
    const BOOL started = CreateProcessWithTokenW(
        primaryToken, LOGON_WITH_PROFILE, application.c_str(),
        mutableCommand.data(), CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
        environment, workingDirectory.empty() ? nullptr : workingDirectory.c_str(),
        &startup, &process);
    const DWORD startError = started ? ERROR_SUCCESS : GetLastError();
    if (environment != nullptr) DestroyEnvironmentBlock(environment);
    if (!started) {
        (void)startError;
        return result;
    }
    result.started = true;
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

inline std::wstring QuoteArgument(const std::wstring& value) {
    std::wstring quoted = L"\"";
    size_t backslashes = 0;
    for (wchar_t ch : value) {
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

// Run a helper as the interactive desktop user. If the current process
// already belongs to that user (for example an unelevated same-user install),
// the helper runs directly. Otherwise this duplicates the Explorer token from
// the matching active session. WTSQueryUserToken is intentionally not used.
inline bool RunForActiveInteractiveUser(const std::wstring& application,
                                        const std::wstring& arguments,
                                        const std::wstring& workingDirectory,
                                        DWORD timeoutMs,
                                        DWORD* exitCode,
                                        std::wstring* error = nullptr) {
    if (error != nullptr) error->clear();
    if (exitCode != nullptr) *exitCode = 1;
    if (application.empty()) {
        if (error != nullptr) *error = L"用户上下文助手路径为空";
        return false;
    }

    std::wstring currentSid;
    std::wstring currentError;
    const bool haveCurrentSid = CurrentUserSid(&currentSid, &currentError);
    DWORD currentSession = 0;
    const bool haveCurrentSession =
        ProcessIdToSessionId(GetCurrentProcessId(), &currentSession) != FALSE;

    if (haveCurrentSid && haveCurrentSession && currentSession != 0) {
        std::wstring sessionSid;
        if (SessionUserSid(currentSession, &sessionSid, nullptr, nullptr) &&
            _wcsnicmp(currentSid.c_str(), sessionSid.c_str(), 128) == 0) {
            std::wstring commandLine = installer_user_context::QuoteArgument(application);
            if (!arguments.empty()) commandLine += L" " + arguments;
            std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
            mutableCommand.push_back(L'\0');
            STARTUPINFOW startup = {};
            startup.cb = sizeof(startup);
            startup.dwFlags = STARTF_USESHOWWINDOW;
            startup.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION process = {};
            if (!CreateProcessW(application.c_str(), mutableCommand.data(),
                                nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                nullptr, workingDirectory.empty() ? nullptr : workingDirectory.c_str(),
                                &startup, &process)) {
                if (error != nullptr) {
                    *error = L"启动用户上下文助手失败: " + FormatWin32(GetLastError());
                }
                return false;
            }
            CloseHandle(process.hThread);
            const DWORD wait = WaitForSingleObject(process.hProcess, timeoutMs);
            if (wait == WAIT_TIMEOUT) {
                TerminateProcess(process.hProcess, 124);
                WaitForSingleObject(process.hProcess, 5000);
            }
            DWORD code = 1;
            GetExitCodeProcess(process.hProcess, &code);
            CloseHandle(process.hProcess);
            if (exitCode != nullptr) *exitCode = code;
            if (wait == WAIT_TIMEOUT) {
                if (error != nullptr) *error = L"用户上下文助手超时";
                return false;
            }
            if (code != 0) {
                if (error != nullptr) {
                    *error = L"用户上下文助手失败（退出码 " + std::to_wstring(code) + L"）";
                }
                return false;
            }
            return true;
        }
    }

    const std::vector<ExplorerCandidate> explorers = FindExplorerProcesses();
    if (explorers.empty()) {
        if (error != nullptr) *error = L"无法确定实际交互用户（没有 Explorer 会话）";
        return false;
    }
    const ExplorerCandidate* chosen = nullptr;
    for (const auto& candidate : explorers) {
        if (candidate.session_id != 0 && candidate.session_id == currentSession) {
            chosen = &candidate;
            break;
        }
    }
    if (chosen == nullptr) {
        for (const auto& candidate : explorers) {
            if (candidate.session_id != 0) {
                chosen = &candidate;
                break;
            }
        }
    }
    if (chosen == nullptr) {
        if (error != nullptr) *error = L"无法确定实际交互用户";
        return false;
    }
    HANDLE token = nullptr;
    std::wstring tokenError;
    if (!DuplicateExplorerToken(chosen->process_id, &token, &tokenError)) {
        if (error != nullptr) *error = tokenError;
        return false;
    }
    unique_handle tokenGuard(token);
    const ChildResult result = RunProcessAsToken(
        token, application, arguments, workingDirectory, timeoutMs);
    if (!result.started) {
        if (error != nullptr) *error = L"无法在实际交互用户会话中启动助手";
        return false;
    }
    if (exitCode != nullptr) *exitCode = result.exit_code;
    if (result.timed_out) {
        if (error != nullptr) *error = L"实际交互用户会话中的助手超时";
        return false;
    }
    if (result.exit_code != 0) {
        if (error != nullptr) {
            *error = L"实际交互用户会话中的助手失败（退出码 " +
                     std::to_wstring(result.exit_code) + L"）";
        }
        return false;
    }
    return true;
}

}  // namespace installer_user_context
