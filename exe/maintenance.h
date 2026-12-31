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
#include "pinyin_version.h"
#include "registration.h"
#include "service_manager.h"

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
                                const std::wstring& versionId,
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
        pinyin_paths::GetPinyinCacheDirectoryW(),
        L"dict-build-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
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

    const std::wstring stampSource =
        versionId.empty() ? std::wstring(VersionString()) : versionId;
    const std::wstring stamp = PinyinDictionaryVersionStamp(stampSource.c_str());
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


inline bool CompileDictionary(const std::wstring& installDirectory,
                              std::wstring* detail = nullptr) {
    return CompileDictionaryTo(
        installDirectory,
        pinyin_paths::GetPinyinDictDirectoryW(),
        VersionString(),
        detail);
}

inline bool RegisterInstallationFilesOnly(const std::wstring& installDirectory,
                                          std::wstring* detail = nullptr) {
    const std::wstring installDir = NormalizeDirectory(installDirectory);
    const auto components =
        pinyin_platform::RequiredInputComponentNames(pinyin_platform::CurrentPlatform());
    for (const std::wstring& name : components) {
        if (!FileExists(pinyin_paths::JoinPath(installDir, name))) {
            if (detail) *detail = L"找不到 " + name;
            return false;
        }
    }
    if (!EnsureRuntimeDefaults(detail)) return false;

    const TsfRegistrationResult registration = RegisterTsfInstallation(installDir);
    if (TsfRegistrationFailed(registration)) {
        AppendLog(L"RegisterTsfInstallation failed: " +
                  TsfRegistrationSummary(registration));
        if (detail) *detail = L"COM / TSF 架构视图或 IMM32 兼容入口注册失败";
        return false;
    }
    if (!ServiceManager::installAutoStart(installDir)) {
        if (detail) *detail = L"创建开机启动任务失败";
        return false;
    }
    if (detail) *detail = L"输入法 COM / TSF 架构视图注册和开机任务已更新";
    AppendLog(L"Registration files completed");
    return true;
}

// System-service recovery path: refresh machine-wide TSF/COM state and the
// IMM32 image without touching the signed-in user's HKCU input profile.
inline bool RegisterInstallationFilesMachineOnly(
        const std::wstring& installDirectory,
        std::wstring* detail = nullptr) {
    const std::wstring installDir = NormalizeDirectory(installDirectory);
    const auto components =
        pinyin_platform::RequiredInputComponentNames(pinyin_platform::CurrentPlatform());
    for (const std::wstring& name : components) {
        if (!FileExists(pinyin_paths::JoinPath(installDir, name))) {
            if (detail) *detail = L"找不到 " + name;
            return false;
        }
    }
    if (!EnsureRuntimeDefaults(detail)) return false;

    const TsfRegistrationResult registration =
        RegisterTsfInstallationMachineOnly(installDir);
    if (TsfRegistrationFailed(registration)) {
        AppendLog(L"Machine TSF registration refresh failed: " +
                  TsfRegistrationSummary(registration));
        if (detail) *detail = L"系统级 COM / TSF 注册刷新失败";
        return false;
    }
    if (FAILED(registration.legacy) || registration.legacy == S_FALSE) {
        AppendLog(L"WARN: IMM32 image refresh incomplete: " +
                  std::to_wstring(static_cast<unsigned long>(registration.legacy)));
    }
    if (!ServiceManager::installAutoStart(installDir)) {
        if (detail) *detail = L"创建开机启动任务失败";
        return false;
    }
    if (detail) *detail = L"系统级 COM / TSF 注册和开机任务已刷新";
    AppendLog(L"Machine registration files completed");
    return true;
}

inline bool RegisterInstallation(const std::wstring& installDirectory,
                                 std::wstring* detail = nullptr) {
    const std::wstring installDir = NormalizeDirectory(installDirectory);
    if (!RegisterInstallationFilesOnly(installDir, detail)) {
        return false;
    }
    if (!ServiceManager::ensureServiceRunning(installDir)) {
        if (detail) *detail = L"后台词库服务启动或就绪失败";
        return false;
    }
    if (detail) *detail = L"输入法注册及后台服务启动完成";
    AppendLog(L"Registration completed");
    return true;
}

inline bool UnregisterInstallation(const std::wstring& installDirectory, std::wstring* detail = nullptr) {
    bool ok = true;
    if (ServiceManager::isServiceRunning() && !ServiceManager::stopService(8000)) ok = false;
    ServiceManager::uninstallAutoStart();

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

inline bool StopDictionaryService(std::wstring* detail = nullptr) {
    const bool stopped = !ServiceManager::isServiceRunning() || ServiceManager::stopService(8000);
    if (detail) *detail = stopped ? L"后台词库服务已停止" : L"后台词库服务停止失败";
    return stopped;
}

inline int RunMaintenanceCommand(int argc, wchar_t** argv) {
    const std::wstring moduleDir = NormalizeDirectory(pinyin_paths::ModuleDirectoryW());
    std::wstring installDir = moduleDir;
    std::wstring dictDir = pinyin_paths::GetPinyinDictDirectoryW();
    std::wstring versionId =
        pinyin_paths::GetPinyinVersionIdFromModuleDirectory(moduleDir);
    std::wstring command;
    for (int i = 0; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--install-dir" && i + 1 < argc) {
            installDir = NormalizeDirectory(argv[++i]);
        } else if (arg == L"--dict-dir" && i + 1 < argc) {
            dictDir = NormalizeDirectory(argv[++i]);
        } else if (arg == L"--version-id" && i + 1 < argc) {
            versionId = argv[++i];
        } else if (arg.rfind(L"--maintenance-", 0) == 0) {
            command = arg;
        }
    }
    if (command.empty()) return -1;
    if (versionId.empty()) versionId = VersionString();

    std::wstring detail;
    bool ok = false;
    if (command == L"--maintenance-compile-dict") {
        ok = CompileDictionaryTo(installDir, dictDir, versionId, &detail);
    }
    else if (command == L"--maintenance-register") ok = RegisterInstallation(installDir, &detail);
    else if (command == L"--maintenance-register-files") ok = RegisterInstallationFilesOnly(installDir, &detail);
    else if (command == L"--maintenance-register-files-machine") ok = RegisterInstallationFilesMachineOnly(installDir, &detail);
    else if (command == L"--maintenance-unregister") ok = UnregisterInstallation(installDir, &detail);
    else if (command == L"--maintenance-stop-service") ok = StopDictionaryService(&detail);
    else return -1;

    AppendLog(command + L": " + detail);
    return ok ? 0 : 1;
}

} // namespace maintenance
