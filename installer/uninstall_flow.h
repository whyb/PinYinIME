#pragma once
// installer/uninstall_flow.h - explicit uninstall used by uninstaller.exe.
//
// Uninstall first removes registration (so no new process can load the IME),
// then stops our own service/task, removes shortcuts, and only afterwards
// deletes unique version directories and stable paths through RemoveOrDefer.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "../shared/file_operations.h"
#include "../shared/install_state.h"
#include "../shared/runtime_paths.h"
#include "../shared/tsf_registration.h"
#include "install_transaction.h"
#include "security_helpers.h"
#include "shortcuts.h"
#include "transaction_utils.h"
#include "user_context.h"

namespace installer {

using UninstallProgressSink =
    std::function<void(int, const std::wstring&, const std::wstring&)>;

struct UninstallOptions {
    bool preserveData = true;
};

inline std::wstring ResolveUninstallRoot(const std::wstring& requested) {
    std::wstring normalized;
    if (!requested.empty() &&
        installer_security::NormalizeLocalPath(
            requested, &normalized, nullptr, true)) {
        const std::wstring derived =
            pinyin_paths::GetPinyinInstallRootFromVersionDirectory(normalized);
        if (!derived.empty()) return installer_tx::NormalizeDir(derived);
        if (!installer_tx::DirExists(normalized) &&
            _wcsicmp(installer_tx::FileName(normalized).c_str(), L"uninstaller.exe") == 0) {
            normalized = installer_tx::ParentDir(normalized);
        }
        if (!normalized.empty()) return installer_tx::NormalizeDir(normalized);
    }
    std::wstring location = installer_tx::ReadRegistryString(
        HKEY_LOCAL_MACHINE, installer_tx::kUninstallKeyPath,
        L"InstallLocation", installer_tx::UninstallViewFlags());
    location = installer_tx::NormalizeDir(location);
    if (!location.empty()) return location;
    return pinyin_paths::GetPinyinInstallRootW();
}

inline std::wstring InstalledVersionDirectoryFromRegistry() {
    std::wstring path = installer_tx::ReadRegistryString(
        HKEY_LOCAL_MACHINE, installer_tx::kUninstallKeyPath,
        L"CurrentVersionDir", installer_tx::UninstallViewFlags());
    if (path.empty()) {
        path = installer_tx::ReadRegistryString(
            HKEY_LOCAL_MACHINE, installer_tx::kUninstallKeyPath,
            L"InstallLocation", installer_tx::UninstallViewFlags());
    }
    return installer_tx::NormalizeDir(path);
}

inline bool ReadPendingUninstallPreserveChoice(const std::wstring& installRoot,
                                               bool* preserve,
                                               bool* found) {
    if (preserve == nullptr || found == nullptr) return false;
    *preserve = true;
    *found = false;
    const std::wstring statePath =
        installer_tx::StatePathFor(installer_tx::NormalizeDir(installRoot));
    install_state::Record record;
    bool present = false;
    std::wstring error;
    if (!installer_tx::LoadStateIfPresent(statePath, &record, &present, &error)) {
        return false;
    }
    if (present &&
        (record.state == install_state::State::Uninstalling ||
         record.state == install_state::State::UninstallPendingReboot)) {
        *preserve = record.preserve_user_data;
        *found = true;
    }
    return true;
}

inline std::wstring FindPinyinExecutable(const std::wstring& root,
                                         const std::wstring& currentVersionDir) {
    if (!currentVersionDir.empty()) {
        const std::wstring candidate =
            pinyin_paths::JoinPath(currentVersionDir, L"PinyinIME.exe");
        if (installer_tx::FileExists(candidate)) return candidate;
    }
    const std::wstring flat = pinyin_paths::JoinPath(root, L"PinyinIME.exe");
    if (installer_tx::FileExists(flat)) return flat;
    const std::wstring versions = pinyin_paths::JoinPath(root, L"versions");
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(
        pinyin_paths::JoinPath(versions, L"*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return {};
    std::wstring found;
    do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (wcscmp(data.cFileName, L".") == 0 ||
            wcscmp(data.cFileName, L"..") == 0) continue;
        const std::wstring candidate = pinyin_paths::JoinPath(
            pinyin_paths::JoinPath(versions, data.cFileName), L"PinyinIME.exe");
        if (installer_tx::FileExists(candidate)) {
            found = candidate;
            break;
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return found;
}

inline bool CurrentProcessIsInteractiveUser() {
    std::wstring currentSid;
    if (!installer_user_context::CurrentUserSid(&currentSid, nullptr)) return false;
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || session == 0) {
        return false;
    }
    std::wstring sessionSid;
    if (!installer_user_context::SessionUserSid(
            session, &sessionSid, nullptr, nullptr)) {
        return false;
    }
    return _wcsicmp(currentSid.c_str(), sessionSid.c_str()) == 0;
}

inline bool InvokeUserCleanup(const std::wstring& root,
                              const std::wstring& currentVersionDir,
                              std::wstring* detail = nullptr) {
    if (detail != nullptr) detail->clear();
    const std::wstring helper = FindPinyinExecutable(root, currentVersionDir);
    if (!helper.empty()) {
        const std::wstring helperDir = installer_tx::ParentDir(helper);
        const std::wstring args =
            L"--maintenance-user-cleanup --install-root " +
            pinyin_paths::QuoteCommandLineArgument(root) +
            L" --version-dir " + pinyin_paths::QuoteCommandLineArgument(helperDir);
        DWORD exitCode = 1;
        std::wstring error;
        if (installer_user_context::RunForActiveInteractiveUser(
                helper, args, helperDir, 60000, &exitCode, &error)) {
            return true;
        }
        if (detail != nullptr) *detail = error;
    }
    // Damaged installs may have no PinyinIME.exe. Only touch HKCU when this
    // process is provably running as the actual interactive user.
    if (!CurrentProcessIsInteractiveUser()) {
        if (detail != nullptr) {
            *detail = L"无法确定实际交互用户，未清理其 HKCU/快捷方式";
        }
        return false;
    }
    HKEY run = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &run) == ERROR_SUCCESS) {
        RegDeleteValueW(run, L"PinyinIMEHelper");
        RegCloseKey(run);
    }
    installer_shortcuts::RemoveCurrentUserShortcuts();
    pinyin_tsf::RemoveAllLegacyImeUserState();
    return true;
}

inline bool SafeRemoveTree(const std::wstring& root, size_t* deferredCount) {
    if (root.empty() || !installer_tx::DirExists(root)) return true;
    std::vector<std::wstring> files;
    std::vector<std::wstring> directories;
    pinyin_file_ops::CollectDirectoryFilesAndDirsPostOrder(root, &files, &directories);
    bool ok = true;
    for (const std::wstring& file : files) {
        SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(file.c_str())) continue;
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) continue;
        const pinyin_file_ops::RemoveResult removed =
            pinyin_file_ops::RemoveOrDefer(file, true);
        if (removed.outcome == pinyin_file_ops::RemoveOutcome::Deferred) {
            if (deferredCount != nullptr) ++*deferredCount;
        } else if (removed.outcome == pinyin_file_ops::RemoveOutcome::Failed) {
            ok = false;
        }
    }
    for (const std::wstring& directory : directories) {
        SetFileAttributesW(directory.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (RemoveDirectoryW(directory.c_str())) continue;
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) continue;
        // Do not schedule a reusable parent directory for reboot.
    }
    return ok;
}

inline void CleanupFlatProductEntries(const std::wstring& root,
                                      size_t* deferredCount) {
    if (root.empty() || !installer_tx::DirExists(root)) return;
    static const wchar_t* const kFiles[] = {
        L"PinyinIME.exe", L"PinyinIMEDictService.exe", L"dict_compiler.exe",
        L"PinyinIMETSFx86.dll", L"PinyinIMETSFx64.dll",
        L"PinyinIMETSFarm64.dll", L"PinyinIMETSFarm64x.dll",
        L"PinyinIMETSF.dll", L"PinyinIMETSF32.dll",
        L"PinyinIMEIMMx86.ime", L"PinyinIMEIMM32.ime", L"PinyinIME32.ime",
        L"LICENSE", L"TWEMOJI_LICENSE.md",
    };
    static const wchar_t* const kDirs[] = {
        L"cn_dicts", L"en_dicts", L"professional_dicts", L"opencc",
    };
    for (const wchar_t* name : kFiles) {
        const std::wstring path = pinyin_paths::JoinPath(root, name);
        if (!installer_tx::FileExists(path)) continue;
        const pinyin_file_ops::RemoveResult removed =
            pinyin_file_ops::RemoveOrDefer(path, true);
        if (removed.outcome == pinyin_file_ops::RemoveOutcome::Deferred &&
            deferredCount != nullptr) {
            ++*deferredCount;
        }
    }
    for (const wchar_t* name : kDirs) {
        const std::wstring path = pinyin_paths::JoinPath(root, name);
        if (!installer_tx::DirExists(path)) continue;
        // Old flat-layout DLLs may lazily read resources from these directories
        // until their host processes exit. Unique-name version dirs are never
        // touched here; these root resource directories are not reused by the
        // versioned layout, so deferring the whole tree is safe.
        const size_t scheduled = pinyin_file_ops::ScheduleTreeDeleteAtReboot(path);
        if (deferredCount != nullptr) *deferredCount += scheduled;
    }
}

inline bool RemoveDirectoryIfEmpty(const std::wstring& directory) {
    if (!installer_tx::DirExists(directory)) return true;
    return RemoveDirectoryW(directory.c_str()) != FALSE;
}

inline bool PerformUninstallCore(const std::wstring& requestedDirectory,
                                 const UninstallOptions& options,
                                 const UninstallProgressSink& sink,
                                 std::wstring& error,
                                 bool& rebootRequired) {
    error.clear();
    rebootRequired = false;
    auto report = [&](int percent, const std::wstring& status,
                      const std::wstring& line) {
        if (sink) sink(percent, status, line);
    };

    const std::wstring root = ResolveUninstallRoot(requestedDirectory);
    if (root.empty()) {
        error = L"无法确定卸载目录";
        return false;
    }
    std::wstring normalizedRoot;
    if (!installer_security::NormalizeLocalPath(
            root, &normalizedRoot, &error, true)) {
        return false;
    }
    std::wstring currentVersionDir = InstalledVersionDirectoryFromRegistry();
    if (currentVersionDir.empty() || currentVersionDir.size() <= 3) {
        currentVersionDir = normalizedRoot;
    }
    const std::wstring statePath = installer_tx::StatePathFor(normalizedRoot);

    installer_security::InstallerMutex mutex;
    if (!mutex.Acquire(&error)) return false;

    report(4, L"正在准备卸载...", normalizedRoot);
    size_t deferred = 0;
    std::wstring warning;

    pinyin_tasks::DeleteTask(pinyin_tasks::kInstallFinalizeTaskName, nullptr);
    pinyin_tasks::DeleteTask(pinyin_tasks::kUserFinalizeTaskName, nullptr);

    install_state::Record existing;
    bool statePresent = false;
    std::wstring stateError;
    if (installer_tx::LoadStateIfPresent(
            statePath, &existing, &statePresent, &stateError)) {
        for (const install_state::RenameRecord& rename : existing.pending_renames) {
            const std::wstring source = installer_tx::WidePath(rename.source_path);
            installer_tx::RemoveScheduledRenameBySource(source);
            pinyin_file_ops::RemoveOrDefer(source, true);
        }
        if (!existing.pending_renames.empty()) {
            pinyin_tasks::DeleteTask(pinyin_tasks::kInstallFinalizeTaskName, nullptr);
            pinyin_tasks::DeleteTask(pinyin_tasks::kUserFinalizeTaskName, nullptr);
        }
    }

    // Persist the uninstall transaction before the first destructive step.
    bool canWriteState = false;
    std::wstring preparedRoot;
    std::wstring maintenanceDir;
    canWriteState =
        installer_security::PrepareInstallRoot(normalizedRoot, &preparedRoot, nullptr) &&
        installer_security::PrepareMaintenanceDirectory(
            preparedRoot, &maintenanceDir, nullptr);
    if (canWriteState) normalizedRoot = preparedRoot;

    install_state::Record record;
    record.state = install_state::State::Uninstalling;
    record.operation = install_state::Operation::Uninstall;
    record.operation_id = pinyin_paths::Utf8FromWide(pinyin_file_ops::GuidHex());
    const std::wstring displayVersion = installer_tx::ReadRegistryString(
        HKEY_LOCAL_MACHINE, installer_tx::kUninstallKeyPath,
        L"DisplayVersion", installer_tx::UninstallViewFlags());
    record.version = displayVersion.empty()
        ? "unknown" : pinyin_paths::Utf8FromWide(displayVersion);
    std::wstring versionId = installer_tx::FileName(currentVersionDir);
    if (versionId.empty()) versionId = L"unknown";
    record.version_id = pinyin_paths::Utf8FromWide(versionId);
    record.install_root = pinyin_paths::Utf8FromWide(normalizedRoot);
    record.install_dir = pinyin_paths::Utf8FromWide(
        currentVersionDir.empty() ? normalizedRoot : currentVersionDir);
    record.dict_dir = pinyin_paths::Utf8FromWide(
        pinyin_paths::GetPinyinDictDirectoryForVersionW(versionId));
    record.preserve_user_data = options.preserveData;
    record.detail = "uninstall in progress";
    if (canWriteState) {
        installer_tx::SaveState(record, statePath, nullptr);
    }

    report(12, L"正在注销输入法组件...", L"COM / TSF / IMM32");
    std::wstring userCleanupDetail;
    if (!InvokeUserCleanup(normalizedRoot, currentVersionDir, &userCleanupDetail)) {
        if (!userCleanupDetail.empty()) warning = userCleanupDetail;
    }
    const TsfRegistrationResult registration =
        UnregisterTsfInstallation(currentVersionDir, false);
    if ((registration.primaryRequired && FAILED(registration.primary)) ||
        (registration.wow32Required && FAILED(registration.wow32)) ||
        (registration.legacyRequired && FAILED(registration.legacy))) {
        const std::wstring summary = TsfRegistrationSummary(registration);
        if (!warning.empty()) warning += L"\r\n";
        warning += L"部分 COM/TSF/IMM32 注册清理返回错误: " + summary;
    }
    pinyin_tsf::UnregisterComServerClassInView(false);
    if (pinyin_platform::CurrentPlatform().native_architecture !=
        pinyin_platform::Architecture::X86) {
        pinyin_tsf::UnregisterComServerClassInView(true);
    }

    report(24, L"正在停止后台服务...", L"PinyinIME Dict Service");
    std::wstring stopServiceDetail;
    if (!installer_tx::StopOwnService(normalizedRoot, &stopServiceDetail)) {
        if (!warning.empty()) warning += L"\r\n";
        warning += L"后台词库服务未能立即停止，相关文件将在重启后清理";
        if (!stopServiceDetail.empty()) warning += L": " + stopServiceDetail;
    }
    std::wstring taskError;
    if (!ServiceManager::uninstallAutoStart(&taskError)) {
        if (!warning.empty()) warning += L"\r\n";
        warning += taskError;
    }

    report(34, L"正在删除快捷方式...", L"开始菜单 / 桌面");
    installer_shortcuts::RemoveCommonShortcuts();
    if (CurrentProcessIsInteractiveUser()) {
        installer_shortcuts::RemoveCurrentUserShortcuts();
    }

    report(44, L"正在清理版本目录...", normalizedRoot);
    const std::wstring dictRoot = pinyin_paths::GetPinyinDictRootW();
    const std::wstring versionsRoot =
        pinyin_paths::JoinPath(normalizedRoot, L"versions");
    if (installer_tx::DirExists(versionsRoot)) {
        WIN32_FIND_DATAW data = {};
        HANDLE find = FindFirstFileW(
            pinyin_paths::JoinPath(versionsRoot, L"*").c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (wcscmp(data.cFileName, L".") == 0 ||
                    wcscmp(data.cFileName, L"..") == 0) continue;
                installer_tx::CleanupOneSupersededVersion(
                    pinyin_paths::JoinPath(versionsRoot, data.cFileName),
                    dictRoot, L"", &deferred);
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
    }
    if (!currentVersionDir.empty() &&
        !installer_tx::PathWithinDirectory(currentVersionDir, versionsRoot)) {
        installer_tx::CleanupOneSupersededVersion(
            currentVersionDir, dictRoot, L"", &deferred);
    }

    CleanupFlatProductEntries(normalizedRoot, &deferred);
    installer_tx::CleanupSystemDirectoryLeftovers(&deferred);

    const std::wstring uninstallerPath =
        pinyin_paths::JoinPath(normalizedRoot, L"uninstaller.exe");
    if (installer_tx::FileExists(uninstallerPath)) {
        const pinyin_file_ops::RemoveResult removed =
            pinyin_file_ops::RemoveOrDefer(uninstallerPath, true);
        if (removed.outcome == pinyin_file_ops::RemoveOutcome::Deferred) {
            ++deferred;
        } else if (removed.outcome == pinyin_file_ops::RemoveOutcome::Failed) {
            error = L"无法删除或改名 uninstaller.exe: " +
                    installer_tx::FormatWin32(removed.error);
            return false;
        }
    }

    const std::wstring legacyCookie = install_state::LegacyProgramDataPath();
    pinyin_file_ops::RemoveOrDefer(legacyCookie, true);

    report(64, L"正在处理用户数据...", pinyin_paths::GetPinyinDataDirectoryW());
    if (options.preserveData) {
        // dictRoot is reusable and must never be scheduled as a whole for
        // reboot deletion. Version-specific subdirectories were already
        // handled above; remove the root only when it is empty now.
        RemoveDirectoryW(dictRoot.c_str());
        const std::wstring oldDict =
            pinyin_paths::JoinPath(pinyin_paths::GetPinyinDataDirectoryW(), L"dicts");
        if (installer_tx::DirExists(oldDict) &&
            !SafeRemoveTree(oldDict, &deferred)) {
            error = L"无法清理旧词库目录";
            return false;
        }
    } else {
        if (!SafeRemoveTree(pinyin_paths::GetPinyinDataDirectoryW(), &deferred)) {
            error = L"无法清理用户设置和词库目录";
            return false;
        }
    }

    report(82, L"正在删除卸载注册表项...", installer_tx::kUninstallKeyPath);
    std::wstring registryError;
    if (!installer_tx::DeleteUninstallEntry(&registryError)) {
        if (!warning.empty()) warning += L"\r\n";
        warning += registryError;
    }

    // Cleaning the maintenance directory and the state file is the last step.
    if (canWriteState) {
        for (const wchar_t* child : {L"backups", L"staging"}) {
            const std::wstring path = pinyin_paths::JoinPath(maintenanceDir, child);
            if (installer_tx::DirExists(path)) SafeRemoveTree(path, &deferred);
        }
        WIN32_FIND_DATAW data = {};
        HANDLE find = FindFirstFileW(
            pinyin_paths::JoinPath(maintenanceDir, L"staging-*").c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    SafeRemoveTree(
                        pinyin_paths::JoinPath(maintenanceDir, data.cFileName),
                        &deferred);
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
        std::wstring stateRemoveError;
        if (!install_state::Remove(statePath, &stateRemoveError)) {
            error = stateRemoveError;
            return false;
        }
        RemoveDirectoryIfEmpty(maintenanceDir);
    }
    RemoveDirectoryIfEmpty(pinyin_paths::JoinPath(normalizedRoot, L"versions"));
    RemoveDirectoryIfEmpty(normalizedRoot);

    rebootRequired = deferred > 0;
    report(100, L"卸载完成", rebootRequired
        ? L"已卸载，残留文件将在下次重启时清除"
        : (warning.empty() ? L"组件、文件和注册信息已清理" : warning));
    if (!warning.empty() && deferred == 0) {
        report(100, L"卸载完成（部分组件有警告）", warning);
    }
    return true;
}

}  // namespace installer
