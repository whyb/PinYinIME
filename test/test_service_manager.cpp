// test/test_service_manager.cpp - regression coverage for stopping a
// dictionary service whose mutex is not openable by the installer token.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#include <accctrl.h>

#include <cstdio>
#include <string>
#include <vector>

#include "exe/service_manager.h"
#include "shared/service_mutex_security.h"

namespace {

int g_failures = 0;

void Check(bool ok, const char* name) {
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++g_failures;
}

std::wstring ExecutablePath() {
    wchar_t path[MAX_PATH * 4] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(
        sizeof(path) / sizeof(path[0])));
    return std::wstring(path, length);
}

std::wstring DirectoryOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

bool EnsureDir(const std::wstring& path) {
    if (CreateDirectoryW(path.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

void SetEnv(const wchar_t* name, const std::wstring& value) {
    SetEnvironmentVariableW(name, value.empty() ? nullptr : value.c_str());
}

struct Child {
    PROCESS_INFORMATION pi = {};
    bool started = false;

    Child() = default;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    ~Child() { Close(); }

    void Close() {
        if (pi.hThread != nullptr) {
            CloseHandle(pi.hThread);
            pi.hThread = nullptr;
        }
        if (pi.hProcess != nullptr) {
            if (WaitForSingleObject(pi.hProcess, 0) != WAIT_OBJECT_0) {
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 3000);
            }
            CloseHandle(pi.hProcess);
            pi.hProcess = nullptr;
        }
    }

    bool Start(const std::wstring& exe, const std::wstring& cwd) {
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        std::wstring command = L"\"" + exe + L"\"";
        std::vector<wchar_t> buffer(command.begin(), command.end());
        buffer.push_back(L'\0');
        started = CreateProcessW(exe.c_str(), buffer.data(), nullptr, nullptr,
                                 FALSE, CREATE_NO_WINDOW, nullptr,
                                 cwd.c_str(), &si, &pi) != FALSE;
        return started;
    }

    bool WaitExit(DWORD timeoutMs, DWORD* exitCode = nullptr) {
        if (!started) return true;
        const DWORD wait = WaitForSingleObject(pi.hProcess, timeoutMs);
        if (wait != WAIT_OBJECT_0) return false;
        if (exitCode != nullptr) GetExitCodeProcess(pi.hProcess, exitCode);
        return true;
    }

    DWORD Pid() const { return pi.dwProcessId; }
};

bool StartProcessWithArgs(const std::wstring& exe,
                          const std::wstring& arguments,
                          const std::wstring& cwd,
                          PROCESS_INFORMATION* processInfo) {
    if (processInfo == nullptr) return false;
    *processInfo = {};
    std::wstring command = L"\"" + exe + L"\"";
    if (!arguments.empty()) command += L" " + arguments;
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    return CreateProcessW(exe.c_str(), buffer.data(), nullptr, nullptr,
                          FALSE, CREATE_NO_WINDOW, nullptr, cwd.c_str(),
                          &si, processInfo) != FALSE;
}

bool WaitForEvent(const std::wstring& name, DWORD timeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    do {
        unique_handle event(OpenEventW(SYNCHRONIZE, FALSE, name.c_str()));
        if (event.valid()) {
            const ULONGLONG now = GetTickCount64();
            const DWORD remaining = now >= deadline
                ? 0
                : static_cast<DWORD>(deadline - now);
            if (WaitForSingleObject(event.get(), remaining) == WAIT_OBJECT_0) {
                return true;
            }
            return false;
        }
        Sleep(20);
    } while (GetTickCount64() < deadline);
    return false;
}

bool CopyFileExact(const std::wstring& source, const std::wstring& target) {
    return CopyFileW(source.c_str(), target.c_str(), FALSE) != FALSE;
}

std::wstring FindBuiltGuiExecutable(const std::wstring& startDirectory) {
    std::wstring directory = startDirectory;
    for (int depth = 0; depth < 5 && !directory.empty(); ++depth) {
        const std::wstring candidate =
            pinyin_paths::JoinPath(directory, L"PinyinIME.exe");
        const DWORD attributes = GetFileAttributesW(candidate.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            return candidate;
        }
        directory = DirectoryOf(directory);
    }
    return {};
}

bool MutexHasExplicitServiceAcl(const std::wstring& name) {
    ServiceMutexSecurityAttributes security;
    unique_handle mutex(CreateMutexW(security.get(), FALSE, name.c_str()));
    if (!mutex.valid()) return false;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetSecurityInfo(mutex.get(), SE_KERNEL_OBJECT,
                        DACL_SECURITY_INFORMATION, nullptr, nullptr,
                        nullptr, nullptr, &descriptor) != ERROR_SUCCESS) {
        return false;
    }
    LPWSTR sddl = nullptr;
    const BOOL converted =
        ConvertSecurityDescriptorToStringSecurityDescriptorW(
            descriptor, SDDL_REVISION_1, DACL_SECURITY_INFORMATION,
            &sddl, nullptr);
    std::wstring text;
    if (converted && sddl != nullptr) text.assign(sddl);
    if (sddl != nullptr) LocalFree(sddl);
    LocalFree(descriptor);
    return text.find(L";;;SY)") != std::wstring::npos &&
           text.find(L";;;BA)") != std::wstring::npos &&
           text.find(L";;;WD)") == std::wstring::npos &&
           text.find(L";;;BU)") == std::wstring::npos;
}

bool RemoveTree(const std::wstring& root) {
    const std::wstring file = pinyin_paths::JoinPath(
        root, L"PinyinIMEDictServiceManagerTest.exe");
    DeleteFileW(file.c_str());
    return RemoveDirectoryW(root.c_str()) != FALSE;
}

}  // namespace

int main() {
    const std::wstring testExe = ExecutablePath();
    const std::wstring testDir = DirectoryOf(testExe);
    const std::wstring fakeName = L"PinyinIMEDictServiceManagerTest.exe";
    const std::wstring sourceFake = pinyin_paths::JoinPath(testDir, fakeName);

    wchar_t tempPath[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tempPath);
    const std::wstring workDir = pinyin_paths::JoinPath(
        tempPath, L"PinyinIME-SM-" + std::to_wstring(GetCurrentProcessId()));
    if (!EnsureDir(workDir)) {
        std::printf("FAIL: create work dir\n");
        return 1;
    }
    const std::wstring fakeExe = pinyin_paths::JoinPath(workDir, fakeName);
    if (!CopyFileExact(sourceFake, fakeExe)) {
        std::printf("FAIL: copy fake service\n");
        RemoveTree(workDir);
        return 1;
    }

    const std::wstring suffix = std::to_wstring(GetCurrentProcessId());
    const std::wstring mutexName =
        L"Local\\PinyinIME_ServiceManagerTest_" + suffix + L"_Mutex";
    const std::wstring stopName =
        L"Local\\PinyinIME_ServiceManagerTest_" + suffix + L"_Stop";
    const std::wstring readyName =
        L"Local\\PinyinIME_ServiceManagerTest_" + suffix + L"_Ready";

    ServiceManager::setTestConfigurationForTest(
        mutexName, stopName, readyName, fakeName);
    SetEnv(L"PINYINIME_SM_MUTEX", mutexName);
    SetEnv(L"PINYINIME_SM_STOP", stopName);
    SetEnv(L"PINYINIME_SM_READY", readyName);
    SetEnv(L"PINYINIME_SM_DENY_MUTEX", L"0");
    SetEnv(L"PINYINIME_SM_DENY_STOP", L"0");
    SetEnv(L"PINYINIME_SM_IGNORE_STOP", L"0");
    SetEnv(L"PINYINIME_SM_EXIT_BEFORE_READY", L"0");

    Check(!ServiceManager::isServiceRunning(), "no service initially");
    Check(MutexHasExplicitServiceAcl(mutexName + L"_AclProbe"),
          "service mutex exposes explicit diagnostics ACL");

    // A running service whose mutex DACL rejects the current token must still
    // be detected and stopped before starting a replacement.
    {
        SetEnv(L"PINYINIME_SM_DENY_MUTEX", L"1");
        Child oldService;
        const bool started = oldService.Start(fakeExe, workDir);
        Check(started, "start inaccessible-mutex fake service");
        Check(WaitForEvent(readyName, 3000), "fake service ready");
        Check(ServiceManager::isServiceRunning(),
              "access-denied mutex still counts as running");

        SetEnv(L"PINYINIME_SM_DENY_MUTEX", L"0");
        std::wstring error;
        const bool ensured = ServiceManager::ensureServiceRunning(workDir, &error);
        if (!ensured) std::printf("  ensure error: %ls\n", error.c_str());
        Check(ensured, "ensure stops old service and starts new service");
        DWORD oldExit = 1;
        Check(oldService.WaitExit(3000, &oldExit) && oldExit == 0,
              "old service stopped gracefully");
        Check(ServiceManager::isServiceRunning(), "replacement service running");

        std::wstring stopError;
        Check(ServiceManager::stopService(4000, workDir, &stopError),
              "replacement service stops cleanly");
        if (!stopError.empty()) std::printf("  stop error: %ls\n", stopError.c_str());
        Check(!ServiceManager::isServiceRunning(), "no service after cleanup");
    }

    // If both the mutex and the stop event have restrictive DACLs, process
    // enumeration plus forced termination must still stop the service.
    {
        SetEnv(L"PINYINIME_SM_DENY_MUTEX", L"1");
        SetEnv(L"PINYINIME_SM_DENY_STOP", L"1");
        // Ignore stop even if the test happens to run as SYSTEM and can open
        // the restrictive stop event; force-termination must still work.
        SetEnv(L"PINYINIME_SM_IGNORE_STOP", L"1");
        Child lockedService;
        Check(lockedService.Start(fakeExe, workDir), "start protected fake service");
        Check(WaitForEvent(readyName, 3000), "protected service ready");
        std::wstring error;
        const bool stopped = ServiceManager::stopService(300, workDir, &error);
        if (!stopped) std::printf("  protected stop error: %ls\n", error.c_str());
        Check(stopped, "protected service force-stopped");
        DWORD exitCode = 99;
        Check(lockedService.WaitExit(3000, &exitCode) && exitCode != 0,
              "protected service was terminated");
        Check(!ServiceManager::isServiceRunning(), "protected service gone");
        SetEnv(L"PINYINIME_SM_IGNORE_STOP", L"0");
    }

    // A child that exits before Ready must expose its concrete exit code.
    {
        SetEnv(L"PINYINIME_SM_DENY_MUTEX", L"0");
        SetEnv(L"PINYINIME_SM_DENY_STOP", L"0");
        SetEnv(L"PINYINIME_SM_EXIT_BEFORE_READY", L"7");
        Child failing;
        Check(failing.Start(fakeExe, workDir), "start failing fake service");
        std::wstring error;
        const bool ready = ServiceManager::waitForServiceReadyForProcess(
            failing.pi.hProcess, 2000, &error);
        Check(!ready, "wait rejects early-exit service");
        Check(error.find(L"7") != std::wstring::npos,
              "early-exit error reports exit code");
        SetEnv(L"PINYINIME_SM_EXIT_BEFORE_READY", L"0");
    }

    // A maintenance invocation that a binary does not understand must exit
    // with a dedicated code rather than fall through to the settings window.
    {
        const std::wstring guiExe = FindBuiltGuiExecutable(testDir);
        PROCESS_INFORMATION pi = {};
        const bool started = StartProcessWithArgs(
            guiExe, L"--maintenance-unknown-for-test",
            DirectoryOf(guiExe), &pi);
        Check(started, "start PinyinIME.exe for unknown maintenance command");
        if (started) {
            CloseHandle(pi.hThread);
            const DWORD wait = WaitForSingleObject(pi.hProcess, 5000);
            DWORD exitCode = 0;
            if (wait == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &exitCode);
            else TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hProcess);
            Check(wait == WAIT_OBJECT_0 && exitCode == 2,
                  "unknown maintenance command does not open settings UI");
        }
    }

    SetEnv(L"PINYINIME_SM_MUTEX", L"");
    SetEnv(L"PINYINIME_SM_STOP", L"");
    SetEnv(L"PINYINIME_SM_READY", L"");
    SetEnv(L"PINYINIME_SM_DENY_MUTEX", L"");
    SetEnv(L"PINYINIME_SM_DENY_STOP", L"");
    SetEnv(L"PINYINIME_SM_IGNORE_STOP", L"");
    SetEnv(L"PINYINIME_SM_EXIT_BEFORE_READY", L"");
    RemoveTree(workDir);

    std::printf(g_failures == 0 ? "ALL PASS\n" : "FAILURES: %d\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
