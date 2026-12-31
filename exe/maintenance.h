#pragma once
// exe/maintenance.h - non-UI registration/service operations.
//
// The installer and uninstaller invoke these operations through PinyinIME.exe
// command-line switches, so machine-wide installs reuse the same COM/TSF and
// dictionary-service code as the settings application.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fstream>
#include <string>
#include <vector>
#include <algorithm>

#include "../shared/ime_ipc.h"
#include "../shared/pinyin_settings.h"
#include "../shared/theme_utils.h"
#include "../shared/dict_binary.h"
#include "../shared/dictionary_manifest.h"
#include "../shared/runtime_paths.h"
#include "../shared/dictionary_build.h"
#include "../shared/dictionary_version_stamp.h"
#include "pinyin_version.h"
#include "registration.h"
#include "service_manager.h"
#include "../shared/install_state.h"
#include "../shared/file_operations.h"
#include "../installer/shortcuts.h"
#include "../installer/user_context.h"
#include "../installer/install_transaction.h"

namespace maintenance {

inline const wchar_t* VersionString() { return PINYINIME_VERSION; }

inline void AppendLog(const std::wstring& message) {
    pinyin_paths::EnsurePinyinDataDirectoriesW();
    const std::wstring path = pinyin_paths::JoinPath(
        pinyin_paths::GetPinyinLogsDirectoryW(), L"maintenance.log");
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    std::wstring line = message + L"\r\n";
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(),
                                          nullptr, 0, nullptr, nullptr);
    if (bytes > 0) {
        std::string utf8((size_t)bytes, '\0');
        WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(),
                            utf8.data(), bytes, nullptr, nullptr);
        DWORD written = 0;
        WriteFile(file, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    }
    CloseHandle(file);
}

inline std::wstring NormalizeDirectory(std::wstring path) {
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    return path;
}

inline bool FileExists(const std::wstring& path) {
    DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool DirectoryExists(const std::wstring& path) {
    DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

inline std::string ReadText(const std::wstring& path, size_t maxBytes = 65536) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return {};
    std::string text(maxBytes, '\0');
    in.read(text.data(), (std::streamsize)text.size());
    text.resize((size_t)in.gcount());
    return text;
}

inline bool WriteTextAtomic(const std::wstring& path, const std::string& text) {
    const std::wstring temp = path + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(file, text.data(), (DWORD)text.size(), &written, nullptr);
    CloseHandle(file);
    if (!ok || written != text.size()) {
        DeleteFileW(temp.c_str());
        return false;
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

inline bool EnsureRuntimeDefaults(std::wstring* detail = nullptr) {
    if (!pinyin_paths::EnsurePinyinDataDirectoriesW()) {
        if (detail) *detail = L"无法创建 ProgramData\\PinyinIME 目录";
        return false;
    }
    const std::wstring settings = pinyin_paths::GetPinyinSettingsPathW();
    if (!FileExists(settings)) {
        PinyinSettings defaults;
        pinyin_theme::ApplyFirstInstallAppearance(defaults);
        if (!defaults.saveToFile(pinyin_paths::Utf8FromWide(settings))) {
            if (detail) *detail = L"无法创建 settings.json";
            return false;
        }
    }
    const std::wstring userDict = pinyin_paths::GetPinyinUserDictPathW();
    if (!FileExists(userDict)) {
        const std::string header = "# PinyinIME user dictionary v2 - pinyin\tword\tweight\r\n";
        if (!WriteTextAtomic(userDict, header)) {
            if (detail) *detail = L"无法创建 user.dict";
            return false;
        }
    }
    return true;
}

struct ProcessResult {
    bool started = false;
    bool timedOut = false;
    DWORD exitCode = 1;
    std::string output;
};

inline ProcessResult RunProcessCapture(const std::wstring& commandLine,
                                       const std::wstring& workingDirectory,
                                       DWORD timeoutMs) {
    ProcessResult result;
    pinyin_paths::EnsurePinyinDataDirectoriesW();
    const std::wstring outputPath = pinyin_paths::JoinPath(
        pinyin_paths::GetPinyinLogsDirectoryW(), L"maintenance-process.log");
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE output = CreateFileW(outputPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output == INVALID_HANDLE_VALUE) return result;

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = output;
    si.hStdError = output;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> buffer(commandLine.begin(), commandLine.end());
    buffer.push_back(L'\0');
    result.started = CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr,
        workingDirectory.empty() ? nullptr : workingDirectory.c_str(),
        &si, &pi) != FALSE;
    CloseHandle(output);
    if (!result.started) return result;

    CloseHandle(pi.hThread);
    DWORD wait = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (wait == WAIT_TIMEOUT) {
        result.timedOut = true;
        TerminateProcess(pi.hProcess, 124);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    GetExitCodeProcess(pi.hProcess, &result.exitCode);
    CloseHandle(pi.hProcess);
    result.output = ReadText(outputPath, 32768);
    return result;
}

inline bool CompileDictionaryTo(const std::wstring& installDirectory,
                                const std::wstring& dataDir,
                                std::wstring* detail = nullptr) {
    const std::wstring installDir = NormalizeDirectory(installDirectory);
    const std::wstring compiler = pinyin_paths::JoinPath(installDir, L"dict_compiler.exe");
    const std::wstring cnDicts = pinyin_paths::JoinPath(installDir, L"cn_dicts");
    const std::wstring enDicts = pinyin_paths::JoinPath(installDir, L"en_dicts");
    const std::wstring professionalDicts =
        pinyin_paths::JoinPath(installDir, L"professional_dicts");

    if (!pinyin_paths::EnsurePinyinDataDirectoriesW() ||
        !pinyin_paths::EnsureDirectoryW(dataDir)) {
        if (detail) *detail = L"无法创建词库输出目录";
        return false;
    }
    if (!FileExists(compiler) || !DirectoryExists(cnDicts) ||
        !DirectoryExists(enDicts) || !DirectoryExists(professionalDicts)) {
        if (detail) *detail = L"安装目录缺少 dict_compiler.exe、cn_dicts、en_dicts 或 professional_dicts";
        return false;
    }

    // Serialize compiler invocations with a named mutex, not a lock file.
    // A stale dict.bin.lock from older builds is removed below.
    HANDLE compileMutex = nullptr;
    std::wstring mutexError;
    if (!pinyin_dict::AcquireDictionaryCompileMutex(&compileMutex, 10 * 60 * 1000,
                                                     &mutexError)) {
        if (detail) *detail = L"另一个词库编译任务正在运行";
        AppendLog(L"Dictionary compile mutex failed: " + mutexError);
        return false;
    }
    DeleteFileW(pinyin_paths::JoinPath(dataDir, L"dict.bin.lock").c_str());

    const std::wstring staging = pinyin_paths::JoinPath(
        dataDir,
        L".dict-build-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetTickCount64()));
    pinyin_dict::CleanupDictionaryStaging(staging);
    if (!pinyin_paths::EnsureDirectoryW(staging)) {
        pinyin_dict::ReleaseDictionaryCompileMutex(&compileMutex);
        if (detail) *detail = L"无法创建词库临时目录";
        return false;
    }

    auto fail = [&](const std::wstring& message, const std::string& output = {}) {
        pinyin_dict::CleanupDictionaryStaging(staging);
        pinyin_dict::ReleaseDictionaryCompileMutex(&compileMutex);
        if (detail) {
            *detail = message;
            if (!output.empty()) {
                const size_t tailStart = output.size() > 1000 ? output.size() - 1000 : 0;
                *detail += L"\r\n" + utf8ToWide(output.substr(tailStart));
            }
        }
        AppendLog(L"Dictionary compile failed: " + message);
        return false;
    };

    const std::wstring stagedDict = pinyin_paths::JoinPath(staging, L"dict.bin");
    const std::wstring command = L"\"" + compiler + L"\" \"" + cnDicts +
        L"\" \"" + stagedDict + L"\" --max-chars " +
        std::to_wstring(kPinyinDictionaryMaxChars) + L" --hotwords " +
        std::to_wstring(kPinyinDictionaryHotwords);
    AppendLog(L"Compiling dictionary: " + command);
    ProcessResult process = RunProcessCapture(command, installDir, 10 * 60 * 1000);
    if (!process.started) return fail(L"无法启动 dict_compiler.exe", process.output);
    if (process.timedOut) return fail(L"词库编译超时", process.output);
    if (process.exitCode != 0) return fail(L"词库编译失败", process.output);

    std::string lastOptionalOutput;
    std::wstring lastOptionalLabel;
    const auto runOptional = [&](const std::wstring& schema,
                                 const std::wstring& label) -> bool {
        const std::wstring outputPath = pinyin_paths::JoinPath(
            staging, schema == L"en" ? L"en_dict.bin" : L"cn_en.bin");
        const std::wstring optionalCommand = L"\"" + compiler + L"\" \"" +
            enDicts + L"\" \"" + outputPath + L"\" --schema " + schema +
            L" --outdir \"" + staging + L"\"";
        AppendLog(L"Compiling optional dictionary: " + optionalCommand);
        ProcessResult optional = RunProcessCapture(optionalCommand, installDir,
                                                   10 * 60 * 1000);
        if (!optional.started || optional.timedOut || optional.exitCode != 0) {
            lastOptionalOutput = optional.output;
            lastOptionalLabel = label;
            return false;
        }
        return true;
    };

    if (!runOptional(L"en", L"英文词库") ||
        !runOptional(L"mixed-csv", L"双拼混合词库") ||
        !runOptional(L"mixed", L"中英文混合词库")) {
        return fail(lastOptionalLabel + L"编译失败", lastOptionalOutput);
    }

    const std::wstring stagedProfessional = pinyin_paths::JoinPath(
        staging, L"professional");
    if (!pinyin_paths::EnsureDirectoryW(stagedProfessional)) {
        return fail(L"无法创建专业词库临时目录");
    }
    const std::wstring professionalCommand = L"\"" + compiler + L"\" \"" +
        professionalDicts + L"\" \"" + stagedProfessional +
        L"\" --schema professional";
    AppendLog(L"Compiling professional dictionaries: " + professionalCommand);
    ProcessResult professional = RunProcessCapture(
        professionalCommand, installDir, 10 * 60 * 1000);
    if (!professional.started) {
        return fail(L"无法启动专业词库编译", professional.output);
    }
    if (professional.timedOut) {
        return fail(L"专业词库编译超时", professional.output);
    }
    if (professional.exitCode != 0) {
        return fail(L"专业词库编译失败", professional.output);
    }

    const std::wstring stamp = pinyin_dict::CurrentDictionaryVersionStamp();
    std::wstring publishError;
    if (!pinyin_dict::PublishDictionaryStaging(staging, dataDir, stamp, &publishError)) {
        return fail(L"无法发布新词库: " + publishError);
    }

    pinyin_dict::CleanupDictionaryStaging(staging);
    pinyin_dict::ReleaseDictionaryCompileMutex(&compileMutex);
    if (detail) *detail = L"词库编译完成";
    AppendLog(L"Dictionary compile succeeded");
    return true;
}


inline bool UnregisterInstallation(const std::wstring& installDirectory, std::wstring* detail = nullptr) {
    bool ok = true;
    std::wstring stopRoot =
        pinyin_paths::GetPinyinInstallRootFromVersionDirectory(installDirectory);
    if (stopRoot.empty()) stopRoot = installDirectory;
    std::wstring stopError;
    if (!ServiceManager::stopService(8000, stopRoot, &stopError)) {
        ok = false;
        AppendLog(L"Dictionary service stop failed during unregister: " + stopError);
    }
    std::wstring taskError;
    if (!ServiceManager::uninstallAutoStart(&taskError)) {
        ok = false;
        AppendLog(L"Dictionary service task delete failed during unregister: " +
                  taskError);
    }

    const TsfRegistrationResult registration = UnregisterTsfInstallation(
        NormalizeDirectory(installDirectory));
    if (TsfRegistrationFailed(registration)) {
        ok = false;
        AppendLog(L"UnregisterTsfInstallation failed: " +
                  TsfRegistrationSummary(registration));
    }
    if (detail) *detail = ok ? L"输入法注销完成" : L"输入法注销完成，但部分组件返回错误";
    AppendLog(ok ? L"Unregistration completed" : L"Unregistration completed with warnings");
    return ok;
}

inline bool WriteCurrentUserRunEntry(const std::wstring& versionDirectory,
                                     std::wstring* error = nullptr) {
    if (error != nullptr) error->clear();
    const std::wstring exe = pinyin_paths::JoinPath(versionDirectory, L"PinyinIME.exe");
    const std::wstring command = L"\"" + exe + L"\" --tray";
    HKEY key = nullptr;
    LONG result = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        0, nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (result != ERROR_SUCCESS) {
        if (error != nullptr) {
            *error = L"无法写入当前用户自启动项: " + pinyin_file_ops::FormatWin32Error(
                static_cast<DWORD>(result));
        }
        return false;
    }
    result = RegSetValueExW(
        key, L"PinyinIMEHelper", 0, REG_SZ,
        reinterpret_cast<const BYTE*>(command.c_str()),
        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    if (result != ERROR_SUCCESS) {
        if (error != nullptr) {
            *error = L"无法写入当前用户自启动项: " + pinyin_file_ops::FormatWin32Error(
                static_cast<DWORD>(result));
        }
        return false;
    }
    return true;
}

inline bool RemoveCurrentUserRunEntry(std::wstring* error = nullptr) {
    if (error != nullptr) error->clear();
    HKEY key = nullptr;
    const LONG open = RegOpenKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        0, KEY_SET_VALUE, &key);
    if (open == ERROR_FILE_NOT_FOUND || open == ERROR_PATH_NOT_FOUND) return true;
    if (open != ERROR_SUCCESS) {
        if (error != nullptr) {
            *error = L"无法打开当前用户自启动项: " + pinyin_file_ops::FormatWin32Error(
                static_cast<DWORD>(open));
        }
        return false;
    }
    const LONG result = RegDeleteValueW(key, L"PinyinIMEHelper");
    RegCloseKey(key);
    if (result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND) return true;
    if (error != nullptr) {
        *error = L"无法删除当前用户自启动项: " + pinyin_file_ops::FormatWin32Error(
            static_cast<DWORD>(result));
    }
    return false;
}

inline bool RunUserContextInstall(const std::wstring& installRoot,
                                  const std::wstring& versionDirectory,
                                  bool createStartMenu,
                                  bool createDesktop,
                                  bool firstInstall,
                                  std::wstring* detail = nullptr) {
    if (detail != nullptr) detail->clear();
    const std::wstring versionDir = NormalizeDirectory(versionDirectory);
    const std::wstring root = NormalizeDirectory(installRoot);
    if (versionDir.empty() || root.empty()) {
        if (detail != nullptr) *detail = L"用户上下文参数无效";
        return false;
    }
    EnsureRuntimeDefaults(nullptr);
    std::wstring error;
    if (!WriteCurrentUserRunEntry(versionDir, &error)) {
        if (detail != nullptr) *detail = error;
        return false;
    }
    if (!installer_shortcuts::CreateCurrentUserShortcuts(
            versionDir, root, createStartMenu, createDesktop, &error)) {
        RemoveCurrentUserRunEntry(nullptr);
        installer_shortcuts::RemoveCurrentUserShortcuts();
        if (detail != nullptr) *detail = error;
        return false;
    }
    if (firstInstall) {
        const auto klids = pinyin_tsf::FindLegacyImeKeys();
        if (klids.empty()) {
            if (detail != nullptr) *detail = L"未找到已注册的 IMM32 键盘布局";
            return false;
        }
        const HRESULT activated = pinyin_tsf::ActivateLegacyImeForCurrentUser(klids.front());
        if (FAILED(activated)) {
            RemoveCurrentUserRunEntry(nullptr);
            installer_shortcuts::RemoveCurrentUserShortcuts();
            if (detail != nullptr) {
                *detail = L"无法为当前用户启用 IMM32 输入法";
            }
            return false;
        }
    }
    if (detail != nullptr) *detail = L"用户级快捷方式、自启动项和输入法状态已更新";
    return true;
}

inline bool RunUserContextCleanup(std::wstring* detail = nullptr) {
    if (detail != nullptr) detail->clear();
    bool ok = true;
    std::wstring error;
    if (!RemoveCurrentUserRunEntry(&error)) ok = false;
    installer_shortcuts::RemoveCurrentUserShortcuts();
    pinyin_tsf::RemoveAllLegacyImeUserState();
    if (detail != nullptr) {
        *detail = ok ? L"当前用户自启动项、快捷方式和输入法状态已清理"
                     : error;
    }
    return ok;
}

inline bool RunUserFinalizeAsSystem(const std::wstring& installRoot,
                                    std::wstring* detail = nullptr) {
    if (detail != nullptr) detail->clear();
    const std::wstring root = NormalizeDirectory(installRoot);
    install_state::Record state;
    std::wstring error;
    if (!install_state::Load(&state, install_state::StatePathForRoot(root), &error)) {
        if (detail != nullptr) *detail = L"无法读取用户收尾状态: " + error;
        return false;
    }
    if (state.operation == install_state::Operation::Uninstall ||
        state.state == install_state::State::Uninstalling ||
        state.state == install_state::State::UninstallPendingReboot) {
        if (detail != nullptr) *detail = L"卸载事务进行中，跳过用户收尾";
        return false;
    }
    std::wstring versionDirectory;
    if (!install_state::detail::Utf8ToWide(state.install_dir, &versionDirectory)) {
        if (detail != nullptr) *detail = L"用户收尾版本目录编码无效";
        return false;
    }
    const std::wstring exe = pinyin_paths::JoinPath(versionDirectory, L"PinyinIME.exe");
    const bool firstInstall = state.previous_version_dir.empty();
    std::wstring args = L"--maintenance-user-context --install-root " +
        pinyin_paths::QuoteCommandLineArgument(root) +
        L" --version-dir " + pinyin_paths::QuoteCommandLineArgument(versionDirectory) +
        L" --create-start-menu " + (state.create_start_menu ? L"1" : L"0") +
        L" --create-desktop " + (state.create_desktop ? L"1" : L"0") +
        L" --first-install " + (firstInstall ? L"1" : L"0");
    DWORD exitCode = 1;
    if (!installer_user_context::RunForActiveInteractiveUser(
            exe, args, versionDirectory, 60000, &exitCode, &error)) {
        if (detail != nullptr) *detail = error;
        return false;
    }
    state.user_context_applied = true;
    if (!install_state::Save(state, install_state::StatePathForRoot(root), &error)) {
        if (detail != nullptr) *detail = L"用户上下文完成但状态保存失败: " + error;
        return false;
    }
    pinyin_tasks::DeleteTask(pinyin_tasks::kUserFinalizeTaskName, nullptr);
    if (detail != nullptr) *detail = L"实际交互用户的设置、快捷方式和输入法状态已完成";
    return true;
}

inline bool ApplyFirstInstallRegistration(const std::wstring& versionDir,
                                          std::wstring* detail = nullptr) {
    const TsfRegistrationResult registration =
        RegisterTsfInstallationMachineOnly(versionDir);
    if (TsfRegistrationFailed(registration)) {
        if (detail != nullptr) {
            *detail = L"TSF 首次安装注册失败: " + TsfRegistrationSummary(registration);
        }
        return false;
    }
    std::wstring klid;
    const HRESULT legacy = pinyin_tsf::EnsureLegacyImeMachineRegistration(&klid);
    if (FAILED(legacy) || klid.empty()) {
        if (detail != nullptr) *detail = L"IMM32 键盘布局注册失败";
        return false;
    }
    if (detail != nullptr) *detail = L"首次安装注册完成";
    return true;
}

inline bool UpdateExistingRegistrationPaths(const std::wstring& versionDir,
                                            std::wstring* detail = nullptr) {
    const TsfRegistrationResult registration =
        UpdateTsfRegistrationPaths(versionDir);
    if (TsfRegistrationFailed(registration)) {
        if (detail != nullptr) {
            *detail = L"更新 TSF/COM 路径失败: " + TsfRegistrationSummary(registration);
        }
        return false;
    }
    if (pinyin_tsf::FindLegacyImeKeys().empty()) {
        std::wstring klid;
        const HRESULT legacy = pinyin_tsf::EnsureLegacyImeMachineRegistration(&klid);
        if (FAILED(legacy) || klid.empty()) {
            if (detail != nullptr) *detail = L"修复 IMM32 键盘布局失败";
            return false;
        }
    }
    if (detail != nullptr) *detail = L"TSF/COM 注册路径已切换到当前版本";
    return true;
}
inline int RunMaintenanceCommand(int argc, wchar_t** argv) {
    const std::wstring moduleDir = NormalizeDirectory(pinyin_paths::ModuleDirectoryW());
    std::wstring installDir = moduleDir;
    std::wstring installRoot;
    std::wstring dictDir = pinyin_paths::GetPinyinDictDirectoryW();
    std::wstring command;
    bool createStartMenu = true;
    bool createDesktop = true;
    bool firstInstall = false;
    bool enabled = true;
    for (int i = 0; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--install-dir" && i + 1 < argc) {
            installDir = NormalizeDirectory(argv[++i]);
        } else if (arg == L"--version-dir" && i + 1 < argc) {
            installDir = NormalizeDirectory(argv[++i]);
        } else if (arg == L"--install-root" && i + 1 < argc) {
            installRoot = NormalizeDirectory(argv[++i]);
        } else if (arg == L"--dict-dir" && i + 1 < argc) {
            dictDir = NormalizeDirectory(argv[++i]);
        } else if (arg == L"--create-start-menu" && i + 1 < argc) {
            createStartMenu = wcscmp(argv[++i], L"1") == 0;
        } else if (arg == L"--create-desktop" && i + 1 < argc) {
            createDesktop = wcscmp(argv[++i], L"1") == 0;
        } else if (arg == L"--first-install" && i + 1 < argc) {
            firstInstall = wcscmp(argv[++i], L"1") == 0;
        } else if (arg == L"--enabled" && i + 1 < argc) {
            enabled = wcscmp(argv[++i], L"1") == 0;
        } else if (arg.rfind(L"--maintenance-", 0) == 0) {
            command = arg;
        }
    }
    if (command.empty()) return -1;

    std::wstring detail;
    if (command == L"--maintenance-finalize") {
        const installer_tx::FinalizeResult result =
            installer_tx::FinalizePendingTransaction(installRoot, &detail, nullptr);
        AppendLog(command + L": " + detail);
        if (result == installer_tx::FinalizeResult::Finalized) return 0;
        if (result == installer_tx::FinalizeResult::WaitingForReboot) return 2;
        return 1;
    }
    bool ok = false;
    if (command == L"--maintenance-compile-dict") {
        ok = CompileDictionaryTo(installDir, dictDir, &detail);
    } else if (command == L"--maintenance-apply-first-install") {
        ok = ApplyFirstInstallRegistration(installDir, &detail);
    } else if (command == L"--maintenance-update-registration-paths") {
        ok = UpdateExistingRegistrationPaths(installDir, &detail);
    } else if (command == L"--maintenance-install-service-task") {
        ok = ServiceManager::installAutoStart(installDir, &detail);
    } else if (command == L"--maintenance-start-service") {
        ok = ServiceManager::ensureServiceRunning(installDir, &detail);
        if (ok) detail = L"词库服务已就绪";
        else if (detail.empty()) detail = L"词库服务启动失败";
    } else if (command == L"--maintenance-stop-service") {
        const std::wstring allowed = installRoot.empty() ? installDir : installRoot;
        std::wstring stopError;
        ok = ServiceManager::stopService(8000, allowed, &stopError);
        detail = ok ? L"词库服务已停止"
                    : L"词库服务停止失败: " + stopError;
    } else if (command == L"--maintenance-unregister") {
        ok = UnregisterInstallation(installDir, &detail);
    } else if (command == L"--maintenance-user-context") {
        ok = RunUserContextInstall(
            installRoot.empty() ? pinyin_paths::GetPinyinInstallRootFromVersionDirectory(installDir) : installRoot,
            installDir, createStartMenu, createDesktop, firstInstall, &detail);
    } else if (command == L"--maintenance-user-cleanup") {
        ok = RunUserContextCleanup(&detail);
    } else if (command == L"--maintenance-user-finalize") {
        ok = RunUserFinalizeAsSystem(installRoot, &detail);
    } else if (command == L"--maintenance-enable-service-task") {
        ok = ServiceManager::setAutoStartEnabled(true, &detail);
    } else if (command == L"--maintenance-disable-service-task") {
        ok = ServiceManager::setAutoStartEnabled(false, &detail);
    } else {
        return -1;
    }

    AppendLog(command + L": " + detail);
    return ok ? 0 : 1;
}
} // namespace maintenance
