// installer/uninstall_flow.h — shared explicit-uninstall implementation used by
// both uninstaller.exe and the replacement-install path in installer.exe.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "installer_common.h"
#include "../exe/registration.h"
#include "../exe/service_manager.h"

namespace installer {

using UninstallProgressSink =
    std::function<void(int, const std::wstring&, const std::wstring&)>;

struct UninstallOptions {
    // Never remove %ProgramData%\PinyinIME when true. Replacement installs set
    // this so settings.json, user.dict, logs and compiled dictionary data remain.
    bool preserveData = false;
    // Replacement installs keep captured apps/explorer closed until the fresh
    // copy and registration finish in the outer installer.
    bool restartApplicationsAfter = true;
    // Replacement installs must finish removing the old tree synchronously. A
    // reboot-pending delete must never be followed by writing new files into the
    // same paths.
    bool allowRebootCleanup = true;
    // The installer has already shown the single replacement warning dialog;
    // the inner uninstall pass only acts as a backstop if a lock reappears.
    bool forceOccupiedWithoutPrompt = false;
};

// Directly unregister the x64/x86 TSF+COM services, the IMM32 compatibility
// entry, the machine-wide dictionary service task, and legacy user startup
// entries. This intentionally does not depend on PinyinIME.exe so a broken
// previous installation can still be removed.
inline std::wstring UnregisterInputMethodComponents(
        const std::wstring& installDir) {
    std::wstring warnings;
    auto appendWarning = [&](const wchar_t* message) {
        if (!warnings.empty()) warnings += L"\r\n";
        warnings += message;
    };

    HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInitialized = SUCCEEDED(comResult);

    if (ServiceManager::isServiceRunning() && !ServiceManager::stopService(8000)) {
        appendWarning(L"后台词库服务未能正常停止");
    }
    if (!ServiceManager::uninstallAutoStart()) {
        appendWarning(L"开机启动任务未能完全删除");
    }
    {
        HKEY runKey = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                0, KEY_SET_VALUE, &runKey) == ERROR_SUCCESS) {
            RegDeleteValueW(runKey, L"PinyinIMEHelper");
            RegCloseKey(runKey);
        }
    }
    const TsfRegistrationResult registration = UnregisterTsfInstallation(installDir);
    if (registration.primaryRequired && FAILED(registration.primary)) {
        appendWarning(L"原生架构 TSF / COM 注册未能完全注销");
    }
    if (registration.wow32Required && FAILED(registration.wow32)) {
        appendWarning(L"32 位 WOW64 TSF / COM 注册未能完全注销");
    }
    if (registration.legacyRequired && FAILED(registration.legacy)) {
        appendWarning(L"32 位 IMM32 输入法注册未能完全注销");
    }

    // UnregisterTsfInstallation already sweeps the applicable COM views.
    // Keep a second explicit sweep for stale keys left by older releases.
    const HRESULT cleanNative = pinyin_tsf::UnregisterComServerClassInView(false);
    if (FAILED(cleanNative)) appendWarning(L"原生 COM 类注册信息未能完全删除");
    if (pinyin_platform::CurrentPlatform().native_architecture !=
        pinyin_platform::Architecture::X86) {
        const HRESULT cleanWow = pinyin_tsf::UnregisterComServerClassInView(true);
        if (FAILED(cleanWow)) appendWarning(L"32 位 COM 类注册信息未能完全删除");
    }

    if (comInitialized) CoUninitialize();
    return warnings;
}

inline bool PerformUninstallCore(const std::wstring& requestedDirectory,
                                 const UninstallOptions& options,
                                 HWND owner,
                                 const UninstallProgressSink& sink,
                                 std::wstring& error,
                                 bool& rebootRequired,
                                 bool& explorerRestartWarning) {
    error.clear();
    rebootRequired = false;
    explorerRestartWarning = false;

    const std::wstring installDir = NormalizeDir(requestedDirectory);
    if (installDir.empty() || installDir.size() <= 3) {
        error = L"卸载路径无效";
        return false;
    }
    const DWORD installAttributes = GetFileAttributesW(installDir.c_str());
    if (installAttributes == INVALID_FILE_ATTRIBUTES ||
        !(installAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        error = L"安装目录不存在，卸载未完成";
        return false;
    }
    if (installAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        error = L"安装目录是链接或重解析点，已拒绝卸载以保护系统文件";
        return false;
    }

    auto report = [&](int percent, const std::wstring& status,
                      const std::wstring& line) {
        if (sink) sink(percent, status, line);
    };

    report(4, L"正在停止后台服务...", L"停止 PinyinIMEDictService.exe");
    StopServiceBestEffort(installDir);

    std::vector<std::wstring> lockedResources = {
        pinyin_paths::JoinPath(installDir, L"PinyinIME.exe"),
        pinyin_paths::JoinPath(installDir, L"PinyinIMEDictService.exe"),
        pinyin_paths::JoinPath(installDir, L"uninstaller.exe")
    };
    for (const wchar_t* name : {pinyin_platform::kTsfDllX86,
                                pinyin_platform::kTsfDllX64,
                                pinyin_platform::kTsfDllArm64,
                                pinyin_platform::kTsfDllArm64X,
                                pinyin_platform::kImeX86,
                                L"PinyinIMETSF.dll",
                                L"PinyinIMETSF32.dll",
                                L"PinyinIMEIMM32.ime"}) {
        const std::wstring path = pinyin_paths::JoinPath(installDir, name);
        if (FileExists(path)) lockedResources.push_back(path);
    }
    const std::wstring legacyImeDirectory = pinyin_tsf::LegacyImeSystemDirectory();
    for (const wchar_t* name : {pinyin_platform::kImeX86,
                                pinyin_platform::kLegacyIme32,
                                pinyin_platform::kOlderIme32}) {
        const std::wstring path = pinyin_paths::JoinPath(legacyImeDirectory, name);
        if (FileExists(path)) lockedResources.push_back(path);
    }
    RestartManagerSession restartManager;
    if (!restartManager.Open(lockedResources)) {
        error = L"无法检查文件占用，卸载未完成";
        return false;
    }
    report(10, L"正在检查文件占用...", L"调用 Restart Manager");
    const RestartManagerSession::Resolution resolution =
        restartManager.Resolve(owner, L"卸载", true, nullptr, false,
                               options.forceOccupiedWithoutPrompt);
    if (resolution == RestartManagerSession::Resolution::Cancelled) {
        error = L"用户取消了卸载，卸载未完成";
        return false;
    }
    if (resolution == RestartManagerSession::Resolution::Failed) {
        error = L"无法处理文件占用，卸载未完成";
        return false;
    }
    if (resolution == RestartManagerSession::Resolution::RebootCleanup) {
        if (!options.allowRebootCleanup) {
            error = L"旧版本文件仍被占用，无法立即卸载；请先重启 Windows 后重试";
            return false;
        }
        if (!restartManager.ScheduleRegisteredResourcesForReboot()) {
            error = L"无法安排重启后清理占用文件，卸载未完成";
            return false;
        }
        rebootRequired = true;
    }

    report(24, L"正在注销输入法组件...", L"COM / TSF / IMM32 / 开机启动任务");
    std::wstring shortcutWarnings;
    if (!RemoveApplicationShortcuts(&shortcutWarnings)) {
        OutputDebugStringW(L"[Uninstall] Failed to remove one or more shortcuts.\n");
    }
    std::wstring unregisterWarnings = UnregisterInputMethodComponents(installDir);
    if (!shortcutWarnings.empty()) {
        if (!unregisterWarnings.empty()) unregisterWarnings += L"\r\n";
        unregisterWarnings += shortcutWarnings;
    }
    if (!unregisterWarnings.empty()) {
        report(42, L"输入法组件已注销，存在警告", unregisterWarnings);
    } else {
        report(42, L"输入法组件注销完成", L"COM / TSF / IMM32 / 开机启动任务已清理");
    }

    // If explorer.exe was force-closed and Windows relaunched it before the
    // delete phase, close that replacement shell again so it cannot re-lock
    // architecture-specific TSF DLLs. The captured original identity is restored later when
    // restartApplicationsAfter is enabled.
    restartManager.CloseRestartedExplorers();

    report(46, L"正在删除安装文件...", installDir);
    size_t cleanupFailures = 0;
    size_t pending = 0;
    if (options.allowRebootCleanup) {
        pending = DeleteTreeWithRebootFallback(installDir, rebootRequired,
                                               &cleanupFailures);
        if (pending > 0) {
            report(68, L"正在安排重启后删除...",
                   L"部分安装文件将在重启后删除");
        }
    } else {
        size_t immediateFailures = 0;
        if (!DeleteTreeImmediately(installDir, &immediateFailures)) {
            cleanupFailures += immediateFailures == 0 ? 1 : immediateFailures;
            error = L"无法立即删除旧版本安装文件，安装已停止；请关闭占用程序后重试";
            return false;
        }
    }

    // This transient state is not user data. Clearing it breaks a stuck
    // PendingReboot/RepairRequired loop before the clean installation begins.
    std::wstring installStateError;
    if (!install_state::Remove(install_state::DefaultPath(), &installStateError)) {
        ++cleanupFailures;
        report(72, L"无法清理待安装状态", installStateError);
    }

    if (!options.preserveData) {
        report(76, L"正在删除用户设置和词库...",
               pinyin_paths::GetPinyinDataDirectoryW());
        if (options.allowRebootCleanup) {
            pending += DeleteTreeWithRebootFallback(
                pinyin_paths::GetPinyinDataDirectoryW(), rebootRequired,
                &cleanupFailures);
        } else {
            size_t immediateFailures = 0;
            if (!DeleteTreeImmediately(pinyin_paths::GetPinyinDataDirectoryW(),
                                       &immediateFailures)) {
                cleanupFailures += immediateFailures == 0 ? 1 : immediateFailures;
            }
        }
        if (pending > 0) {
            report(94, L"正在安排重启后删除...", L"部分数据文件将在重启后删除");
        }
    } else {
        report(94, L"正在保留用户设置和词库...",
               pinyin_paths::GetPinyinDataDirectoryW());
    }

    if (cleanupFailures > 0) {
        error = L"部分文件既无法删除，也无法安排重启后清理，卸载未完成";
        return false;
    }

    report(96, L"正在删除卸载信息...",
           L"HKLM\\...\\Uninstall\\PinyinIME");
    DeleteUninstallEntry();

    if (options.restartApplicationsAfter) {
        explorerRestartWarning = !restartManager.RestartApplications();
        report(100, L"卸载完成",
               explorerRestartWarning
                   ? L"部分程序未能自动恢复"
                   : (rebootRequired ? L"部分文件将在下次重启时删除"
                                     : L"清理成功"));
    } else {
        // The outer replacement installer owns restarting explorer/apps only
        // after the fresh version is copied, compiled and registered.
        restartManager.DisableRestart();
        explorerRestartWarning = false;
        report(100, L"旧版本已卸载",
               L"用户设置和词库已保留，准备重新安装");
    }
    return true;
}

} // namespace installer