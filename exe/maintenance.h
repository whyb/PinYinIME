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

inline bool DictionaryVersionMatches() {
    if (!FileExists(pinyin_paths::GetPinyinDictPathW()) ||
        !FileExists(pinyin_paths::GetPinyinHotwordsPathW())) return false;
    std::string stamp = ReadText(pinyin_paths::GetPinyinDictVersionPathW(), 256);
    stamp.erase(std::remove_if(stamp.begin(), stamp.end(),
        [](unsigned char c) { return c == '\r' || c == '\n' || c == ' ' || c == '\t'; }), stamp.end());
    return stamp == pinyin_paths::Utf8FromWide(
        PinyinDictionaryVersionStamp(VersionString()));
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

inline bool CompileDictionary(const std::wstring& installDirectory,
                              std::wstring* detail = nullptr) {
    const std::wstring installDir = NormalizeDirectory(installDirectory);
    const std::wstring compiler = pinyin_paths::JoinPath(installDir, L"dict_compiler.exe");
    const std::wstring cnDicts = pinyin_paths::JoinPath(installDir, L"cn_dicts");
    const std::wstring enDicts = pinyin_paths::JoinPath(installDir, L"en_dicts");
    const std::wstring dict = pinyin_paths::GetPinyinDictPathW();
    const std::wstring hotwords = pinyin_paths::GetPinyinHotwordsPathW();

    if (!pinyin_paths::EnsurePinyinDataDirectoriesW()) {
        if (detail) *detail = L"无法创建 ProgramData\\PinyinIME";
        return false;
    }
    if (!FileExists(compiler) || !DirectoryExists(cnDicts) || !DirectoryExists(enDicts)) {
        if (detail) *detail = L"安装目录缺少 dict_compiler.exe、cn_dicts 或 en_dicts";
        return false;
    }

    // Serialize compilers across installer/manual registration invocation.
    const std::wstring lockPath = dict + L".lock";
    HANDLE compileLock = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (compileLock == INVALID_HANDLE_VALUE) {
        if (detail) *detail = L"另一个词库编译任务正在运行";
        return false;
    }

    const std::wstring tempSuffix = L"_new_" + std::to_wstring(GetCurrentProcessId());
    const std::wstring tempDict = dict + tempSuffix + L".tmp";
    const std::wstring tempHotwords = dict + tempSuffix + L"_hotwords.bin";

    DeleteFileW(tempDict.c_str());
    DeleteFileW(tempHotwords.c_str());

    const std::wstring command = L"\"" + compiler + L"\" \"" + cnDicts +
        L"\" \"" + tempDict + L"\" --max-chars " +
        std::to_wstring(kPinyinDictionaryMaxChars) + L" --hotwords " +
        std::to_wstring(kPinyinDictionaryHotwords);
    AppendLog(L"Compiling dictionary: " + command);
    ProcessResult process = RunProcessCapture(command, installDir, 10 * 60 * 1000);
    if (!process.started) {
        CloseHandle(compileLock);
        if (detail) *detail = L"无法启动 dict_compiler.exe";
        return false;
    }
    if (process.timedOut) {
        DeleteFileW(tempDict.c_str());
        DeleteFileW(tempHotwords.c_str());
        CloseHandle(compileLock);
        if (detail) *detail = L"词库编译超时";
        return false;
    }
    if (process.exitCode != 0 || !FileExists(tempDict) || !FileExists(tempHotwords)) {
        DeleteFileW(tempDict.c_str());
        DeleteFileW(tempHotwords.c_str());
        CloseHandle(compileLock);
        if (detail) {
            *detail = L"词库编译失败";
            if (!process.output.empty()) {
                std::string tail = process.output.substr(process.output.size() > 1000
                    ? process.output.size() - 1000 : 0);
                *detail += L"\r\n" + utf8ToWide(tail);
            }
        }
        return false;
    }
    if (!MoveFileExW(tempHotwords.c_str(), hotwords.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ||
        !MoveFileExW(tempDict.c_str(), dict.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tempDict.c_str());
        DeleteFileW(tempHotwords.c_str());
        CloseHandle(compileLock);
        if (detail) *detail = L"无法发布新词库，旧词库已保留";
        return false;
    }
    const std::wstring mixedOut = pinyin_paths::GetPinyinDataDirectoryW();
    const std::wstring mixedCommand = L"\"" + compiler + L"\" \"" + enDicts + L"\" \"" +
        pinyin_paths::JoinPath(mixedOut, L"en_dict.bin") + L"\" --schema en --outdir \"" + mixedOut + L"\"";
    ProcessResult mixed = RunProcessCapture(mixedCommand, installDir, 10 * 60 * 1000);
    if (mixed.exitCode != 0) {
        CloseHandle(compileLock);
        if (detail) *detail = L"中英文混合词库编译失败";
        return false;
    }
    const std::wstring allMixedCommand = L"\"" + compiler + L"\" \"" + enDicts + L"\" \"" +
        pinyin_paths::JoinPath(mixedOut, L"cn_en.bin") + L"\" --schema mixed-csv --outdir \"" + mixedOut + L"\"";
    ProcessResult mixedAll = RunProcessCapture(allMixedCommand, installDir, 10 * 60 * 1000);
    if (mixedAll.exitCode != 0) {
        CloseHandle(compileLock);
        if (detail) *detail = L"中英文混合词库编译失败";
        return false;
    }
    const std::wstring fullMixedCommand = L"\"" + compiler + L"\" \"" + enDicts + L"\" \"" +
        pinyin_paths::JoinPath(mixedOut, L"cn_en.bin") + L"\" --schema mixed --outdir \"" + mixedOut + L"\"";
    ProcessResult fullMixed = RunProcessCapture(fullMixedCommand, installDir, 10 * 60 * 1000);
    if (fullMixed.exitCode != 0) {
        CloseHandle(compileLock);
        if (detail) *detail = L"中英文混合词库编译失败";
        return false;
    }
    CloseHandle(compileLock);
    if (!WriteTextAtomic(pinyin_paths::GetPinyinDictVersionPathW(),
                         pinyin_paths::Utf8FromWide(
                             PinyinDictionaryVersionStamp(VersionString())))) {
        if (detail) *detail = L"词库生成成功，但无法写入版本标记";
        return false;
    }
    if (detail) *detail = L"词库编译完成";
    AppendLog(L"Dictionary compile succeeded");
    return true;
}

inline bool RegisterInstallation(const std::wstring& installDirectory,
                                 std::wstring* detail = nullptr) {
    const std::wstring installDir = NormalizeDirectory(installDirectory);
    const std::wstring dll = pinyin_paths::JoinPath(installDir, L"PinyinIMETSF.dll");
    if (!FileExists(dll)) {
        if (detail) *detail = L"找不到 PinyinIMETSF.dll";
        return false;
    }
    if (!EnsureRuntimeDefaults(detail)) return false;

    HRESULT hr = RegisterComServer(dll.c_str());
    if (FAILED(hr)) {
        if (detail) *detail = L"COM 组件注册失败";
        AppendLog(L"RegisterComServer failed: " + std::to_wstring((unsigned long)hr));
        return false;
    }
    hr = RegisterTSFProfile(dll.c_str());
    if (FAILED(hr)) {
        if (detail) *detail = L"TSF Profile 注册失败";
        AppendLog(L"RegisterTSFProfile failed: " + std::to_wstring((unsigned long)hr));
        return false;
    }
    if (!ServiceManager::installAutoStart(installDir)) {
        if (detail) *detail = L"创建开机启动任务失败";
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
    if (FAILED(UnregisterTSFProfile())) ok = false;

    const std::wstring dll = pinyin_paths::JoinPath(
        NormalizeDirectory(installDirectory), L"PinyinIMETSF.dll");
    if (FileExists(dll)) {
        HRESULT hr = UnregisterComServer(dll.c_str());
        if (FAILED(hr)) {
            ok = false;
            AppendLog(L"UnregisterComServer failed: " + std::to_wstring((unsigned long)hr));
        }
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
    std::wstring installDir = NormalizeDirectory(pinyin_paths::ModuleDirectoryW());
    std::wstring command;
    for (int i = 0; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--install-dir" && i + 1 < argc) {
            installDir = NormalizeDirectory(argv[++i]);
        } else if (arg.rfind(L"--maintenance-", 0) == 0) {
            command = arg;
        }
    }
    if (command.empty()) return -1;

    std::wstring detail;
    bool ok = false;
    if (command == L"--maintenance-compile-dict") ok = CompileDictionary(installDir, &detail);
    else if (command == L"--maintenance-register") ok = RegisterInstallation(installDir, &detail);
    else if (command == L"--maintenance-unregister") ok = UnregisterInstallation(installDir, &detail);
    else if (command == L"--maintenance-stop-service") ok = StopDictionaryService(&detail);
    else return -1;

    AppendLog(command + L": " + detail);
    return ok ? 0 : 1;
}

} // namespace maintenance
