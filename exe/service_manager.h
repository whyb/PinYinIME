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
//   a) Windows Task Scheduler 触发器 (用户登录时自动启动, 主要方式)
//   b) 注册/安装过程中由 PinyinIME.exe 启动
//   c) 手动命令行: PinyinIMEDictService.exe
//
#pragma once
#include <windows.h>
#include <tlhelp32.h>
#include <taskschd.h>
#include <comdef.h>
#include "task_scheduler.h"
#include <algorithm>
#include <string>
#include <vector>
#include "../shared/ime_ipc.h"
#include "../shared/runtime_paths.h"
#include "../shared/unique_handle.h"

#pragma comment(lib, "taskschd.lib")

// ═══════════════════════════════════════════════════════════════════════════
//  Service lifecycle management
// ═══════════════════════════════════════════════════════════════════════════

class ServiceManager {
public:
    // ── 检查服务是否已在运行 ────────────────────────────────────────────
    //
    // 通过尝试打开服务单实例互斥量来判断。
    // 服务在启动时会创建 PinyinIME_DICT_SERVICE_MUTEX。

    static bool isServiceRunning() {
        unique_handle hMutex(OpenMutexW(SYNCHRONIZE, FALSE,
                                         PinyinIME_DICT_SERVICE_MUTEX));
        return hMutex.valid();
    }

    // ── 等待服务就绪 ────────────────────────────────────────────────────
    //
    // 服务在 dict.bin 加载完成 + IPC channel 创建完毕后会
    // 设置 PinyinIME_SERVICE_READY_EVENT 全局事件。
    //
    // timeoutMs: 最长等待毫秒数 (默认 30 秒, 足够加载 dict.bin)
    // 返回 true 表示服务已就绪

    static bool waitForServiceReadyForProcess(HANDLE processHandle,
                                              DWORD timeoutMs = 30000) {
        // Prefer the machine-wide event used by the SYSTEM boot task. Keep a
        // Local fallback for older/portable builds.
        auto tryOpen = []() -> unique_handle {
            unique_handle h(OpenEventW(SYNCHRONIZE, FALSE, PinyinIME_SERVICE_READY_EVENT));
            if (!h.valid()) {
                h.reset(OpenEventW(SYNCHRONIZE, FALSE, L"Local\\PinyinIME_ServiceReady"));
            }
            return h;
        };
        auto processExited = [&]() {
            return processHandle &&
                   WaitForSingleObject(processHandle, 0) == WAIT_OBJECT_0;
        };

        unique_handle hReady = tryOpen();
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        while (GetTickCount64() < deadline) {
            if (processExited()) return false;
            if (!hReady.valid()) hReady = tryOpen();
            if (hReady.valid()) {
                HANDLE handles[2] = {hReady.get(), processHandle};
                const DWORD count = processHandle ? 2 : 1;
                const DWORD result = WaitForMultipleObjects(
                    count, handles, FALSE, 50);
                if (result == WAIT_OBJECT_0) {
                    if (processExited()) return false;
                    if (isServiceRunning()) return true;
                    // A stale event from an older service can still be
                    // signaled. Clear it and keep waiting for the new process
                    // to create the service mutex and publish Ready.
                    ResetEvent(hReady.get());
                }
                if (processHandle && result == WAIT_OBJECT_0 + 1) return false;
                if (result == WAIT_FAILED) return false;
            } else {
                Sleep(100);
            }
        }
        return false;
    }

    static bool resetServiceReadyEventBestEffort(std::wstring* error = nullptr) {
        auto reset = [&](const wchar_t* name) -> bool {
            HANDLE h = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
            if (!h) {
                const DWORD openError = GetLastError();
                if (openError == ERROR_FILE_NOT_FOUND) return true;
                if (error != nullptr) {
                    wchar_t buffer[64] = {};
                    swprintf_s(buffer, L" (%lu)", openError);
                    *error = std::wstring(L"无法打开服务就绪事件") + buffer;
                }
                return false;
            }
            const BOOL resetOk = ResetEvent(h);
            const DWORD resetError = resetOk ? ERROR_SUCCESS : GetLastError();
            CloseHandle(h);
            if (!resetOk) {
                if (error != nullptr) {
                    wchar_t buffer[64] = {};
                    swprintf_s(buffer, L" (%lu)", resetError);
                    *error = std::wstring(L"无法清除旧的服务就绪事件") + buffer;
                }
                return false;
            }
            return true;
        };
        bool ok = reset(PinyinIME_SERVICE_READY_EVENT);
        ok = reset(L"Local\\PinyinIME_ServiceReady") && ok;
        return ok;
    }
    // ── 启动服务进程 ────────────────────────────────────────────────────
    //
    // 启动 PinyinIMEDictService.exe。
    // exeDir: PinyinIME.exe 所在目录 (服务 exe 也在同一目录)
    //
    // 返回服务进程的 HANDLE (调用方负责 CloseHandle)
    // 或 nullptr 表示启动失败

    static HANDLE startService(const std::wstring& exeDir,
                               std::wstring* error = nullptr) {
        std::wstring dir = exeDir;
        while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
            dir.pop_back();
        }
        const std::wstring servicePath = dir + L"\\" + PinyinIME_DICT_SERVICE_EXE;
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
            exeDir.c_str(), &si, &pi);
        if (!ok) {
            const DWORD code = GetLastError();
            if (error != nullptr) {
                wchar_t buffer[64] = {};
                swprintf_s(buffer, L" (%lu)", code);
                *error = std::wstring(L"无法启动词库服务进程") + buffer;
            }
            OutputDebugStringW(L"[PinyinIME] Failed to start dict service\n");
            return nullptr;
        }
        CloseHandle(pi.hThread);
        return pi.hProcess;
    }
    // ── 确保服务正在运行 (强制重启模式) ─────────────────────────────────
    //
    // 不管当前状态如何: 先停止旧实例, 再启动新实例。
    // 这消除了僵尸互斥量 / 残留进程带来的各种边界情况。

    static bool ensureServiceRunning(const std::wstring& exeDir,
                                     std::wstring* error = nullptr) {
        if (isServiceRunning()) {
            OutputDebugStringW(L"[PinyinIME] Stopping existing dict service instance...\n");
            if (!stopService(8000, exeDir) || isServiceRunning()) {
                if (error != nullptr) *error = L"无法停止旧词库服务进程";
                OutputDebugStringW(L"[PinyinIME] Failed to stop existing dict service\n");
                return false;
            }
            Sleep(200);
        }
        if (isServiceRunning()) {
            if (error != nullptr) *error = L"旧词库服务仍占用单实例互斥量";
            return false;
        }
        if (!resetServiceReadyEventBestEffort(error)) return false;
        OutputDebugStringW(L"[PinyinIME] Starting dict service...\n");
        HANDLE hProcess = startService(exeDir, error);
        if (!hProcess) return false;
        const bool ready = waitForServiceReadyForProcess(hProcess, 30000);
        if (!ready && error != nullptr) {
            *error = L"新词库服务在 30 秒内未就绪";
        }
        if (ready) {
            OutputDebugStringW(L"[PinyinIME] Dict service started and ready\n");
        } else {
            OutputDebugStringW(L"[PinyinIME] Dict service failed to become ready\n");
        }
        CloseHandle(hProcess);
        const bool running = isServiceRunning();
        if (ready && !running && error != nullptr) {
            *error = L"新词库服务就绪后立即退出";
        }
        return ready && running;
    }
    // ── 注册开机自启 (Task Scheduler) ───────────────────────────────────
    //
    // 通过 Windows Task Scheduler 2.0 COM API 注册登录时自动启动服务的任务。
    //
    // 触发器: TASK_TRIGGER_LOGON (用户登录时触发)
    // 执行动作: 启动 PinyinIMEDictService.exe
    // WorkingDirectory: 设置为 exe 所在目录 (避免 CWD 默认变成 System32)
    //
    // 服务通过 GetModuleFileNameW 找到自身路径并加载 dict.bin,
    // 但设置 WorkingDirectory 可以确保子进程 (dict_compiler.exe)
    // 和相对路径依赖在正确的目录下运行。
    //
    // 返回 true 表示注册成功

    static bool installAutoStart(const std::wstring& exeDir,
                                 std::wstring* error = nullptr) {
        std::wstring dir = exeDir;
        while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
            dir.pop_back();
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
    //   1. Signal the named stop event → service exits gracefully via
    //      its WaitForMultipleObjects loop.
    //   2. If the service doesn't exit within timeout, enumerate processes
    //      and terminate PinyinIMEDictService.exe directly.
    //
    // Returns true if the service is confirmed stopped.

    static bool stopService(DWORD timeoutMs = 5000,
                            const std::wstring& expectedDirectory = {}) {
        if (!isServiceRunning()) return true;

        {
            unique_handle hStopEvent(
                OpenEventW(EVENT_MODIFY_STATE, FALSE, PinyinIME_SERVICE_STOP_EVENT));
            if (!hStopEvent.valid()) {
                hStopEvent.reset(OpenEventW(
                    EVENT_MODIFY_STATE, FALSE, L"Local\\PinyinIME_EvtStop"));
            }
            if (hStopEvent.valid()) SetEvent(hStopEvent.get());
        }

        DWORD elapsed = 0;
        while (elapsed < timeoutMs) {
            Sleep(200);
            elapsed += 200;
            if (!isServiceRunning()) return true;
        }

        const DWORD svcPid = findServiceProcessId(expectedDirectory);
        if (svcPid == 0) return !isServiceRunning();
        unique_handle hProc(OpenProcess(
            PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, svcPid));
        if (!hProc.valid()) return false;
        if (!TerminateProcess(hProc.get(), 0)) return false;
        WaitForSingleObject(hProc.get(), 3000);
        return !isServiceRunning();
    }
private:
    // Find the PID of PinyinIMEDictService.exe by enumerating processes.
    static bool PathWithinDirectory(const std::wstring& path,
                                    const std::wstring& directory) {
        if (path.empty() || directory.empty()) return false;
        std::wstring dir = directory;
        while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
            dir.pop_back();
        }
        std::wstring normalized = path;
        while (!normalized.empty() &&
               (normalized.back() == L'\\' || normalized.back() == L'/')) {
            normalized.pop_back();
        }
        if (normalized.size() < dir.size()) return false;
        if (_wcsnicmp(normalized.c_str(), dir.c_str(), dir.size()) != 0) return false;
        return normalized.size() == dir.size() ||
               normalized[dir.size()] == L'\\' || normalized[dir.size()] == L'/';
    }

    static DWORD findServiceProcessId(const std::wstring& expectedDirectory) {
        std::wstring allowedDirectory = expectedDirectory;
        if (allowedDirectory.empty()) {
            allowedDirectory = pinyin_paths::ModuleDirectoryW();
        }
        DWORD pid = 0;
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return 0;
        PROCESSENTRY32W entry = {};
        entry.dwSize = sizeof(entry);
        if (Process32FirstW(snapshot, &entry)) {
            do {
                if (_wcsicmp(entry.szExeFile, PinyinIME_DICT_SERVICE_EXE) != 0) {
                    continue;
                }
                unique_handle process(OpenProcess(
                    PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
                if (!process.valid()) continue;
                wchar_t image[MAX_PATH] = {};
                DWORD length = MAX_PATH;
                if (QueryFullProcessImageNameW(process.get(), 0, image, &length) &&
                    PathWithinDirectory(image, allowedDirectory)) {
                    pid = entry.th32ProcessID;
                    break;
                }
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
        return pid;
    }
public:
};
