// exe/service_manager.h — PinyinIME.exe 管理后台词库服务的逻辑
//
// PinyinIMEDictService.exe 是独立的词库服务进程, 负责:
//   - 开机自启 (通过 Windows Task Scheduler ONLOGON 触发器)
//   - 加载 dict.bin 共享内存 (内存占用在服务进程中)
//   - 通过 IPC 与 TSF DLL 通信, 提供拼音查询
//
// PinyinIME.exe (配置工具) 仅在注册/卸载时管理服务:
//   1. 注册时: 创建 Task Scheduler 任务 → 启动服务 → 等待就绪
//   2. 卸载时: 停止服务 → 删除 Task Scheduler 任务
//   3. 手动调用 ensureServiceRunning() 可强制重启服务
//
// 服务启动方式:
//   a) Windows Task Scheduler 触发器 (开机时自动启动, 主要方式)
//   b) 注册/安装过程中由 PinyinIME.exe 启动
//   c) 手动命令行: PinyinIMEDictService.exe
//
// 注意: 服务常由 SYSTEM 任务启动，而安装器可能以另一个管理员令牌运行。
// 对单实例互斥量和进程枚举的处理不得把 ERROR_ACCESS_DENIED 误判为“未运行”。
//
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <taskschd.h>
#include <comdef.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "task_scheduler.h"
#include "../shared/ime_ipc.h"
#include "../shared/runtime_paths.h"
#include "../shared/unique_handle.h"

#pragma comment(lib, "taskschd.lib")

// ═══════════════════════════════════════════════════════════════════════════
//  Service lifecycle management
// ═══════════════════════════════════════════════════════════════════════════

class ServiceManager {
public:
#ifdef PINYINIME_SERVICE_MANAGER_TESTING
    static void setTestConfigurationForTest(const std::wstring& mutex,
                                             const std::wstring& stopEvent,
                                             const std::wstring& readyEvent,
                                             const std::wstring& processName) {
        TestConfiguration config;
        config.mutex = mutex;
        config.stop_event = stopEvent;
        config.ready_event = readyEvent;
        config.process_name = processName;
        g_test_configuration = std::move(config);
    }
#endif

    // ── 检查服务是否已在运行 ────────────────────────────────────────────
    //
    // OpenMutexW 失败时必须区分 ERROR_FILE_NOT_FOUND 与 ERROR_ACCESS_DENIED:
    // 后者说明对象存在，只是当前令牌看不到 DACL。进程名枚举则覆盖旧版本
    // 使用默认 DACL 创建互斥量、安装器无法打开该对象的升级路径。
    static bool isServiceRunning(std::wstring* error = nullptr) {
        if (error != nullptr) error->clear();
        std::wstring probeError;
        const ProbeState mutex = AnyServiceMutexPresence(&probeError);
        if (mutex == ProbeState::Present) return true;
        if (mutex == ProbeState::Unknown) {
            if (error != nullptr) *error = probeError;
            // Conservative: do not claim the service is absent if the probe
            // itself failed.
            return true;
        }
        std::wstring scanError;
        const std::vector<ServiceProcess> processes =
            FindServiceProcesses(&scanError);
        if (!scanError.empty()) {
            if (error != nullptr) *error = scanError;
            return true;
        }
        return !processes.empty();
    }

    // ── 等待服务就绪 ────────────────────────────────────────────────────
    //
    // 服务在 dict.bin 加载完成 + IPC channel 创建完毕后设置 Ready 事件。
    // 等待以“本次启动的进程句柄 + Ready 事件”为准，不依赖跨权限打开
    // 互斥量，避免旧服务残留对象造成假成功。
    static bool waitForServiceReadyForProcess(HANDLE processHandle,
                                              DWORD timeoutMs = 30000,
                                              std::wstring* error = nullptr) {
        if (error != nullptr) error->clear();
        if (!processHandle) {
            if (error != nullptr) *error = L"词库服务进程句柄无效";
            return false;
        }

        auto processExited = [&](DWORD* exitCode) -> bool {
            if (WaitForSingleObject(processHandle, 0) != WAIT_OBJECT_0) return false;
            if (exitCode != nullptr) {
                DWORD code = 0;
                if (!GetExitCodeProcess(processHandle, &code)) code = 1;
                *exitCode = code;
            }
            return true;
        };

        unique_handle hReady = openReadyEvent();
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        while (GetTickCount64() < deadline) {
            DWORD exitCode = 0;
            if (processExited(&exitCode)) {
                if (error != nullptr) {
                    *error = L"新词库服务在就绪前退出（退出码 " +
                             std::to_wstring(exitCode) + L"）";
                }
                return false;
            }

            if (!hReady.valid()) hReady = openReadyEvent();
            if (hReady.valid()) {
                HANDLE handles[2] = {hReady.get(), processHandle};
                const DWORD waitResult =
                    WaitForMultipleObjects(2, handles, FALSE, 50);
                if (waitResult == WAIT_OBJECT_0) {
                    if (processExited(&exitCode)) {
                        if (error != nullptr) {
                            *error = L"新词库服务报告就绪后立即退出（退出码 " +
                                     std::to_wstring(exitCode) + L"）";
                        }
                        return false;
                    }
                    // Give an immediately failing process a short chance to
                    // publish its nonzero exit code before declaring success.
                    if (WaitForSingleObject(processHandle, 50) == WAIT_OBJECT_0) {
                        GetExitCodeProcess(processHandle, &exitCode);
                        if (error != nullptr) {
                            *error = L"新词库服务报告就绪后立即退出（退出码 " +
                                     std::to_wstring(exitCode) + L"）";
                        }
                        return false;
                    }
                    return true;
                }
                if (waitResult == WAIT_OBJECT_0 + 1) {
                    processExited(&exitCode);
                    if (error != nullptr) {
                        *error = L"新词库服务在就绪前退出（退出码 " +
                                 std::to_wstring(exitCode) + L"）";
                    }
                    return false;
                }
                if (waitResult == WAIT_FAILED) {
                    if (error != nullptr) {
                        *error = L"等待词库服务就绪失败: " +
                                 Win32ErrorText(GetLastError());
                    }
                    return false;
                }
            } else {
                Sleep(50);
            }
        }

        DWORD exitCode = 0;
        if (processExited(&exitCode)) {
            if (error != nullptr) {
                *error = L"新词库服务在就绪前退出（退出码 " +
                         std::to_wstring(exitCode) + L"）";
            }
        } else if (error != nullptr) {
            *error = L"新词库服务未在限定时间内就绪";
        }
        return false;
    }

    static bool resetServiceReadyEventBestEffort(std::wstring* error = nullptr) {
        if (error != nullptr) error->clear();
#ifdef PINYINIME_SERVICE_MANAGER_TESTING
        return resetOneEvent(g_test_configuration.ready_event, error);
#else
        bool ok = resetOneEvent(PinyinIME_SERVICE_READY_EVENT, error);
        ok = resetOneEvent(L"Local\\PinyinIME_ServiceReady", error) && ok;
        return ok;
#endif
    }

    // ── 启动服务进程 ────────────────────────────────────────────────────
    //
    // 返回服务进程的 HANDLE (调用方负责 CloseHandle)
    // 或 nullptr 表示启动失败
    static HANDLE startService(const std::wstring& exeDir,
                               std::wstring* error = nullptr) {
        if (error != nullptr) error->clear();
        const std::wstring dir = TrimTrailingSlashes(exeDir);
        if (dir.empty()) {
            if (error != nullptr) *error = L"词库服务目录为空";
            return nullptr;
        }
        const std::wstring servicePath =
            pinyin_paths::JoinPath(dir, serviceProcessName());
        if (GetFileAttributesW(servicePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
            if (error != nullptr) *error = L"词库服务程序不存在: " + servicePath;
            OutputDebugStringW(L"[PinyinIME] Dict service exe not found\n");
            return nullptr;
        }
        if (!resetServiceReadyEventBestEffort(error)) return nullptr;

        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi = {};
        const BOOL ok = CreateProcessW(
            servicePath.c_str(), nullptr, nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
            dir.c_str(), &si, &pi);
        if (!ok) {
            if (error != nullptr) {
                *error = L"无法启动词库服务进程: " +
                         Win32ErrorText(GetLastError());
            }
            OutputDebugStringW(L"[PinyinIME] Failed to start dict service\n");
            return nullptr;
        }
        CloseHandle(pi.hThread);
        return pi.hProcess;
    }

    // ── 确保服务正在运行 (强制重启模式) ─────────────────────────────────
    //
    // 始终先确认旧实例已经停止，再启动指定版本目录中的新实例，并以本次
    // 创建的进程句柄等待 Ready 事件。旧实例无法停止时明确失败，不继续
    // 切换注册路径。
    static bool ensureServiceRunning(const std::wstring& exeDir,
                                     std::wstring* error = nullptr) {
        if (error != nullptr) error->clear();
        const std::wstring dir = TrimTrailingSlashes(exeDir);
        std::wstring stopRoot =
            pinyin_paths::GetPinyinInstallRootFromVersionDirectory(dir);
        if (stopRoot.empty()) stopRoot = dir;

        std::wstring stopError;
        if (!stopService(8000, stopRoot, &stopError)) {
            if (error != nullptr) {
                *error = L"无法停止旧词库服务进程";
                if (!stopError.empty()) *error += L": " + stopError;
            }
            OutputDebugStringW(L"[PinyinIME] Failed to stop existing dict service\n");
            return false;
        }
        Sleep(100);
        std::wstring presenceError;
        if (isServiceRunning(&presenceError)) {
            if (error != nullptr) {
                *error = presenceError.empty()
                    ? L"旧词库服务仍占用单实例互斥量或进程"
                    : L"无法确认旧词库服务已停止: " + presenceError;
            }
            return false;
        }
        if (!resetServiceReadyEventBestEffort(error)) return false;

        OutputDebugStringW(L"[PinyinIME] Starting dict service...\n");
        HANDLE hProcess = startService(dir, error);
        if (!hProcess) return false;

        std::wstring waitError;
        const bool ready =
            waitForServiceReadyForProcess(hProcess, 30000, &waitError);
        CloseHandle(hProcess);
        if (!ready) {
            if (error != nullptr) *error = waitError;
            OutputDebugStringW(L"[PinyinIME] Dict service failed to become ready\n");
            return false;
        }
        if (!isServiceRunning(&presenceError)) {
            if (error != nullptr) {
                *error = presenceError.empty()
                    ? L"新词库服务就绪后立即退出"
                    : L"无法确认新词库服务状态: " + presenceError;
            }
            return false;
        }
        OutputDebugStringW(L"[PinyinIME] Dict service started and ready\n");
        return true;
    }

    // ── 注册开机自启 (Task Scheduler) ───────────────────────────────────
    static bool installAutoStart(const std::wstring& exeDir,
                                 std::wstring* error = nullptr) {
        const std::wstring dir = TrimTrailingSlashes(exeDir);
        if (dir.empty()) {
            if (error != nullptr) *error = L"服务任务目录为空";
            return false;
        }
        const std::wstring servicePath =
            pinyin_paths::JoinPath(dir, PinyinIME_DICT_SERVICE_EXE);
        return pinyin_tasks::EnsureSystemTask(
            pinyin_tasks::kServiceTaskName, pinyin_tasks::TriggerKind::Boot,
            servicePath, L"", dir, error);
    }

    static bool setAutoStartEnabled(bool enabled,
                                    std::wstring* error = nullptr) {
        return pinyin_tasks::SetTaskEnabled(
            pinyin_tasks::kServiceTaskName, enabled, error);
    }

    // Strictly delete the dictionary service task. Unlike the old schtasks
    // wrapper, every failure is reported and verified.
    static bool uninstallAutoStart(std::wstring* error = nullptr) {
        return pinyin_tasks::DeleteTask(pinyin_tasks::kServiceTaskName, error);
    }

    // ── 停止服务进程 ────────────────────────────────────────────────────
    //
    // Two-phase shutdown:
    //   1. Signal the named stop event and wait for graceful exit.
    //   2. Enumerate every PinyinIMEDictService.exe process and terminate
    //      leftovers (the SYSTEM boot task may hold a mutex the caller cannot
    //      open, so never gate this on OpenMutexW alone).
    //
    // Returns true only when no matching process and no stale service mutex
    // remain. expectedDirectory is kept for diagnostics/call compatibility;
    // the executable name is unique to this product so every instance must be
    // stopped regardless of which version directory or install root it uses.
    static bool stopService(DWORD timeoutMs = 5000,
                            const std::wstring& expectedDirectory = {},
                            std::wstring* error = nullptr) {
        if (error != nullptr) error->clear();
        // The product has a single global service. Ignore install-root
        // mismatches so changing Program Files locations or rolling back
        // cannot leave an older instance behind the global mutex.
        (void)expectedDirectory;

        auto serviceConfirmedStopped = [](std::wstring* queryError) -> bool {
            if (queryError != nullptr) queryError->clear();
            std::wstring probeError;
            const ProbeState mutexPresent = AnyServiceMutexPresence(&probeError);
            if (mutexPresent == ProbeState::Unknown) {
                if (queryError != nullptr) *queryError = probeError;
                return false;
            }
            std::wstring scanError;
            const std::vector<ServiceProcess> processes =
                FindServiceProcesses(&scanError);
            if (!scanError.empty()) {
                if (queryError != nullptr) *queryError = scanError;
                return false;
            }
            return mutexPresent == ProbeState::Absent && processes.empty();
        };

        std::wstring queryError;
        if (serviceConfirmedStopped(&queryError)) return true;
        if (!queryError.empty()) {
            if (error != nullptr) *error = queryError;
            return false;
        }

        const bool signaled = signalStopEvents();
        if (signaled) {
            const ULONGLONG deadline = GetTickCount64() + timeoutMs;
            while (GetTickCount64() < deadline) {
                if (serviceConfirmedStopped(&queryError)) return true;
                if (!queryError.empty()) {
                    if (error != nullptr) *error = queryError;
                    return false;
                }
                Sleep(100);
            }
        } else {
            Sleep(50);
        }

        std::wstring scanError;
        std::vector<ServiceProcess> remaining = FindServiceProcesses(&scanError);
        if (!scanError.empty()) {
            if (error != nullptr) *error = scanError;
            return false;
        }
        std::wstring terminateError;
        if (!remaining.empty() &&
            !terminateServiceProcesses(remaining, &terminateError)) {
            if (error != nullptr) *error = terminateError;
        }

        const ULONGLONG deadline = GetTickCount64() + 3000;
        do {
            queryError.clear();
            if (serviceConfirmedStopped(&queryError)) return true;
            if (!queryError.empty()) {
                if (error != nullptr) *error = queryError;
                return false;
            }
            Sleep(100);
        } while (GetTickCount64() < deadline);

        std::wstring reason;
        if (!terminateError.empty()) reason = terminateError;
        if (!reason.empty()) reason += L"; ";
        reason += L"词库服务进程或单实例互斥量仍未释放";
        if (error != nullptr) *error = reason;
        return false;
    }

private:
#ifdef PINYINIME_SERVICE_MANAGER_TESTING
    struct TestConfiguration {
        std::wstring mutex;
        std::wstring stop_event;
        std::wstring ready_event;
        std::wstring process_name;
    };
    inline static TestConfiguration g_test_configuration = {
        L"Local\\PinyinIME_ServiceManagerTest_Mutex",
        L"Local\\PinyinIME_ServiceManagerTest_Stop",
        L"Local\\PinyinIME_ServiceManagerTest_Ready",
        L"PinyinIMEDictServiceManagerTest.exe"};
#endif

    enum class ProbeState {
        Absent,
        Present,
        Unknown,
    };

    struct ServiceProcess {
        DWORD pid = 0;
        unique_handle handle;
    };

    static std::wstring TrimTrailingSlashes(std::wstring path) {
        while (path.size() > 3 &&
               (path.back() == L'\\' || path.back() == L'/')) {
            path.pop_back();
        }
        return path;
    }

    static std::wstring Win32ErrorText(DWORD code) {
        if (code == 0) return L"错误码 0";
        wchar_t* buffer = nullptr;
        const DWORD length = FormatMessageW(
            FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
        std::wstring text;
        if (length > 0 && buffer != nullptr) {
            text.assign(buffer, length);
            while (!text.empty() &&
                   (text.back() == L'\r' || text.back() == L'\n' ||
                    text.back() == L' ' || text.back() == L'\t')) {
                text.pop_back();
            }
        }
        if (buffer != nullptr) LocalFree(buffer);
        return text + L"（" + std::to_wstring(code) + L"）";
    }

    static std::wstring serviceProcessName() {
#ifdef PINYINIME_SERVICE_MANAGER_TESTING
        return g_test_configuration.process_name;
#else
        return PinyinIME_DICT_SERVICE_EXE;
#endif
    }

    static std::wstring serviceMutexName() {
#ifdef PINYINIME_SERVICE_MANAGER_TESTING
        return g_test_configuration.mutex;
#else
        return PinyinIME_DICT_SERVICE_MUTEX;
#endif
    }

    static ProbeState mutexPresence(const std::wstring& name,
                                    std::wstring* error) {
        unique_handle h(OpenMutexW(SYNCHRONIZE, FALSE, name.c_str()));
        if (h.valid()) return ProbeState::Present;
        const DWORD openError = GetLastError();
        if (openError == ERROR_ACCESS_DENIED) {
            // The object exists but this token cannot open it. This must not
            // be treated as "no service running".
            return ProbeState::Present;
        }
        if (openError == ERROR_FILE_NOT_FOUND ||
            openError == ERROR_PATH_NOT_FOUND) {
            return ProbeState::Absent;
        }
        if (error != nullptr) {
            *error = L"无法探测词库服务单实例互斥量 " + name + L": " +
                     Win32ErrorText(openError);
        }
        return ProbeState::Unknown;
    }

    static ProbeState AnyServiceMutexPresence(std::wstring* error) {
        if (error != nullptr) error->clear();
#ifdef PINYINIME_SERVICE_MANAGER_TESTING
        return mutexPresence(g_test_configuration.mutex, error);
#else
        std::wstring globalError;
        const ProbeState global =
            mutexPresence(PinyinIME_DICT_SERVICE_MUTEX, &globalError);
        if (global != ProbeState::Absent) {
            if (global == ProbeState::Unknown && error != nullptr) {
                *error = globalError;
            }
            return global;
        }
        std::wstring localError;
        const ProbeState local =
            mutexPresence(L"Local\\PinyinIME_DictService_SingleInstance",
                          &localError);
        if (local == ProbeState::Unknown && error != nullptr) {
            *error = localError;
        }
        return local;
#endif
    }

    static unique_handle openReadyEvent() {
#ifdef PINYINIME_SERVICE_MANAGER_TESTING
        return unique_handle(OpenEventW(
            SYNCHRONIZE, FALSE, g_test_configuration.ready_event.c_str()));
#else
        unique_handle h(OpenEventW(
            SYNCHRONIZE, FALSE, PinyinIME_SERVICE_READY_EVENT));
        if (!h.valid()) {
            h.reset(OpenEventW(
                SYNCHRONIZE, FALSE, PinyinIME_SERVICE_READY_EVENT_FALLBACK));
        }
        return h;
#endif
    }

    static bool resetOneEvent(const std::wstring& name,
                              std::wstring* error) {
        if (name.empty()) {
            if (error != nullptr) *error = L"服务就绪事件名称为空";
            return false;
        }
        unique_handle h(OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str()));
        if (!h.valid()) {
            const DWORD openError = GetLastError();
            if (openError == ERROR_FILE_NOT_FOUND ||
                openError == ERROR_PATH_NOT_FOUND) {
                return true;
            }
            if (error != nullptr) {
                *error = L"无法打开服务就绪事件 " + name + L": " +
                         Win32ErrorText(openError);
            }
            return false;
        }
        if (!ResetEvent(h.get())) {
            if (error != nullptr) {
                *error = L"无法清除旧的服务就绪事件 " + name + L": " +
                         Win32ErrorText(GetLastError());
            }
            return false;
        }
        return true;
    }

    static bool signalStopEvents() {
        auto signalOne = [](const wchar_t* name) -> bool {
            unique_handle h(OpenEventW(EVENT_MODIFY_STATE, FALSE, name));
            if (!h.valid()) return false;
            return SetEvent(h.get()) != FALSE;
        };
#ifdef PINYINIME_SERVICE_MANAGER_TESTING
        return signalOne(g_test_configuration.stop_event.c_str());
#else
        bool signaled = signalOne(PinyinIME_SERVICE_STOP_EVENT);
        signaled = signalOne(PinyinIME_SERVICE_STOP_EVENT_FALLBACK) || signaled;
        return signaled;
#endif
    }

    static std::vector<ServiceProcess> FindServiceProcesses(
            std::wstring* error = nullptr) {
        if (error != nullptr) error->clear();
        std::vector<ServiceProcess> result;
        const std::wstring processName = serviceProcessName();
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) {
            if (error != nullptr) {
                *error = L"无法枚举词库服务进程: " + Win32ErrorText(GetLastError());
            }
            return result;
        }
        PROCESSENTRY32W entry = {};
        entry.dwSize = sizeof(entry);
        if (!Process32FirstW(snapshot, &entry)) {
            const DWORD enumError = GetLastError();
            if (enumError != ERROR_NO_MORE_FILES && error != nullptr) {
                *error = L"无法读取词库服务进程列表: " +
                         Win32ErrorText(enumError);
            }
            CloseHandle(snapshot);
            return result;
        }
        do {
            if (_wcsicmp(entry.szExeFile, processName.c_str()) != 0) {
                continue;
            }
            if (entry.th32ProcessID == GetCurrentProcessId()) continue;

            unique_handle process(OpenProcess(
                PROCESS_TERMINATE | SYNCHRONIZE |
                    PROCESS_QUERY_LIMITED_INFORMATION,
                FALSE, entry.th32ProcessID));
            if (!process.valid()) {
                process.reset(OpenProcess(
                    SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                    FALSE, entry.th32ProcessID));
            }
            ServiceProcess item;
            item.pid = entry.th32ProcessID;
            item.handle = std::move(process);
            result.push_back(std::move(item));
        } while (Process32NextW(snapshot, &entry));
        const DWORD enumError = GetLastError();
        if (enumError != ERROR_NO_MORE_FILES && error != nullptr) {
            *error = L"枚举词库服务进程时失败: " + Win32ErrorText(enumError);
        }
        CloseHandle(snapshot);
        return result;
    }

    static bool processMatchesServiceName(HANDLE process) {
        if (!process) return false;
        wchar_t image[MAX_PATH * 4] = {};
        DWORD length = static_cast<DWORD>(sizeof(image) / sizeof(image[0]));
        if (!QueryFullProcessImageNameW(process, 0, image, &length) ||
            length == 0) {
            // Refuse to kill a PID we cannot verify after reopening by number.
            return false;
        }
        std::wstring path(image, length);
        const size_t slash = path.find_last_of(L"\\/");
        const std::wstring base =
            slash == std::wstring::npos ? path : path.substr(slash + 1);
        return _wcsicmp(base.c_str(), serviceProcessName().c_str()) == 0;
    }

    static bool enableDebugPrivilege() {
        unique_handle token;
        HANDLE raw = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(),
                              TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &raw)) {
            return false;
        }
        token.reset(raw);
        LUID luid = {};
        if (!LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) return false;
        TOKEN_PRIVILEGES privileges = {};
        privileges.PrivilegeCount = 1;
        privileges.Privileges[0].Luid = luid;
        privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        if (!AdjustTokenPrivileges(token.get(), FALSE, &privileges,
                                   sizeof(privileges), nullptr, nullptr)) {
            return false;
        }
        return GetLastError() == ERROR_SUCCESS;
    }

    static bool terminateServiceProcesses(
            const std::vector<ServiceProcess>& processes,
            std::wstring* error) {
        if (error != nullptr) error->clear();
        bool enabledDebug = false;
        bool failed = false;

        auto terminateOne = [&](const ServiceProcess& item,
                                bool allowPrivilegeEnable) -> bool {
            if (item.handle.valid() &&
                WaitForSingleObject(item.handle.get(), 0) == WAIT_OBJECT_0) {
                return true;
            }
            unique_handle target(OpenProcess(
                PROCESS_TERMINATE | SYNCHRONIZE |
                    PROCESS_QUERY_LIMITED_INFORMATION,
                FALSE, item.pid));
            if (!target.valid()) {
                target.reset(OpenProcess(
                    PROCESS_TERMINATE | SYNCHRONIZE, FALSE, item.pid));
            }
            DWORD openError = target.valid() ? ERROR_SUCCESS : GetLastError();
            if (!target.valid() && allowPrivilegeEnable &&
                (openError == ERROR_ACCESS_DENIED ||
                 openError == ERROR_PRIVILEGE_NOT_HELD)) {
                if (!enabledDebug) enabledDebug = enableDebugPrivilege();
                if (enabledDebug) {
                    target.reset(OpenProcess(
                        PROCESS_TERMINATE | SYNCHRONIZE |
                            PROCESS_QUERY_LIMITED_INFORMATION,
                        FALSE, item.pid));
                    if (!target.valid()) openError = GetLastError();
                }
            }
            if (!target.valid()) {
                if (item.handle.valid() &&
                    WaitForSingleObject(item.handle.get(), 0) == WAIT_OBJECT_0) {
                    return true;
                }
                if (error != nullptr) {
                    if (!error->empty()) *error += L"; ";
                    *error += L"无法打开词库服务进程 " +
                              std::to_wstring(item.pid) + L": " +
                              Win32ErrorText(openError);
                }
                return false;
            }
            if (WaitForSingleObject(target.get(), 0) == WAIT_OBJECT_0) {
                return true;
            }
            if (!processMatchesServiceName(target.get())) {
                if (item.handle.valid() &&
                    WaitForSingleObject(item.handle.get(), 0) == WAIT_OBJECT_0) {
                    return true;
                }
                if (error != nullptr) {
                    if (!error->empty()) *error += L"; ";
                    *error += L"拒绝结束无法确认名称的进程 " +
                              std::to_wstring(item.pid);
                }
                return false;
            }
            if (!TerminateProcess(target.get(), 1)) {
                const DWORD terminateError = GetLastError();
                if (item.handle.valid() &&
                    WaitForSingleObject(item.handle.get(), 0) == WAIT_OBJECT_0) {
                    return true;
                }
                if (error != nullptr) {
                    if (!error->empty()) *error += L"; ";
                    *error += L"无法结束词库服务进程 " +
                              std::to_wstring(item.pid) + L": " +
                              Win32ErrorText(terminateError);
                }
                return false;
            }
            WaitForSingleObject(target.get(), 3000);
            return true;
        };

        for (const ServiceProcess& item : processes) {
            if (!terminateOne(item, true)) failed = true;
        }
        return !failed;
    }
};
