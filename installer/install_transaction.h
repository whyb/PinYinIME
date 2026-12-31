#pragma once
// installer/install_transaction.h - versioned install/upgrade transaction.
//
// The installer keeps the old version untouched while it deploys and compiles
// a new version directory, then switches registrations and only afterwards
// cleans superseded versions. All stepped operations are resumable from the
// Administrator/System-only state file.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "pinyin_version.h"
#include "../exe/registration.h"
#include "../exe/service_manager.h"
#include "../exe/task_scheduler.h"
#include "../shared/file_operations.h"
#include "../shared/install_state.h"
#include "../shared/runtime_paths.h"
#include "../shared/unique_handle.h"
#include "../shared/windows_architecture.h"
#include "security_helpers.h"
#include "shortcuts.h"
#include "transaction_utils.h"
#include "user_context.h"

namespace installer_tx {

inline constexpr wchar_t kUninstallKeyPath[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PinyinIME";
inline constexpr wchar_t kMaintenanceTaskPrefix[] = L"maintenance\\";

#ifdef PINYINIME_INSTALLER_TESTING
struct TransactionTestHooks {
    std::function<bool(const char* stage)> before_stage;
    std::function<std::wstring()> legacy_ime_target;
    std::function<bool(const std::wstring& exe_dir,
                       const std::wstring& target_dir,
                       const std::wstring& command)> maintenance;
    std::function<bool(const std::wstring& allowed_dir)> stop_service;
    std::function<bool(const std::wstring& version_dir)> start_service;
    std::function<bool(const std::wstring& version_dir, std::wstring* error)> verify_runtime;
    std::function<bool(const std::wstring& root,
                       const std::wstring& version_dir)> write_uninstall;
    std::function<bool(const std::wstring& version_dir,
                       const std::wstring& root,
                       bool start_menu,
                       bool desktop)> common_shortcuts;
    std::function<bool(const std::wstring& version_dir,
                       const std::wstring& root,
                       bool start_menu,
                       bool desktop,
                       bool first_install,
                       bool remove)> user_context;
    std::function<void(const install_state::Record&)> cleanup;
};
inline TransactionTestHooks* g_transaction_test_hooks = nullptr;

inline std::wstring RuntimeLegacyImeTarget() {
#if defined(PINYINIME_INSTALLER_TESTING)
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->legacy_ime_target) {
        return g_transaction_test_hooks->legacy_ime_target();
    }
#endif
    return pinyin_tsf::LegacyImeInstalledPath();
}
inline bool TestTransactionStage(const char* stage) {
    return g_transaction_test_hooks == nullptr ||
           !g_transaction_test_hooks->before_stage ||
           g_transaction_test_hooks->before_stage(stage);
}
#else
inline std::wstring RuntimeLegacyImeTarget() {
    return pinyin_tsf::LegacyImeInstalledPath();
}
inline bool TestTransactionStage(const char*) { return true; }
#endif

inline REGSAM UninstallViewFlags() {
    return pinyin_platform::CurrentPlatform().native_architecture ==
                   pinyin_platform::Architecture::X86
        ? 0
        : KEY_WOW64_64KEY;
}

inline bool WriteRegistryString(HKEY key, const wchar_t* name,
                                const std::wstring& value) {
    return RegSetValueExW(
        key, name, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

inline bool WriteUninstallEntryValues(const std::wstring& installRoot,
                                      const std::wstring& versionDirectory,
                                      const std::wstring& displayVersion,
                                      const std::wstring& uninstallerPath,
                                      std::wstring* error = nullptr) {
    HKEY key = nullptr;
    const LONG open = RegCreateKeyExW(
        HKEY_LOCAL_MACHINE, kUninstallKeyPath, 0, nullptr,
        REG_OPTION_NON_VOLATILE, KEY_WRITE | UninstallViewFlags(), nullptr,
        &key, nullptr);
    if (open != ERROR_SUCCESS) {
        if (error != nullptr) {
            *error = L"无法写入卸载注册表项: " + FormatWin32(static_cast<DWORD>(open));
        }
        return false;
    }
    const std::wstring root = NormalizeDir(installRoot);
    const std::wstring versionDir = NormalizeDir(versionDirectory);
    const std::wstring app = pinyin_paths::JoinPath(versionDir, L"PinyinIME.exe");
    const std::wstring quotedUninstaller = L"\"" + uninstallerPath + L"\"";
    bool ok = true;
    ok &= WriteRegistryString(key, L"DisplayName", L"极简拼音输入法");
    ok &= WriteRegistryString(key, L"Publisher", L"PinyinIME Project");
    ok &= WriteRegistryString(key, L"DisplayVersion",
                              displayVersion.empty()
                                  ? std::wstring(PINYINIME_VERSION)
                                  : displayVersion);
    ok &= WriteRegistryString(key, L"InstallLocation", root);
    ok &= WriteRegistryString(key, L"CurrentVersionDir", versionDir);
    ok &= WriteRegistryString(key, L"DisplayIcon", app);
    ok &= WriteRegistryString(key, L"UninstallString", quotedUninstaller);
    ok &= WriteRegistryString(key, L"QuietUninstallString", quotedUninstaller + L" /S");
    ok &= WriteRegistryString(key, L"URLInfoAbout",
                              L"https://github.com/whyb/PinYinIME");
    RegCloseKey(key);
    if (!ok && error != nullptr) *error = L"写入卸载注册表项部分失败";
    return ok;
}

inline bool DeleteUninstallEntry(std::wstring* error = nullptr) {
    HKEY parent = nullptr;
    const LONG open = RegOpenKeyExW(
        HKEY_LOCAL_MACHINE,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0,
        KEY_ALL_ACCESS | UninstallViewFlags(), &parent);
    if (open == ERROR_FILE_NOT_FOUND || open == ERROR_PATH_NOT_FOUND) return true;
    if (open != ERROR_SUCCESS) {
        if (error != nullptr) {
            *error = L"无法打开卸载注册表父项: " + FormatWin32(static_cast<DWORD>(open));
        }
        return false;
    }
    RegDeleteTreeW(parent, L"PinyinIME");
    const LONG removed = RegDeleteKeyW(parent, L"PinyinIME");
    RegCloseKey(parent);
    if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND &&
        removed != ERROR_PATH_NOT_FOUND) {
        if (error != nullptr) {
            *error = L"无法删除卸载注册表项: " + FormatWin32(static_cast<DWORD>(removed));
        }
        return false;
    }
    return true;
}

inline std::wstring StatePathFor(const std::wstring& installRoot) {
    return install_state::StatePathForRoot(NormalizeDir(installRoot));
}

inline bool SaveState(const install_state::Record& record,
                      const std::wstring& statePath,
                      std::wstring* error = nullptr) {
    if (!install_state::Save(record, statePath, error)) return false;
#ifndef PINYINIME_INSTALLER_TESTING
    std::wstring aclError;
    if (!installer_security::ApplyMaintenanceFileAcl(statePath, &aclError)) {
        if (error != nullptr) *error = aclError;
        return false;
    }
#endif
    return true;
}

inline bool LoadStateIfPresent(const std::wstring& statePath,
                               install_state::Record* record,
                               bool* present,
                               std::wstring* error = nullptr) {
    if (present != nullptr) *present = false;
    const DWORD attributes = GetFileAttributesW(statePath.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
        if (error != nullptr) *error = L"无法检查安装状态: " + FormatWin32(code);
        return false;
    }
    if (present != nullptr) *present = true;
    return install_state::Load(record, statePath, error);
}

inline bool InvokeVersionMaintenance(const std::wstring& versionDirectory,
                                     const std::wstring& command,
                                     const std::wstring& extraArguments,
                                     DWORD timeoutMs,
                                     std::wstring* detail = nullptr) {
    if (detail != nullptr) detail->clear();
    const std::wstring versionDir = NormalizeDir(versionDirectory);
    const std::wstring exe = pinyin_paths::JoinPath(versionDir, L"PinyinIME.exe");
    if (!FileExists(exe)) {
        if (detail != nullptr) *detail = L"版本目录缺少 PinyinIME.exe";
        return false;
    }
    std::wstring args = command + L" --install-dir " +
        pinyin_paths::QuoteCommandLineArgument(versionDir);
    if (!extraArguments.empty()) args += L" " + extraArguments;
    const ProcessRunResult run =
        RunHiddenAndWait(exe, args, versionDir, timeoutMs);
    if (!run.started) {
        if (detail != nullptr) *detail = L"无法启动维护命令: " + command;
        return false;
    }
    if (run.timed_out) {
        if (detail != nullptr) *detail = L"维护命令超时: " + command;
        return false;
    }
    if (run.exit_code != 0) {
        if (detail != nullptr) {
            *detail = L"维护命令失败: " + command + L"（退出码 " +
                      std::to_wstring(run.exit_code) + L"）";
        }
        return false;
    }
    return true;
}

inline std::wstring MaintenanceLogTail() {
    return ReadFileTailUtf8(pinyin_paths::JoinPath(
        pinyin_paths::GetPinyinLogsDirectoryW(), L"maintenance.log"));
}

inline bool InvokeUserContext(const std::wstring& versionDirectory,
                              const std::wstring& installRoot,
                              bool createStartMenu,
                              bool createDesktop,
                              bool firstInstall,
                              bool remove,
                              std::wstring* detail = nullptr) {
    if (detail != nullptr) detail->clear();
    const std::wstring versionDir = NormalizeDir(versionDirectory);
    const std::wstring exe = pinyin_paths::JoinPath(versionDir, L"PinyinIME.exe");
    if (!FileExists(exe)) {
        if (detail != nullptr) *detail = L"用户上下文助手不存在";
        return false;
    }
    std::wstring args;
    if (remove) {
        args = L"--maintenance-user-cleanup --install-root " +
            pinyin_paths::QuoteCommandLineArgument(installRoot) +
            L" --version-dir " + pinyin_paths::QuoteCommandLineArgument(versionDir);
    } else {
        args = L"--maintenance-user-context --install-root " +
            pinyin_paths::QuoteCommandLineArgument(installRoot) +
            L" --version-dir " + pinyin_paths::QuoteCommandLineArgument(versionDir) +
            L" --create-start-menu " + (createStartMenu ? L"1" : L"0") +
            L" --create-desktop " + (createDesktop ? L"1" : L"0") +
            L" --first-install " + (firstInstall ? L"1" : L"0");
    }
    DWORD exitCode = 1;
    std::wstring error;
    if (!installer_user_context::RunForActiveInteractiveUser(
            exe, args, versionDir, 60000, &exitCode, &error)) {
        if (detail != nullptr) *detail = error;
        return false;
    }
    return true;
}

inline std::string Utf8Path(const std::wstring& path) {
    return pinyin_paths::Utf8FromWide(path);
}

inline std::wstring WidePath(const std::string& path) {
    std::wstring result;
    install_state::detail::Utf8ToWide(path, &result);
    return result;
}

inline bool CapturePreviousInstallation(install_state::Record* record,
                                        std::wstring* error = nullptr) {
    if (record == nullptr) return false;
    const REGSAM view = UninstallViewFlags();
    const std::wstring installedRoot = NormalizeDir(ReadRegistryString(
        HKEY_LOCAL_MACHINE, kUninstallKeyPath, L"InstallLocation", view));
    std::wstring versionDir = NormalizeDir(ReadRegistryString(
        HKEY_LOCAL_MACHINE, kUninstallKeyPath, L"CurrentVersionDir", view));
    const std::wstring version = ReadRegistryString(
        HKEY_LOCAL_MACHINE, kUninstallKeyPath, L"DisplayVersion", view);

    if (!installedRoot.empty() &&
        FileExists(pinyin_paths::JoinPath(installedRoot, L"PinyinIME.exe"))) {
        const std::wstring versionsDir =
            pinyin_paths::JoinPath(installedRoot, L"versions");
        if (!DirExists(versionsDir) &&
            (versionDir.empty() ||
             _wcsicmp(versionDir.c_str(), installedRoot.c_str()) == 0)) {
            versionDir = installedRoot;
            record->previous_flat_layout = true;
        }
    }
    if (!versionDir.empty() && installedRoot.empty()) {
        record->previous_flat_layout = true;
    }
    if (versionDir.empty()) {
        record->previous_version.clear();
        record->previous_install_root.clear();
        record->previous_version_dir.clear();
        record->previous_dict_dir.clear();
        return true;
    }

    record->previous_version = Utf8Path(version);
    const std::wstring root = installedRoot.empty()
        ? pinyin_paths::GetPinyinInstallRootFromVersionDirectory(versionDir)
        : installedRoot;
    if (root.empty()) {
        if (error != nullptr) *error = L"旧安装根目录无法确定";
        return false;
    }
    record->previous_install_root = Utf8Path(root);
    record->previous_version_dir = Utf8Path(versionDir);
    const std::wstring leaf = FileName(versionDir);
    if (!leaf.empty()) {
        record->previous_dict_dir = Utf8Path(
            pinyin_paths::GetPinyinDictDirectoryForVersionW(leaf));
    }
    return true;
}

inline bool BackupUserData(install_state::Record* record,
                           std::wstring* error = nullptr) {
    if (record == nullptr) return false;
    const std::wstring root = WidePath(record->install_root);
    const std::wstring backupRoot = pinyin_paths::JoinPath(
        pinyin_paths::JoinPath(root, L"maintenance\\backups"),
        WidePath(record->operation_id));
    if (!installer_security::EnsureLocalDirectories(backupRoot, error) ||
        !installer_security::ApplyMaintenanceAcl(backupRoot, error)) {
        return false;
    }
    const std::wstring settings = pinyin_paths::GetPinyinSettingsPathW();
    const std::wstring userDict = pinyin_paths::GetPinyinUserDictPathW();
    if (FileExists(settings)) {
        const std::wstring target = pinyin_paths::JoinPath(backupRoot, L"settings.json");
        DWORD copyError = 0;
        if (!pinyin_file_ops::CopyFileDurable(settings, target, &copyError)) {
            if (error != nullptr) {
                *error = L"备份 settings.json 失败: " + FormatWin32(copyError);
            }
            return false;
        }
        record->settings_backup_path = Utf8Path(target);
    }
    if (FileExists(userDict)) {
        const std::wstring target = pinyin_paths::JoinPath(backupRoot, L"user.dict");
        DWORD copyError = 0;
        if (!pinyin_file_ops::CopyFileDurable(userDict, target, &copyError)) {
            if (error != nullptr) {
                *error = L"备份 user.dict 失败: " + FormatWin32(copyError);
            }
            return false;
        }
        record->user_dict_backup_path = Utf8Path(target);
    }
    return true;
}

inline void MigrateLegacyFlatData(const std::wstring& oldVersionDirectory) {
    if (oldVersionDirectory.empty() || !DirExists(oldVersionDirectory)) return;
    const std::wstring oldSettings =
        pinyin_paths::JoinPath(oldVersionDirectory, L"settings.json");
    const std::wstring oldUserDict =
        pinyin_paths::JoinPath(oldVersionDirectory, L"user.dict");
    const std::wstring newSettings = pinyin_paths::GetPinyinSettingsPathW();
    const std::wstring newUserDict = pinyin_paths::GetPinyinUserDictPathW();
    if (!FileExists(newSettings) && FileExists(oldSettings)) {
        CopyFileW(oldSettings.c_str(), newSettings.c_str(), FALSE);
    }
    if (!FileExists(newUserDict) && FileExists(oldUserDict)) {
        CopyFileW(oldUserDict.c_str(), newUserDict.c_str(), FALSE);
    }
}


inline std::vector<int> ParseVersionNumbers(const std::wstring& version) {
    std::vector<int> parts;
    int current = 0;
    bool haveDigit = false;
    for (wchar_t ch : version) {
        if (ch >= L'0' && ch <= L'9') {
            current = current * 10 + static_cast<int>(ch - L'0');
            haveDigit = true;
        } else if (ch == L'.') {
            parts.push_back(haveDigit ? current : 0);
            current = 0;
            haveDigit = false;
        } else {
            break;
        }
    }
    if (haveDigit) parts.push_back(current);
    return parts;
}

inline int CompareVersions(const std::wstring& left, const std::wstring& right) {
    const auto a = ParseVersionNumbers(left);
    const auto b = ParseVersionNumbers(right);
    const size_t count = (std::max)(a.size(), b.size());
    for (size_t i = 0; i < count; ++i) {
        const int av = i < a.size() ? a[i] : 0;
        const int bv = i < b.size() ? b[i] : 0;
        if (av < bv) return -1;
        if (av > bv) return 1;
    }
    return 0;
}

inline install_state::Operation ClassifyInstallOperation(
        const bool hasPrevious,
        const std::wstring& previousVersion,
        const std::wstring& targetVersion) {
    if (!hasPrevious) return install_state::Operation::Install;
    const int compared = CompareVersions(targetVersion, previousVersion);
    if (compared == 0) return install_state::Operation::Repair;
    if (compared < 0) return install_state::Operation::Downgrade;
    return install_state::Operation::Upgrade;
}

inline bool ReadSettingsConfigVersion(int* version) {
    if (version == nullptr) return false;
    *version = 0;
    const std::wstring path = pinyin_paths::GetPinyinSettingsPathW();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(file);
        return false;
    }
    std::string text(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    const BOOL ok = ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok) return false;
    text.resize(read);
    size_t pos = text.find("\"configVersion\"");
    size_t valueStart = 0;
    if (pos != std::string::npos) {
        pos = text.find(':', pos);
        if (pos == std::string::npos) return false;
        valueStart = pos + 1;
    } else {
        pos = text.find("configVersion=");
        if (pos == std::string::npos) return false;
        valueStart = pos + std::strlen("configVersion=");
    }
    while (valueStart < text.size() &&
           (text[valueStart] == ' ' || text[valueStart] == '\t' ||
            text[valueStart] == '"')) {
        ++valueStart;
    }
    int parsed = 0;
    bool digit = false;
    while (valueStart < text.size() && text[valueStart] >= '0' &&
           text[valueStart] <= '9') {
        parsed = parsed * 10 + (text[valueStart] - '0');
        digit = true;
        ++valueStart;
    }
    if (!digit) return false;
    *version = parsed;
    return true;
}

struct TrackedReplaceResult {
    bool ok = false;
    bool fallback_required = false;
    bool had_existing = false;
};

inline TrackedReplaceResult ReplaceTrackedFile(
        install_state::Record* record,
        const std::wstring& statePath,
        const std::wstring& source,
        const std::wstring& destination,
        std::wstring* error) {
    TrackedReplaceResult result;
    if (record == nullptr) return result;
    if (!FileExists(source)) {
        if (error != nullptr) *error = L"替换源文件不存在: " + source;
        return result;
    }
    if (!FileExists(destination)) {
        DWORD copyError = 0;
        if (!pinyin_file_ops::CopyFileDurable(source, destination, &copyError)) {
            if (error != nullptr) {
                *error = L"复制文件失败: " + destination + L" " + FormatWin32(copyError);
            }
            return result;
        }
        result.ok = true;
        return result;
    }

    result.had_existing = true;
    const std::wstring backup =
        pinyin_file_ops::UniqueSiblingPath(destination, L"old");
    if (backup.empty()) {
        if (error != nullptr) *error = L"无法分配唯一备份文件名: " + destination;
        return result;
    }
    record->replacements.push_back({
        Utf8Path(destination), Utf8Path(backup)
    });
    std::wstring stateError;
    if (!SaveState(*record, statePath, &stateError)) {
        record->replacements.pop_back();
        if (error != nullptr) *error = stateError;
        return result;
    }

    const pinyin_file_ops::ReplaceResult replaced =
        pinyin_file_ops::ReplaceFileInUse(source, destination, backup);
    if (replaced.outcome == pinyin_file_ops::ReplaceOutcome::Replaced) {
        result.ok = true;
        return result;
    }
    if (replaced.outcome == pinyin_file_ops::ReplaceOutcome::FallbackRequired) {
        result.fallback_required = true;
        if (!FileExists(backup)) record->replacements.pop_back();
        SaveState(*record, statePath, nullptr);
        if (error != nullptr) {
            *error = L"目标文件无法改名替换: " + destination;
        }
        return result;
    }
    if (!FileExists(backup)) record->replacements.pop_back();
    SaveState(*record, statePath, nullptr);
    if (error != nullptr) {
        *error = L"替换文件失败: " + destination + L" " +
                 FormatWin32(replaced.error);
    }
    return result;
}

inline bool RestoreTrackedReplacements(install_state::Record* record,
                                       std::wstring* error = nullptr) {
    if (record == nullptr) return true;
    std::vector<install_state::ReplacementRecord> unresolved;
    bool ok = true;
    for (auto it = record->replacements.rbegin();
         it != record->replacements.rend(); ++it) {
        const std::wstring original = WidePath(it->original_path);
        const std::wstring backup = WidePath(it->backup_path);
        if (!FileExists(backup)) continue;
        if (FileExists(original)) {
            const std::wstring displaced =
                pinyin_file_ops::UniqueSiblingPath(original, L"rolledback");
            if (displaced.empty() ||
                !MoveFileExW(original.c_str(), displaced.c_str(), 0)) {
                unresolved.push_back(*it);
                if (error != nullptr) {
                    *error = L"回滚时无法移开新文件: " + original;
                }
                ok = false;
                continue;
            }
            pinyin_file_ops::RemoveOrDefer(displaced, true);
        }
        if (!MoveFileExW(backup.c_str(), original.c_str(), 0)) {
            unresolved.push_back(*it);
            if (error != nullptr) {
                *error = L"回滚时无法恢复备份文件: " + original;
            }
            ok = false;
        }
    }
    std::reverse(unresolved.begin(), unresolved.end());
    record->replacements = unresolved;
    return ok;
}

inline bool RestoreUserDataIfTargetModified(
        const install_state::Record& record,
        std::wstring* error = nullptr) {
    if (!record.user_data_modified_by_target) return true;
    auto restoreOne = [&](const std::string& backupUtf8,
                          const std::wstring& target) -> bool {
        if (backupUtf8.empty()) return true;
        const std::wstring backup = WidePath(backupUtf8);
        if (!FileExists(backup)) return true;
        const pinyin_file_ops::ReplaceResult result =
            pinyin_file_ops::ReplaceFileInUse(backup, target);
        if (result.outcome == pinyin_file_ops::ReplaceOutcome::Replaced) {
            if (!result.backup_path.empty()) {
                pinyin_file_ops::RemoveOrDefer(result.backup_path, true);
            }
            return true;
        }
        if (error != nullptr) {
            *error = L"恢复用户数据备份失败: " + target;
        }
        return false;
    };
    bool ok = true;
    ok = restoreOne(record.settings_backup_path,
                    pinyin_paths::GetPinyinSettingsPathW()) && ok;
    ok = restoreOne(record.user_dict_backup_path,
                    pinyin_paths::GetPinyinUserDictPathW()) && ok;
    return ok;
}
inline void RemoveFirstInstallStableFiles(const install_state::Record& record) {
    if (!record.previous_version_dir.empty()) return;
    pinyin_file_ops::RemoveOrDefer(pinyin_tsf::LegacyImeInstalledPath(), true);
    pinyin_file_ops::RemoveOrDefer(
        pinyin_paths::JoinPath(WidePath(record.install_root), L"uninstaller.exe"), true);
}

inline bool RestoreCommonShortcuts(const install_state::Record& record,
                                   std::wstring* error = nullptr) {
    if (record.previous_version_dir.empty()) {
        installer_shortcuts::RemoveCommonShortcuts();
        return true;
    }
    return installer_shortcuts::CreateCommonShortcuts(
        WidePath(record.previous_version_dir),
        WidePath(record.previous_install_root),
        record.create_start_menu,
        record.create_desktop,
        error);
}

inline bool RestorePreviousUserContext(const install_state::Record& record,
                                       std::wstring* detail = nullptr) {
    if (!record.user_context_applied) return true;
    if (record.previous_version_dir.empty()) {
        return InvokeUserContext(
            WidePath(record.install_dir), WidePath(record.install_root),
            record.create_start_menu, record.create_desktop, false, true, detail);
    }
    return InvokeUserContext(
        WidePath(record.install_dir), WidePath(record.previous_install_root),
        record.create_start_menu, record.create_desktop, false, false, detail);
}

inline bool RestorePreviousUninstallEntry(const install_state::Record& record,
                                          std::wstring* error = nullptr) {
    if (record.previous_version_dir.empty()) {
        return DeleteUninstallEntry(error);
    }
    return WriteUninstallEntryValues(
        WidePath(record.previous_install_root),
        WidePath(record.previous_version_dir),
        WidePath(record.previous_version),
        pinyin_paths::JoinPath(
            WidePath(record.previous_install_root), L"uninstaller.exe"),
        error);
}

inline bool VerifyTsfRegistrationForVersion(const std::wstring& versionDirectory,
                                            std::wstring* error = nullptr) {
    const auto& platform = pinyin_platform::CurrentPlatform();
    const std::wstring primary =
        pinyin_paths::JoinPath(versionDirectory,
                               pinyin_platform::PrimaryTsfDllName(platform));
    HRESULT hr = pinyin_tsf::VerifyTsfRegistrationInView(primary, false);
    if (FAILED(hr)) {
        if (error != nullptr) *error = L"原生 TSF/COM 注册校验失败";
        return false;
    }
    if (platform.native_architecture != pinyin_platform::Architecture::X86) {
        const std::wstring x86 =
            pinyin_paths::JoinPath(versionDirectory, pinyin_platform::kTsfDllX86);
        hr = pinyin_tsf::VerifyTsfRegistrationInView(x86, true);
        if (FAILED(hr)) {
            if (error != nullptr) *error = L"WOW64 TSF/COM 注册校验失败";
            return false;
        }
    }
    if (pinyin_tsf::FindLegacyImeKeys().empty()) {
        if (error != nullptr) *error = L"IMM32 键盘布局注册缺失";
        return false;
    }
    return true;
}

inline bool VerifyInstalledImeFile(const std::wstring& versionDirectory,
                                   std::wstring* error = nullptr) {
    const std::wstring source =
        pinyin_paths::JoinPath(versionDirectory, pinyin_platform::kImeX86);
    const std::wstring installed = pinyin_tsf::LegacyImeInstalledPath();
    install_state::FileFingerprint sourcePrint;
    install_state::FileFingerprint installedPrint;
    std::wstring fingerprintError;
    if (!install_state::ComputeFileFingerprint(source, &sourcePrint, &fingerprintError) ||
        !install_state::ComputeFileFingerprint(installed, &installedPrint, &fingerprintError)) {
        if (error != nullptr) *error = L"IMM32 文件校验失败: " + fingerprintError;
        return false;
    }
    if (sourcePrint.size != installedPrint.size ||
        _stricmp(sourcePrint.hash.c_str(), installedPrint.hash.c_str()) != 0) {
        if (error != nullptr) *error = L"IMM32 已安装文件不是当前版本";
        return false;
    }
    return true;
}


inline bool InvokeMaintenanceExecutable(const std::wstring& executableVersionDirectory,
                                        const std::wstring& targetVersionDirectory,
                                        const std::wstring& command,
                                        const std::wstring& extraArguments,
                                        DWORD timeoutMs,
                                        std::wstring* detail = nullptr) {
    if (detail != nullptr) detail->clear();
    const std::wstring exeDir = NormalizeDir(executableVersionDirectory);
    const std::wstring targetDir = NormalizeDir(targetVersionDirectory);
    const std::wstring exe = pinyin_paths::JoinPath(exeDir, L"PinyinIME.exe");
    if (!FileExists(exe)) {
        if (detail != nullptr) *detail = L"维护程序不存在: " + exe;
        return false;
    }
    std::wstring args = command + L" --install-dir " +
        pinyin_paths::QuoteCommandLineArgument(targetDir);
    if (!extraArguments.empty()) args += L" " + extraArguments;
    const ProcessRunResult run = RunHiddenAndWait(exe, args, exeDir, timeoutMs);
    if (!run.started || run.timed_out || run.exit_code != 0) {
        if (detail != nullptr) {
            *detail = L"维护命令失败: " + command +
                (run.timed_out ? L"（超时）" : L"（退出码 " +
                    std::to_wstring(run.exit_code) + L"）");
        }
        return false;
    }
    return true;
}

inline bool RuntimeInvokeMaintenance(const std::wstring& exeDir,
                                     const std::wstring& targetDir,
                                     const std::wstring& command,
                                     const std::wstring& extra,
                                     DWORD timeout,
                                     std::wstring* detail = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->maintenance) {
        return g_transaction_test_hooks->maintenance(exeDir, targetDir, command);
    }
#endif
    return InvokeMaintenanceExecutable(exeDir, targetDir, command, extra,
                                       timeout, detail);
}

inline bool StopOwnService(const std::wstring& allowedDirectory,
                            std::wstring* detail = nullptr);

inline bool RuntimeStopService(const std::wstring& allowedDirectory,
                               std::wstring* detail = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->stop_service) {
        return g_transaction_test_hooks->stop_service(allowedDirectory);
    }
#endif
    return StopOwnService(allowedDirectory, detail);
}

inline bool RuntimeUninstallServiceTask(std::wstring* error = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr) return true;
#endif
    return ServiceManager::uninstallAutoStart(error);
}

inline bool RuntimeRestoreUninstallEntry(const install_state::Record& record,
                                         std::wstring* error = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr) return true;
#endif
    return RestorePreviousUninstallEntry(record, error);
}

inline void RuntimeRemoveCommonShortcuts() {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr) return;
#endif
    installer_shortcuts::RemoveCommonShortcuts();
}
inline bool RuntimeRestoreCommonShortcuts(const install_state::Record& record,
                                          std::wstring* error = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr) return true;
#endif
    return RestoreCommonShortcuts(record, error);
}
inline bool RuntimeStartService(const std::wstring& versionDirectory,
                                std::wstring* detail = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->start_service) {
        return g_transaction_test_hooks->start_service(versionDirectory);
    }
#endif
    return ServiceManager::ensureServiceRunning(versionDirectory, detail);
}

inline bool RuntimeWriteUninstallEntry(const std::wstring& root,
                                       const std::wstring& versionDir,
                                       const std::wstring& version,
                                       const std::wstring& uninstaller,
                                       std::wstring* error = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->write_uninstall) {
        return g_transaction_test_hooks->write_uninstall(root, versionDir);
    }
#endif
    return WriteUninstallEntryValues(root, versionDir, version, uninstaller, error);
}

inline bool RuntimeCommonShortcuts(const std::wstring& versionDir,
                                   const std::wstring& root,
                                   bool startMenu,
                                   bool desktop,
                                   std::wstring* error = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->common_shortcuts) {
        return g_transaction_test_hooks->common_shortcuts(
            versionDir, root, startMenu, desktop);
    }
#endif
    return installer_shortcuts::CreateCommonShortcuts(
        versionDir, root, startMenu, desktop, error);
}

inline bool RuntimeInvokeUserContext(const std::wstring& versionDirectory,
                                     const std::wstring& installRoot,
                                     bool createStartMenu,
                                     bool createDesktop,
                                     bool firstInstall,
                                     bool remove,
                                     std::wstring* detail = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->user_context) {
        return g_transaction_test_hooks->user_context(
            versionDirectory, installRoot, createStartMenu, createDesktop,
            firstInstall, remove);
    }
#endif
    return InvokeUserContext(versionDirectory, installRoot, createStartMenu,
                             createDesktop, firstInstall, remove, detail);
}
inline bool ServiceTaskExists(bool* exists, std::wstring* error = nullptr) {
    return pinyin_tasks::TaskExists(pinyin_tasks::kServiceTaskName, exists, error);
}

inline void CleanupCompanionDictionary(const std::wstring& versionDirectory,
                                       const std::wstring& dictRoot,
                                       const std::wstring& keepVersionId,
                                       bool versionInUse,
                                       size_t* deferredCount) {
    const std::wstring leaf = FileName(NormalizeDir(versionDirectory));
    if (leaf.empty() || leaf == keepVersionId) return;
    const std::wstring dictDir = pinyin_paths::JoinPath(dictRoot, leaf);
    if (!DirExists(dictDir)) return;
    if (versionInUse) {
        if (deferredCount != nullptr) {
            *deferredCount += pinyin_file_ops::ScheduleTreeDeleteAtReboot(dictDir);
        }
        return;
    }
    size_t failures = 0;
    if (!pinyin_file_ops::DeleteTreeImmediate(dictDir, &failures)) {
        if (deferredCount != nullptr) {
            *deferredCount += pinyin_file_ops::ScheduleTreeDeleteAtReboot(dictDir);
        }
    }
}

inline void CleanupOneSupersededVersion(const std::wstring& versionDirectory,
                                        const std::wstring& dictRoot,
                                        const std::wstring& keepVersionId,
                                        size_t* deferredCount) {
    if (!DirExists(versionDirectory)) return;
    const DirectoryUse use = QueryDirectoryUse(versionDirectory);
    const bool inUse = use != DirectoryUse::Unused;
    if (inUse) {
        const size_t scheduled =
            pinyin_file_ops::ScheduleTreeDeleteAtReboot(versionDirectory);
        if (deferredCount != nullptr) *deferredCount += scheduled;
    } else {
        size_t failures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(versionDirectory, &failures)) {
            const size_t scheduled =
                pinyin_file_ops::ScheduleTreeDeleteAtReboot(versionDirectory);
            if (deferredCount != nullptr) *deferredCount += scheduled;
        }
    }
    CleanupCompanionDictionary(versionDirectory, dictRoot, keepVersionId,
                               inUse, deferredCount);
}

inline bool IsKnownProductSystemFileName(const std::wstring& name) {
    static const wchar_t* const kKnown[] = {
        L"pinyinimeimmx86.ime", L"pinyinimeimm32.ime", L"pinyinime32.ime",
        L"pinyinimetsfx86.dll", L"pinyinimetsfx64.dll",
        L"pinyinimetsfarm64.dll", L"pinyinimetsfarm64x.dll",
        L"pinyinimetsf.dll", L"pinyinimetsf32.dll", L"pinyinimedictservice.exe",
        L"pinyinime.exe", L"dict_compiler.exe", L"uninstaller.exe",
    };
    const std::wstring lower = Lower(name);
    for (const wchar_t* known : kKnown) {
        const size_t length = wcslen(known);
        if (lower.size() < length || lower.compare(0, length, known) != 0) {
            continue;
        }
        if (lower.size() == length) return true;
        const std::wstring suffix = lower.substr(length);
        if (suffix.rfind(L".old-", 0) == 0 ||
            suffix.rfind(L".new-", 0) == 0 ||
            suffix.rfind(L".rolledback-", 0) == 0 ||
            suffix.rfind(L".deferred-", 0) == 0) {
            return true;
        }
    }
    return false;
}

inline void CleanupSystemDirectoryLeftovers(size_t* deferredCount) {
    wchar_t windows[MAX_PATH] = {};
    const UINT windowsLength = GetWindowsDirectoryW(
        windows, static_cast<UINT>(std::size(windows)));
    if (windowsLength == 0 || windowsLength >= std::size(windows)) return;
    const std::wstring windowsDir(windows, windowsLength);

    BOOL isWow64 = FALSE;
    IsWow64Process(GetCurrentProcess(), &isWow64);
    std::vector<std::wstring> candidateDirs;
    candidateDirs.push_back(windowsDir + (isWow64 ? L"\\Sysnative" : L"\\System32"));
    const std::wstring wow64Dir = windowsDir + L"\\SysWOW64";
    if (DirExists(wow64Dir)) candidateDirs.push_back(wow64Dir);

    const std::wstring activeIme =
        NormalizeDir(pinyin_tsf::LegacyImeInstalledPath());
    for (const std::wstring& directory : candidateDirs) {
        if (!DirExists(directory)) continue;
        WIN32_FIND_DATAW data = {};
        HANDLE find = FindFirstFileW(
            pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
        if (find == INVALID_HANDLE_VALUE) continue;
        do {
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (!IsKnownProductSystemFileName(data.cFileName)) continue;
            const std::wstring fullPath = pinyin_paths::JoinPath(directory, data.cFileName);
            if (_wcsicmp(NormalizeDir(fullPath).c_str(), activeIme.c_str()) == 0 &&
                _wcsicmp(data.cFileName, pinyin_platform::kImeX86) == 0) {
                continue;
            }
            const pinyin_file_ops::RemoveResult removed =
                pinyin_file_ops::RemoveOrDefer(fullPath, true);
            if (removed.outcome == pinyin_file_ops::RemoveOutcome::Deferred &&
                deferredCount != nullptr) {
                ++*deferredCount;
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
}

inline void CleanupOldFlatLayout(const install_state::Record& record,
                                 size_t* deferredCount) {
    if (!record.previous_flat_layout || record.previous_install_root.empty()) return;
    const std::wstring oldRoot = NormalizeDir(WidePath(record.previous_install_root));
    const std::wstring newRoot = NormalizeDir(WidePath(record.install_root));
    if (!DirExists(oldRoot)) return;

    static const wchar_t* const kFlatFiles[] = {
        L"PinyinIME.exe", L"PinyinIMEDictService.exe", L"dict_compiler.exe",
        L"PinyinIMETSFx86.dll", L"PinyinIMETSFx64.dll",
        L"PinyinIMETSFarm64.dll", L"PinyinIMETSFarm64x.dll",
        L"PinyinIMETSF.dll", L"PinyinIMETSF32.dll",
        L"PinyinIMEIMMx86.ime", L"PinyinIMEIMM32.ime", L"PinyinIME32.ime",
        L"LICENSE", L"TWEMOJI_LICENSE.md",
    };
    static const wchar_t* const kFlatDirs[] = {
        L"cn_dicts", L"en_dicts", L"professional_dicts", L"opencc",
    };
    const bool sameRoot = _wcsicmp(oldRoot.c_str(), newRoot.c_str()) == 0;
    for (const wchar_t* name : kFlatFiles) {
        const std::wstring path = pinyin_paths::JoinPath(oldRoot, name);
        if (!FileExists(path)) continue;
        if (MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
            if (deferredCount != nullptr) ++*deferredCount;
        }
    }
    if (!sameRoot) {
        const std::wstring oldUninstaller =
            pinyin_paths::JoinPath(oldRoot, L"uninstaller.exe");
        if (FileExists(oldUninstaller) &&
            MoveFileExW(oldUninstaller.c_str(), nullptr,
                        MOVEFILE_DELAY_UNTIL_REBOOT)) {
            if (deferredCount != nullptr) ++*deferredCount;
        }
    }
    for (const wchar_t* name : kFlatDirs) {
        const std::wstring path = pinyin_paths::JoinPath(oldRoot, name);
        if (DirExists(path)) {
            const size_t scheduled =
                pinyin_file_ops::ScheduleTreeDeleteAtReboot(path);
            if (deferredCount != nullptr) *deferredCount += scheduled;
        }
    }
}

inline void CleanupOldInstallRoot(const std::wstring& oldRoot,
                                  const std::wstring& newRoot,
                                  const std::wstring& currentVersionId,
                                  const std::wstring& dictRoot,
                                  size_t* deferred) {
    if (oldRoot.empty() || _wcsicmp(oldRoot.c_str(), newRoot.c_str()) == 0 ||
        !DirExists(oldRoot)) {
        return;
    }
    const std::wstring versions = pinyin_paths::JoinPath(oldRoot, L"versions");
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(
        pinyin_paths::JoinPath(versions, L"*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) continue;
            CleanupOneSupersededVersion(
                pinyin_paths::JoinPath(versions, data.cFileName),
                dictRoot, currentVersionId, deferred);
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    const std::wstring uninstaller =
        pinyin_paths::JoinPath(oldRoot, L"uninstaller.exe");
    if (FileExists(uninstaller)) {
        const pinyin_file_ops::RemoveResult removed =
            pinyin_file_ops::RemoveOrDefer(uninstaller, true);
        if (removed.outcome == pinyin_file_ops::RemoveOutcome::Deferred &&
            deferred != nullptr) {
            ++*deferred;
        }
    }
    const std::wstring maintenance =
        pinyin_paths::JoinPath(oldRoot, L"maintenance");
    if (DirExists(maintenance)) {
        size_t failures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(maintenance, &failures)) {
            // Never schedule a reusable old root for reboot deletion.
        }
    }
    RemoveDirectoryW(versions.c_str());
    RemoveDirectoryW(oldRoot.c_str());
}
inline void CleanupStaleAtInstallStart(const std::wstring& installRoot) {
    const std::wstring root = NormalizeDir(installRoot);
    if (root.empty()) return;
    // Old ProgramData state is untrusted legacy data and is never parsed.
    pinyin_file_ops::RemoveOrDefer(install_state::LegacyProgramDataPath(), true);
    if (!DirExists(root)) return;

    const std::wstring protectedVersion = NormalizeDir(ReadRegistryString(
        HKEY_LOCAL_MACHINE, kUninstallKeyPath, L"CurrentVersionDir",
        UninstallViewFlags()));
    const std::wstring versions = pinyin_paths::JoinPath(root, L"versions");
    const std::wstring dictRoot = pinyin_paths::GetPinyinDictRootW();
    size_t deferred = 0;
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(
        pinyin_paths::JoinPath(versions, L"*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) continue;
            const std::wstring candidate =
                pinyin_paths::JoinPath(versions, data.cFileName);
            if (_wcsicmp(candidate.c_str(), protectedVersion.c_str()) == 0) continue;
            CleanupOneSupersededVersion(
                candidate, dictRoot, FileName(protectedVersion), &deferred);
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }

    const std::wstring maintenance = pinyin_paths::JoinPath(root, L"maintenance");
    if (DirExists(maintenance)) {
        HANDLE maintenanceFind = FindFirstFileW(
            pinyin_paths::JoinPath(maintenance, L"*").c_str(), &data);
        if (maintenanceFind != INVALID_HANDLE_VALUE) {
            do {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (wcscmp(data.cFileName, L".") == 0 ||
                    wcscmp(data.cFileName, L"..") == 0) continue;
                const std::wstring name = Lower(data.cFileName);
                if (name.rfind(L"staging-", 0) != 0 &&
                    name != L"backups") {
                    continue;
                }
                const std::wstring path =
                    pinyin_paths::JoinPath(maintenance, data.cFileName);
                size_t failures = 0;
                if (!pinyin_file_ops::DeleteTreeImmediate(path, &failures)) {
                    deferred += pinyin_file_ops::ScheduleTreeDeleteAtReboot(path);
                }
            } while (FindNextFileW(maintenanceFind, &data));
            FindClose(maintenanceFind);
        }
    }
    CleanupSystemDirectoryLeftovers(&deferred);
}
inline void CleanupAfterCommit(const install_state::Record& record,
                               std::wstring* warning = nullptr) {
    if (warning != nullptr) warning->clear();
    const std::wstring root = NormalizeDir(WidePath(record.install_root));
    const std::wstring currentVersionDir = NormalizeDir(WidePath(record.install_dir));
    const std::wstring currentVersionId = WidePath(record.version_id);
    const std::wstring dictRoot = pinyin_paths::GetPinyinDictRootW();
    size_t deferred = 0;

    for (const install_state::ReplacementRecord& replacement : record.replacements) {
        const std::wstring backup = WidePath(replacement.backup_path);
        if (FileExists(backup)) {
            const pinyin_file_ops::RemoveResult removed =
                pinyin_file_ops::RemoveOrDefer(backup, true);
            if (removed.outcome == pinyin_file_ops::RemoveOutcome::Deferred) {
                ++deferred;
            }
        }
    }

    const std::wstring backupDir = pinyin_paths::JoinPath(
        pinyin_paths::JoinPath(root, L"maintenance\\backups"),
        WidePath(record.operation_id));
    if (DirExists(backupDir)) {
        size_t failures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(backupDir, &failures)) {
            deferred += pinyin_file_ops::ScheduleTreeDeleteAtReboot(backupDir);
        }
    }

    if (!record.previous_flat_layout && !record.previous_version_dir.empty()) {
        const std::wstring previous = NormalizeDir(WidePath(record.previous_version_dir));
        if (_wcsicmp(previous.c_str(), currentVersionDir.c_str()) != 0) {
            CleanupOneSupersededVersion(previous, dictRoot, currentVersionId, &deferred);
        }
    }

    const std::wstring versionsRoot = pinyin_paths::JoinPath(root, L"versions");
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(
        pinyin_paths::JoinPath(versionsRoot, L"*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) continue;
            const std::wstring candidate =
                pinyin_paths::JoinPath(versionsRoot, data.cFileName);
            if (_wcsicmp(candidate.c_str(), currentVersionDir.c_str()) == 0) continue;
            CleanupOneSupersededVersion(candidate, dictRoot, currentVersionId, &deferred);
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }

    if (DirExists(dictRoot)) {
        HANDLE dictFind = FindFirstFileW(
            pinyin_paths::JoinPath(dictRoot, L"*").c_str(), &data);
        if (dictFind != INVALID_HANDLE_VALUE) {
            do {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (wcscmp(data.cFileName, L".") == 0 ||
                    wcscmp(data.cFileName, L"..") == 0) continue;
                if (_wcsicmp(data.cFileName, currentVersionId.c_str()) == 0) continue;
                const std::wstring dictDir =
                    pinyin_paths::JoinPath(dictRoot, data.cFileName);
                const std::wstring versionDir = pinyin_paths::JoinPath(
                    versionsRoot, data.cFileName);
                if (DirExists(versionDir)) continue; // handled together above
                if (QueryDirectoryUse(versionDir) != DirectoryUse::Unused) {
                    deferred += pinyin_file_ops::ScheduleTreeDeleteAtReboot(dictDir);
                } else {
                    size_t failures = 0;
                    if (!pinyin_file_ops::DeleteTreeImmediate(dictDir, &failures)) {
                        deferred += pinyin_file_ops::ScheduleTreeDeleteAtReboot(dictDir);
                    }
                }
            } while (FindNextFileW(dictFind, &data));
            FindClose(dictFind);
        }
    }

    CleanupOldFlatLayout(record, &deferred);
    if (!record.previous_install_root.empty()) {
        CleanupOldInstallRoot(
            NormalizeDir(WidePath(record.previous_install_root)),
            NormalizeDir(WidePath(record.install_root)),
            currentVersionId, dictRoot, &deferred);
    }
    CleanupSystemDirectoryLeftovers(&deferred);

    if (deferred > 0 && warning != nullptr) {
        *warning = L"旧版本文件将在下次重启后清理";
    }
}

inline bool RuntimeRestorePreviousUserContext(
        const install_state::Record& record,
        std::wstring* detail = nullptr) {
    if (!record.user_context_applied) return true;
    if (record.previous_version_dir.empty()) {
        return RuntimeInvokeUserContext(
            WidePath(record.install_dir), WidePath(record.install_root),
            record.create_start_menu, record.create_desktop, false, true, detail);
    }
    return RuntimeInvokeUserContext(
        WidePath(record.install_dir), WidePath(record.previous_install_root),
        record.create_start_menu, record.create_desktop, false, false, detail);
}
inline bool StopOwnService(const std::wstring& allowedDirectory,
                            std::wstring* detail) {
    return ServiceManager::stopService(8000, allowedDirectory, detail);
}

inline bool RuntimeVerifyInstalled(const std::wstring& versionDirectory,
                                   std::wstring* error = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->verify_runtime) {
        return g_transaction_test_hooks->verify_runtime(versionDirectory, error);
    }
#endif
    return VerifyTsfRegistrationForVersion(versionDirectory, error) &&
           VerifyInstalledImeFile(versionDirectory, error);
}

inline bool RuntimeUpdateRegistrationPathsFallback(
        const std::wstring& versionDirectory,
        std::wstring* detail = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->maintenance) {
        return g_transaction_test_hooks->maintenance(
            versionDirectory, versionDirectory,
            L"--maintenance-update-registration-paths");
    }
#endif
    const TsfRegistrationResult registration =
        UpdateTsfRegistrationPaths(versionDirectory);
    if (TsfRegistrationFailed(registration)) {
        if (detail != nullptr) {
            *detail = L"更新旧版本 TSF/COM 注册路径失败: " +
                      TsfRegistrationSummary(registration);
        }
        return false;
    }
    if (pinyin_tsf::FindLegacyImeKeys().empty()) {
        std::wstring klid;
        const HRESULT legacy =
            pinyin_tsf::EnsureLegacyImeMachineRegistration(&klid);
        if (FAILED(legacy) || klid.empty()) {
            if (detail != nullptr) *detail = L"恢复旧版本 IMM32 键盘布局失败";
            return false;
        }
    }
    if (detail != nullptr) *detail = L"旧版本注册路径已恢复";
    return true;
}

inline bool RuntimeInstallServiceTaskFallback(
        const std::wstring& versionDirectory,
        std::wstring* detail = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->maintenance) {
        return g_transaction_test_hooks->maintenance(
            versionDirectory, versionDirectory,
            L"--maintenance-install-service-task");
    }
#endif
    return ServiceManager::installAutoStart(versionDirectory, detail);
}

inline void RuntimeCleanupAfterCommit(const install_state::Record& record,
                                      std::wstring* warning = nullptr) {
#ifdef PINYINIME_INSTALLER_TESTING
    if (g_transaction_test_hooks != nullptr &&
        g_transaction_test_hooks->cleanup) {
        g_transaction_test_hooks->cleanup(record);
        if (warning != nullptr) warning->clear();
        return;
    }
#endif
    CleanupAfterCommit(record, warning);
}
inline bool RevertActiveSwitch(install_state::Record* record,
                               bool delete_target_directories,
                               std::wstring* error = nullptr) {
    if (record == nullptr) return false;
    bool ok = true;
    const std::wstring installRoot = NormalizeDir(WidePath(record->install_root));
    const std::wstring newVersionDir = NormalizeDir(WidePath(record->install_dir));
    const std::wstring newDictDir = NormalizeDir(WidePath(record->dict_dir));
    const bool firstInstall = record->previous_version_dir.empty();
    const std::wstring oldVersionDir = firstInstall
        ? std::wstring() : NormalizeDir(WidePath(record->previous_version_dir));

    auto appendError = [&](const std::wstring& message) {
        ok = false;
        if (error == nullptr || message.empty()) return;
        if (!error->empty()) *error += L"\r\n";
        *error += message;
    };

    if (!RestoreUserDataIfTargetModified(*record, error)) return false;

    std::wstring stopDetail;
    if (!RuntimeStopService(installRoot, &stopDetail)) {
        std::wstring message = L"无法停止新版本词库服务";
        if (!stopDetail.empty()) message += L": " + stopDetail;
        appendError(message);
    }

    if (firstInstall) {
        std::wstring userDetail;
        if (record->user_context_applied &&
            !RuntimeInvokeUserContext(newVersionDir, installRoot,
                                      record->create_start_menu,
                                      record->create_desktop,
                                      true, true, &userDetail)) {
            appendError(userDetail.empty() ? L"首次安装用户上下文回滚失败"
                                           : L"首次安装用户上下文回滚失败: " +
                                                 userDetail);
        }
        if (FileExists(pinyin_paths::JoinPath(newVersionDir, L"PinyinIME.exe"))) {
            std::wstring detail;
            if (!RuntimeInvokeMaintenance(
                    newVersionDir, newVersionDir, L"--maintenance-unregister",
                    L"", 180000, &detail)) {
                appendError(detail.empty() ? L"首次安装注册回滚失败"
                                           : L"首次安装注册回滚失败: " + detail);
            }
        }
        std::wstring taskError;
        if (!RuntimeUninstallServiceTask(&taskError)) {
            appendError(taskError.empty() ? L"删除词典服务任务失败"
                                          : L"删除词典服务任务失败: " + taskError);
        }
        RuntimeRemoveCommonShortcuts();
    } else {
        const bool haveNewHelper = FileExists(
            pinyin_paths::JoinPath(newVersionDir, L"PinyinIME.exe"));
        std::wstring detail;
        // Never invoke an older PinyinIME.exe with maintenance switches it may
        // not understand: older builds used to fall through to the settings UI.
        // Use the new helper when available; otherwise restore registrations
        // in-process with the shared registration APIs.
        const bool registrationOk = haveNewHelper
            ? RuntimeInvokeMaintenance(
                  newVersionDir, oldVersionDir,
                  L"--maintenance-update-registration-paths", L"", 120000,
                  &detail)
            : RuntimeUpdateRegistrationPathsFallback(oldVersionDir, &detail);
        if (!registrationOk) {
            appendError(detail.empty() ? L"恢复旧版本注册路径失败"
                                       : L"恢复旧版本注册路径失败: " + detail);
        }

        detail.clear();
        const bool serviceTaskOk = haveNewHelper
            ? RuntimeInvokeMaintenance(
                  newVersionDir, oldVersionDir,
                  L"--maintenance-install-service-task", L"", 120000, &detail)
            : RuntimeInstallServiceTaskFallback(oldVersionDir, &detail);
        if (!serviceTaskOk) {
            appendError(detail.empty() ? L"恢复旧版本词典服务任务失败"
                                       : L"恢复旧版本词典服务任务失败: " + detail);
        }

        std::wstring uiError;
        if (!RuntimeRestoreUninstallEntry(*record, &uiError)) {
            appendError(uiError.empty() ? L"恢复旧版本卸载项失败"
                                        : L"恢复旧版本卸载项失败: " + uiError);
        }
        uiError.clear();
        if (!RuntimeRestoreCommonShortcuts(*record, &uiError)) {
            appendError(uiError.empty() ? L"恢复旧版本快捷方式失败"
                                        : L"恢复旧版本快捷方式失败: " + uiError);
        }
        detail.clear();
        if (record->user_context_applied &&
            !RuntimeRestorePreviousUserContext(*record, &detail)) {
            appendError(detail.empty() ? L"恢复旧版本用户上下文失败"
                                       : L"恢复旧版本用户上下文失败: " + detail);
        }
    }

    std::wstring replaceError;
    if (!RestoreTrackedReplacements(record, &replaceError)) {
        appendError(replaceError.empty() ? L"恢复旧版本被替换文件失败"
                                         : L"恢复旧版本被替换文件失败: " +
                                               replaceError);
    }
    if (firstInstall) RemoveFirstInstallStableFiles(*record);

    if (!firstInstall &&
        FileExists(pinyin_paths::JoinPath(oldVersionDir, L"PinyinIME.exe"))) {
        std::wstring startDetail;
        if (!RuntimeStartService(oldVersionDir, &startDetail)) {
            appendError(startDetail.empty() ? L"旧版本词库服务重启失败"
                                            : L"旧版本词库服务重启失败: " +
                                                  startDetail);
        }
    }

    if (delete_target_directories) {
        size_t targetFailures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(newVersionDir, &targetFailures)) {
            pinyin_file_ops::ScheduleTreeDeleteAtReboot(newVersionDir);
        }
        targetFailures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(newDictDir, &targetFailures)) {
            pinyin_file_ops::ScheduleTreeDeleteAtReboot(newDictDir);
        }
    }
    const std::wstring backupDir = pinyin_paths::JoinPath(
        pinyin_paths::JoinPath(installRoot, L"maintenance\\backups"),
        WidePath(record->operation_id));
    if (DirExists(backupDir)) {
        size_t failures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(backupDir, &failures)) {
            pinyin_file_ops::ScheduleTreeDeleteAtReboot(backupDir);
        }
    }
    return ok;
}

inline bool AddPendingRename(install_state::Record* record,
                             const std::wstring& statePath,
                             const std::wstring& source,
                             const std::wstring& target,
                             std::wstring* error) {
    if (record == nullptr) return false;
    std::wstring staged;
    if (!pinyin_file_ops::StageFileForRebootReplace(source, target, &staged, error)) {
        return false;
    }
    install_state::FileFingerprint fingerprint;
    std::wstring fingerprintError;
    if (!install_state::ComputeFileFingerprint(staged, &fingerprint, &fingerprintError)) {
        DeleteFileW(staged.c_str());
        if (error != nullptr) *error = L"计算待替换文件指纹失败: " + fingerprintError;
        return false;
    }
    record->pending_renames.push_back({
        Utf8Path(staged), Utf8Path(target), fingerprint.size, fingerprint.hash
    });
    if (!SaveState(*record, statePath, error)) {
        record->pending_renames.pop_back();
        DeleteFileW(staged.c_str());
        return false;
    }
    return true;
}

inline bool SchedulePendingRenames(const install_state::Record& record,
                                   std::wstring* error = nullptr) {
    std::vector<std::wstring> scheduledSources;
    for (const install_state::RenameRecord& rename : record.pending_renames) {
        const std::wstring source = WidePath(rename.source_path);
        const std::wstring target = WidePath(rename.target_path);
        if (!pinyin_file_ops::ScheduleRenameReplaceAtReboot(source, target, error)) {
            for (const std::wstring& previous : scheduledSources) {
                RemoveScheduledRenameBySource(previous);
            }
            return false;
        }
        scheduledSources.push_back(source);
    }
    return true;
}

inline bool EnsureRebootFinalizeTasks(const install_state::Record& record,
                                      std::wstring* error = nullptr) {
    const std::wstring root = NormalizeDir(WidePath(record.install_root));
    const std::wstring versionDir = NormalizeDir(WidePath(record.install_dir));
    const std::wstring exe = pinyin_paths::JoinPath(versionDir, L"PinyinIME.exe");
    if (!FileExists(exe)) {
        if (error != nullptr) *error = L"收尾任务程序不存在: " + exe;
        return false;
    }
    const std::wstring finalizeArgs =
        L"--maintenance-finalize --install-root " + pinyin_paths::QuoteCommandLineArgument(root);
    const std::wstring userArgs =
        L"--maintenance-user-finalize --install-root " + pinyin_paths::QuoteCommandLineArgument(root);
    std::wstring taskError;
    if (!pinyin_tasks::EnsureSystemTask(
            pinyin_tasks::kInstallFinalizeTaskName,
            pinyin_tasks::TriggerKind::Boot, exe, finalizeArgs, versionDir,
            &taskError)) {
        if (error != nullptr) *error = taskError;
        return false;
    }
    if (!pinyin_tasks::EnsureSystemTask(
            pinyin_tasks::kUserFinalizeTaskName,
            pinyin_tasks::TriggerKind::Logon, exe, userArgs, versionDir,
            &taskError)) {
        pinyin_tasks::DeleteTask(pinyin_tasks::kInstallFinalizeTaskName, nullptr);
        if (error != nullptr) *error = taskError;
        return false;
    }
    return true;
}

inline bool RollbackFailedInstall(install_state::Record* record,
                                  const std::wstring& statePath,
                                  bool deleteTargetDirectories,
                                  std::wstring* error = nullptr) {
    if (RevertActiveSwitch(record, deleteTargetDirectories, error)) {
        install_state::Remove(statePath, nullptr);
        return true;
    }
    if (record != nullptr) {
        record->state = install_state::State::RepairRequired;
        record->detail = Utf8Path(error != nullptr ? *error
                                                   : std::wstring(L"安装回滚失败"));
        SaveState(*record, statePath, nullptr);
    }
    return false;
}
inline bool EnterPendingReboot(install_state::Record* record,
                               const std::wstring& statePath,
                               std::wstring* error = nullptr) {
    if (record == nullptr) return false;
    const std::wstring root = NormalizeDir(WidePath(record->install_root));
    const std::wstring versionDir = NormalizeDir(WidePath(record->install_dir));
    record->state = install_state::State::PendingReboot;
    record->detail = "staging reboot replacement";
    if (!SaveState(*record, statePath, error)) return false;

    const size_t originalRenameCount = record->pending_renames.size();
    auto discardNewPendingRenames = [&]() {
        for (size_t i = originalRenameCount; i < record->pending_renames.size(); ++i) {
            const std::wstring staged = WidePath(record->pending_renames[i].source_path);
            DeleteFileW(staged.c_str());
        }
        record->pending_renames.resize(originalRenameCount);
    };

    if (record->pending_renames.empty()) {
        const std::wstring imeSource =
            pinyin_paths::JoinPath(versionDir, pinyin_platform::kImeX86);
        const std::wstring imeTarget = RuntimeLegacyImeTarget();
        if (!AddPendingRename(record, statePath, imeSource, imeTarget, error)) {
            discardNewPendingRenames();
            record->state = install_state::State::BackedUp;
            SaveState(*record, statePath, nullptr);
            return false;
        }
        const std::wstring uninstallerSource =
            pinyin_paths::JoinPath(versionDir, L"uninstaller.exe");
        const std::wstring uninstallerTarget =
            pinyin_paths::JoinPath(root, L"uninstaller.exe");
        if (!AddPendingRename(record, statePath, uninstallerSource,
                              uninstallerTarget, error)) {
            discardNewPendingRenames();
            record->state = install_state::State::BackedUp;
            SaveState(*record, statePath, nullptr);
            return false;
        }
    }

    bool taskExists = false;
    std::wstring taskError;
    if (ServiceTaskExists(&taskExists, &taskError) && taskExists) {
        if (!pinyin_tasks::SetTaskEnabled(
                pinyin_tasks::kServiceTaskName, false, &taskError)) {
            discardNewPendingRenames();
            record->state = install_state::State::BackedUp;
            SaveState(*record, statePath, nullptr);
            if (error != nullptr) *error = taskError;
            return false;
        }
        record->old_service_task_disabled = true;
    }
    record->detail = "waiting for reboot to finish installation";
    if (!SaveState(*record, statePath, error)) return false;

    if (!EnsureRebootFinalizeTasks(*record, error)) {
        if (record->old_service_task_disabled) {
            pinyin_tasks::SetTaskEnabled(pinyin_tasks::kServiceTaskName, true, nullptr);
            record->old_service_task_disabled = false;
        }
        discardNewPendingRenames();
        record->state = install_state::State::BackedUp;
        SaveState(*record, statePath, nullptr);
        return false;
    }

    if (!SchedulePendingRenames(*record, error)) {
        pinyin_tasks::DeleteTask(pinyin_tasks::kInstallFinalizeTaskName, nullptr);
        pinyin_tasks::DeleteTask(pinyin_tasks::kUserFinalizeTaskName, nullptr);
        if (record->old_service_task_disabled) {
            pinyin_tasks::SetTaskEnabled(pinyin_tasks::kServiceTaskName, true, nullptr);
            record->old_service_task_disabled = false;
        }
        discardNewPendingRenames();
        record->state = install_state::State::BackedUp;
        SaveState(*record, statePath, nullptr);
        return false;
    }
    record->state = install_state::State::PendingReboot;
    record->detail = "installation will finish after reboot";
    if (!SaveState(*record, statePath, error)) return false;
    return true;
}
enum class InstallSwitchResult {
    Committed,
    PendingReboot,
    Failed,
};

inline InstallSwitchResult ExecutePreparedInstall(
        install_state::Record* record,
        const std::wstring& statePath,
        std::wstring* warning = nullptr,
        std::wstring* error = nullptr) {
    if (record == nullptr) {
        if (error != nullptr) *error = L"安装事务记录为空";
        return InstallSwitchResult::Failed;
    }
    if (warning != nullptr) warning->clear();
    if (error != nullptr) error->clear();

    const std::wstring root = NormalizeDir(WidePath(record->install_root));
    const std::wstring versionDir = NormalizeDir(WidePath(record->install_dir));
    const bool firstInstall = record->previous_version_dir.empty();
    const std::wstring oldRoot = firstInstall
        ? std::wstring() : NormalizeDir(WidePath(record->previous_install_root));
    const std::wstring oldVersionDir = firstInstall
        ? std::wstring() : NormalizeDir(WidePath(record->previous_version_dir));
    const std::wstring imeSource =
        pinyin_paths::JoinPath(versionDir, pinyin_platform::kImeX86);
    const std::wstring imeTarget = RuntimeLegacyImeTarget();
    const std::wstring uninstallerSource =
        pinyin_paths::JoinPath(versionDir, L"uninstaller.exe");
    const std::wstring uninstallerTarget =
        pinyin_paths::JoinPath(root, L"uninstaller.exe");

    if (HasPendingRenameForPath(imeTarget) ||
        HasPendingRenameForPath(uninstallerTarget)) {
        if (error != nullptr) {
            *error = L"Windows 仍计划在重启时修改本次必须写入的系统文件，请先重启";
        }
        return InstallSwitchResult::Failed;
    }

    record->state = install_state::State::Switching;
    record->detail = "replacing IMM32 image";
    if (!SaveState(*record, statePath, error)) return InstallSwitchResult::Failed;
    if (!TestTransactionStage("before_ime_replace")) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) *error = L"测试注入失败: before_ime_replace";
        return InstallSwitchResult::Failed;
    }

    std::wstring stepError;
    TrackedReplaceResult imeReplace = ReplaceTrackedFile(
        record, statePath, imeSource, imeTarget, &stepError);
    if (imeReplace.fallback_required) {
        if (!EnterPendingReboot(record, statePath, error)) return InstallSwitchResult::Failed;
        return InstallSwitchResult::PendingReboot;
    }
    if (!imeReplace.ok) {
        if (error != nullptr) *error = stepError;
        return InstallSwitchResult::Failed;
    }

    if (!TestTransactionStage("after_ime_replace")) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) *error = L"测试注入失败: after_ime_replace";
        return InstallSwitchResult::Failed;
    }
    if (record->old_service_task_disabled) {
        pinyin_tasks::SetTaskEnabled(pinyin_tasks::kServiceTaskName, true, nullptr);
        record->old_service_task_disabled = false;
    }
    const std::wstring oldServiceRoot = oldRoot.empty() ? root : oldRoot;
    std::wstring serviceStopError;
    if (!RuntimeStopService(oldServiceRoot, &serviceStopError)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) {
            *error = L"旧版本词库服务停止失败";
            if (!serviceStopError.empty()) *error += L": " + serviceStopError;
        }
        return InstallSwitchResult::Failed;
    }

    record->detail = "switching registration";
    if (!SaveState(*record, statePath, error)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        return InstallSwitchResult::Failed;
    }
    if (!RuntimeInvokeMaintenance(
            versionDir, versionDir,
            firstInstall ? L"--maintenance-apply-first-install"
                         : L"--maintenance-update-registration-paths",
            L"", 180000, &stepError)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) {
            *error = stepError;
            if (!MaintenanceLogTail().empty()) *error += L"\r\n" + MaintenanceLogTail();
        }
        return InstallSwitchResult::Failed;
    }
    if (!TestTransactionStage("before_service_task") ||
        !RuntimeInvokeMaintenance(
            versionDir, versionDir, L"--maintenance-install-service-task", L"",
            120000, &stepError)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) *error = stepError;
        return InstallSwitchResult::Failed;
    }

    record->state = install_state::State::Verifying;
    record->detail = "starting new service";
    if (!SaveState(*record, statePath, error)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        return InstallSwitchResult::Failed;
    }
    if (!TestTransactionStage("before_service_start") ||
        !RuntimeStartService(versionDir, &stepError)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) {
            *error = L"新版本词库服务启动或就绪失败";
            if (!stepError.empty()) *error += L": " + stepError;
        }
        return InstallSwitchResult::Failed;
    }
    std::wstring verifyError;
    if (!TestTransactionStage("after_verify") ||
        !install_state::VerifyFiles(*record, &verifyError) ||
        !RuntimeVerifyInstalled(versionDir, &verifyError)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) *error = L"安装自检失败: " + verifyError;
        return InstallSwitchResult::Failed;
    }

    record->state = install_state::State::Committing;
    record->detail = "updating uninstaller and shortcuts";
    if (!SaveState(*record, statePath, error)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        return InstallSwitchResult::Failed;
    }
    if (!TestTransactionStage("before_uninstaller_replace")) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) *error = L"测试注入失败: before_uninstaller_replace";
        return InstallSwitchResult::Failed;
    }
    TrackedReplaceResult uninstallerReplace = ReplaceTrackedFile(
        record, statePath, uninstallerSource, uninstallerTarget, &stepError);
    if (uninstallerReplace.fallback_required) {
        if (!RevertActiveSwitch(record, false, &stepError)) {
            record->state = install_state::State::RepairRequired;
            record->detail = Utf8Path(stepError);
            SaveState(*record, statePath, nullptr);
            if (error != nullptr) *error = L"回滚切换失败: " + stepError;
            return InstallSwitchResult::Failed;
        }
        if (!EnterPendingReboot(record, statePath, error)) return InstallSwitchResult::Failed;
        return InstallSwitchResult::PendingReboot;
    }
    if (!uninstallerReplace.ok) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) *error = stepError;
        return InstallSwitchResult::Failed;
    }

    if (!TestTransactionStage("before_shortcuts") ||
        !RuntimeCommonShortcuts(
            versionDir, root, record->create_start_menu,
            record->create_desktop, &stepError)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) *error = L"创建公共快捷方式失败: " + stepError;
        return InstallSwitchResult::Failed;
    }
    if (!TestTransactionStage("before_uninstall_registry") ||
        !RuntimeWriteUninstallEntry(
            root, versionDir, WidePath(record->version),
            uninstallerTarget, &stepError)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        if (error != nullptr) *error = stepError;
        return InstallSwitchResult::Failed;
    }

    std::wstring userDetail;
    if (TestTransactionStage("before_user_context") &&
        RuntimeInvokeUserContext(versionDir, root, record->create_start_menu,
                          record->create_desktop, firstInstall, false,
                          &userDetail)) {
        record->user_context_applied = true;
        pinyin_tasks::DeleteTask(pinyin_tasks::kUserFinalizeTaskName, nullptr);
    } else if (warning != nullptr) {
        *warning = L"未更新实际交互用户的快捷方式或输入法状态: " + userDetail;
    }

    record->state = install_state::State::Cleaning;
    record->detail = "cleaning superseded versions";
    if (!SaveState(*record, statePath, error)) {
        RollbackFailedInstall(record, statePath, true, nullptr);
        return InstallSwitchResult::Failed;
    }

    std::wstring cleanupWarning;
    RuntimeCleanupAfterCommit(*record, &cleanupWarning);
    if (!cleanupWarning.empty()) {
        if (warning != nullptr) {
            if (!warning->empty()) *warning += L"\r\n";
            *warning += cleanupWarning;
        }
    }
    record->replacements.clear();
    record->pending_renames.clear();
    record->state = install_state::State::Normal;
    record->detail = "installation committed";
    if (!SaveState(*record, statePath, error)) {
        return InstallSwitchResult::Failed;
    }
    return InstallSwitchResult::Committed;
}

enum class FinalizeResult {
    Finalized,
    WaitingForReboot,
    Failed,
};

inline void MarkTransactionFailure(install_state::Record* record,
                                   const std::wstring& statePath,
                                   const std::wstring& message) {
    if (record == nullptr) return;
    record->state = install_state::State::RepairRequired;
    record->detail = Utf8Path(message);
    SaveState(*record, statePath, nullptr);
}

inline FinalizeResult FinalizePendingTransaction(
        const std::wstring& installRoot,
        std::wstring* detail = nullptr,
        std::wstring* warning = nullptr) {
    if (detail != nullptr) detail->clear();
    if (warning != nullptr) warning->clear();
    const std::wstring root = NormalizeDir(installRoot);
    const std::wstring statePath = StatePathFor(root);
    install_state::Record record;
    bool present = false;
    std::wstring error;
    if (!LoadStateIfPresent(statePath, &record, &present, &error)) {
        if (detail != nullptr) *detail = error;
        return FinalizeResult::Failed;
    }
    if (!present) {
        if (detail != nullptr) *detail = L"没有待完成安装事务";
        return FinalizeResult::Finalized;
    }
    if (record.state == install_state::State::Normal) {
        if (detail != nullptr) *detail = L"安装事务已完成";
        return FinalizeResult::Finalized;
    }
    if (record.pending_renames.empty()) {
        if (detail != nullptr) *detail = L"事务没有待重启文件替换记录";
        return FinalizeResult::Failed;
    }

    bool applied = false;
    if (!install_state::VerifyPendingRenamesApplied(record, &applied, &error)) {
        MarkTransactionFailure(&record, statePath, error);
        if (detail != nullptr) *detail = error;
        return FinalizeResult::Failed;
    }
    if (!applied) {
        if (detail != nullptr) *detail = L"等待重启完成文件替换";
        return FinalizeResult::WaitingForReboot;
    }
    if (!install_state::VerifyFiles(record, &error)) {
        MarkTransactionFailure(&record, statePath, error);
        if (detail != nullptr) *detail = error;
        return FinalizeResult::Failed;
    }

    const std::wstring versionDir = NormalizeDir(WidePath(record.install_dir));
    const bool firstInstall = record.previous_version_dir.empty();
    std::wstring stepError;
    if (!RuntimeInvokeMaintenance(
            versionDir, versionDir,
            firstInstall ? L"--maintenance-apply-first-install"
                         : L"--maintenance-update-registration-paths",
            L"", 180000, &stepError) ||
        !RuntimeInvokeMaintenance(
            versionDir, versionDir, L"--maintenance-install-service-task", L"", 120000,
            &stepError) ||
        !RuntimeStartService(versionDir)) {
        MarkTransactionFailure(&record, statePath, stepError.empty()
            ? L"重启后注册或服务启动失败" : stepError);
        pinyin_tasks::DeleteTask(pinyin_tasks::kInstallFinalizeTaskName, nullptr);
        pinyin_tasks::DeleteTask(pinyin_tasks::kUserFinalizeTaskName, nullptr);
        if (detail != nullptr) {
            *detail = record.detail.empty() ? L"重启后注册或服务启动失败"
                                            : WidePath(record.detail);
        }
        return FinalizeResult::Failed;
    }
    if (!RuntimeVerifyInstalled(versionDir, &error)) {
        MarkTransactionFailure(&record, statePath, error);
        pinyin_tasks::DeleteTask(pinyin_tasks::kInstallFinalizeTaskName, nullptr);
        pinyin_tasks::DeleteTask(pinyin_tasks::kUserFinalizeTaskName, nullptr);
        if (detail != nullptr) *detail = error;
        return FinalizeResult::Failed;
    }

    const std::wstring uninstaller =
        pinyin_paths::JoinPath(root, L"uninstaller.exe");
    if (!RuntimeWriteUninstallEntry(root, versionDir, WidePath(record.version),
                                   uninstaller, &error) ||
        !RuntimeCommonShortcuts(
            versionDir, root, record.create_start_menu,
            record.create_desktop, &error)) {
        MarkTransactionFailure(&record, statePath, error);
        pinyin_tasks::DeleteTask(pinyin_tasks::kInstallFinalizeTaskName, nullptr);
        pinyin_tasks::DeleteTask(pinyin_tasks::kUserFinalizeTaskName, nullptr);
        if (detail != nullptr) *detail = error;
        return FinalizeResult::Failed;
    }

    record.state = install_state::State::Cleaning;
    record.detail = "post-reboot cleanup";
    if (!SaveState(record, statePath, &error)) {
        MarkTransactionFailure(&record, statePath, error);
        if (detail != nullptr) *detail = error;
        return FinalizeResult::Failed;
    }

    std::wstring cleanupWarning;
    RuntimeCleanupAfterCommit(record, &cleanupWarning);
    record.replacements.clear();
    record.pending_renames.clear();
    record.old_service_task_disabled = false;
    record.state = install_state::State::Normal;
    record.detail = "installation finalized after reboot";
    if (!SaveState(record, statePath, &error)) {
        if (detail != nullptr) *detail = error;
        return FinalizeResult::Failed;
    }

    if (!record.user_context_applied) {
        std::wstring taskError;
        const std::wstring exe = pinyin_paths::JoinPath(versionDir, L"PinyinIME.exe");
        const std::wstring args =
            L"--maintenance-user-finalize --install-root " +
            pinyin_paths::QuoteCommandLineArgument(root);
        if (pinyin_tasks::EnsureSystemTask(
                pinyin_tasks::kUserFinalizeTaskName,
                pinyin_tasks::TriggerKind::Logon, exe, args, versionDir,
                &taskError)) {
            DWORD exitCode = 1;
            std::wstring userError;
            const std::wstring helperArgs =
                L"--maintenance-user-context --install-root " +
                pinyin_paths::QuoteCommandLineArgument(root) +
                L" --version-dir " + pinyin_paths::QuoteCommandLineArgument(versionDir) +
                L" --create-start-menu " + (record.create_start_menu ? L"1" : L"0") +
                L" --create-desktop " + (record.create_desktop ? L"1" : L"0") +
                L" --first-install " + (firstInstall ? L"1" : L"0");
            if (installer_user_context::RunForActiveInteractiveUser(
                    exe, helperArgs, versionDir, 60000, &exitCode, &userError)) {
                record.user_context_applied = true;
                SaveState(record, statePath, nullptr);
                pinyin_tasks::DeleteTask(pinyin_tasks::kUserFinalizeTaskName, nullptr);
            } else if (warning != nullptr) {
                *warning = L"用户级收尾将在下次登录时执行: " + userError;
            }
        } else if (warning != nullptr) {
            *warning = L"无法注册登录时用户收尾任务: " + taskError;
        }
    }
    if (!cleanupWarning.empty() && warning != nullptr) {
        if (!warning->empty()) *warning += L"\r\n";
        *warning += cleanupWarning;
    }
    pinyin_tasks::DeleteTask(pinyin_tasks::kInstallFinalizeTaskName, nullptr);
    if (detail != nullptr) *detail = L"安装已在重启后完成";
    return FinalizeResult::Finalized;
}

enum class RecoveryResult {
    NoTransaction,
    Recovered,
    PendingReboot,
    Failed,
};

inline RecoveryResult RecoverInstallTransaction(
        const std::wstring& installRoot,
        std::wstring* detail = nullptr) {
    if (detail != nullptr) detail->clear();
    const std::wstring root = NormalizeDir(installRoot);
    const std::wstring statePath = StatePathFor(root);
    install_state::Record record;
    bool present = false;
    std::wstring error;
    if (!LoadStateIfPresent(statePath, &record, &present, &error)) {
        if (detail != nullptr) *detail = error;
        return RecoveryResult::Failed;
    }
    if (!present || record.state == install_state::State::Normal) {
        return RecoveryResult::NoTransaction;
    }
    if (record.state == install_state::State::Uninstalling ||
        record.state == install_state::State::UninstallPendingReboot) {
        if (detail != nullptr) *detail = L"检测到未完成卸载，请先重新运行卸载程序";
        return RecoveryResult::Failed;
    }
    if (record.state == install_state::State::PendingReboot ||
        (record.state == install_state::State::RepairRequired &&
         !record.pending_renames.empty())) {
        const FinalizeResult finalized =
            FinalizePendingTransaction(root, detail, nullptr);
        if (finalized == FinalizeResult::Finalized) return RecoveryResult::Recovered;
        if (finalized == FinalizeResult::WaitingForReboot) {
            return RecoveryResult::PendingReboot;
        }
        return RecoveryResult::Failed;
    }
    if (record.state == install_state::State::Cleaning) {
        std::wstring cleanupWarning;
        RuntimeCleanupAfterCommit(record, &cleanupWarning);
        record.replacements.clear();
        record.pending_renames.clear();
        record.state = install_state::State::Normal;
        record.detail = "previous cleanup completed";
        if (!SaveState(record, statePath, &error)) {
            if (detail != nullptr) *detail = error;
            return RecoveryResult::Failed;
        }
        if (detail != nullptr) *detail = L"已完成上次安装的清理";
        return RecoveryResult::Recovered;
    }

    // Prepared/BackedUp transactions have not touched system state yet;
    // Switching/Verifying/Committing/RepairRequired records are rolled back.
    if (record.state == install_state::State::Prepared ||
        record.state == install_state::State::BackedUp) {
        size_t targetFailures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(
                WidePath(record.install_dir), &targetFailures)) {
            pinyin_file_ops::ScheduleTreeDeleteAtReboot(WidePath(record.install_dir));
        }
        targetFailures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(
                WidePath(record.dict_dir), &targetFailures)) {
            pinyin_file_ops::ScheduleTreeDeleteAtReboot(WidePath(record.dict_dir));
        }
    } else {
        if (!RevertActiveSwitch(&record, true, &error)) {
            MarkTransactionFailure(&record, statePath, error);
            if (detail != nullptr) *detail = error;
            return RecoveryResult::Failed;
        }
    }
    const std::wstring backupDir = pinyin_paths::JoinPath(
        pinyin_paths::JoinPath(root, L"maintenance\\backups"),
        WidePath(record.operation_id));
    if (DirExists(backupDir)) {
        size_t failures = 0;
        if (!pinyin_file_ops::DeleteTreeImmediate(backupDir, &failures)) {
            pinyin_file_ops::ScheduleTreeDeleteAtReboot(backupDir);
        }
    }
    if (!install_state::Remove(statePath, &error)) {
        if (detail != nullptr) *detail = error;
        return RecoveryResult::Failed;
    }
    if (detail != nullptr) *detail = L"已回滚上次未完成安装";
    return RecoveryResult::Recovered;
}

}  // namespace installer_tx
