// test/test_professional_dictionaries.cpp — WhybPinyinDict compiler/store test
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "../shared/ipc_protocol.h"
#include "../shared/professional_dictionary_store.h"
#include "../shared/runtime_paths.h"

namespace {

std::wstring ExecutableDirectory() {
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring value(path, length);
    const size_t slash = value.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : value.substr(0, slash + 1);
}

std::wstring ParentDirectory(std::wstring value) {
    while (!value.empty() && (value.back() == L'\\' || value.back() == L'/')) {
        value.pop_back();
    }
    const size_t slash = value.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : value.substr(0, slash + 1);
}

bool RunCompiler(const std::wstring& compiler,
                 const std::wstring& inputDir,
                 const std::wstring& outputDir) {
    const std::wstring command = L"\"" + compiler + L"\" \"" + inputDir +
        L"\" \"" + outputDir + L"\" --schema professional";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');
    if (!CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    const DWORD wait = WaitForSingleObject(pi.hProcess, 120000);
    DWORD exitCode = 1;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    return wait == WAIT_OBJECT_0 && exitCode == 0;
}

void DeleteTree(const std::wstring& directory) {
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(
        pinyin_paths::JoinPath(directory, L"*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = pinyin_paths::JoinPath(directory, data.cFileName);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteTree(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(directory.c_str());
}

bool ContainsWord(const std::vector<std::pair<std::string, int>>& values,
                  const char* word) {
    return std::any_of(values.begin(), values.end(),
        [word](const auto& item) { return item.first == word; });
}

} // namespace

int main() {
    const std::wstring executableDir = ExecutableDirectory();
    const std::wstring buildReleaseDir = ParentDirectory(ParentDirectory(executableDir));
    const std::wstring compiler = pinyin_paths::JoinPath(
        buildReleaseDir, L"dict_compiler.exe");
    const std::wstring tsvDir = pinyin_paths::JoinPath(
        buildReleaseDir, L"professional_dicts");
    if (GetFileAttributesW(compiler.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(tsvDir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::fprintf(stderr, "FAIL: build outputs missing: %ls / %ls\n",
                     compiler.c_str(), tsvDir.c_str());
        return 1;
    }

    const std::wstring root = pinyin_paths::JoinPath(
        pinyin_paths::GetEnvironmentPath(L"TEMP").empty()
            ? L"C:\\Windows\\Temp" : pinyin_paths::GetEnvironmentPath(L"TEMP"),
        L"pinyinime-professional-test-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(GetTickCount64()));
    const std::wstring generationDir = pinyin_paths::JoinPath(root, L"gen");
    if (!pinyin_paths::EnsureDirectoryW(generationDir)) {
        std::fprintf(stderr, "FAIL: cannot create test generation directory\n");
        return 1;
    }

    int failures = 0;
    if (!RunCompiler(compiler, tsvDir, pinyin_paths::JoinPath(generationDir, L"professional"))) {
        std::fprintf(stderr, "FAIL: professional compiler failed\n");
        ++failures;
    }

    ProfessionalDictionarySet dictionaries;
    const std::size_t loaded = dictionaries.loadDirectory(generationDir);
    if (loaded != kProfessionalDictionaryCount) {
        std::fprintf(stderr, "FAIL: expected 49 loaded dictionaries, got %zu\n", loaded);
        ++failures;
    }

    const std::uint64_t defaults = kDefaultProfessionalDictionaryMask;
    if (!IsProfessionalDictionaryEnabled(defaults, 1) ||
        !IsProfessionalDictionaryEnabled(defaults, 2) ||
        IsProfessionalDictionaryEnabled(defaults, 0)) {
        std::fprintf(stderr, "FAIL: default professional mask bits are wrong\n");
        ++failures;
    }

    const auto game = dictionaries.queryExact("abufanfanle", defaults, 64);
    const auto gameWrongMask = dictionaries.queryExact("abufanfanle", 1ull << 0, 64);
    if (!ContainsWord(game, "阿布翻翻乐") || !gameWrongMask.empty()) {
        std::fprintf(stderr, "FAIL: Game dictionary mask filtering\n");
        ++failures;
    }

    const auto strategyCanonical = dictionaries.queryExact("celve", defaults, 64);
    const auto strategySource = dictionaries.queryExact("celue", defaults, 64);
    const auto strategyGameOnly = dictionaries.queryExact("celve", 1ull << 1, 64);
    const auto strategyComputer = dictionaries.queryExact("celve", 1ull << 2, 64);
    if (!ContainsWord(strategyCanonical, "策略") ||
        !ContainsWord(strategySource, "策略") ||
        !strategyGameOnly.empty() ||
        !ContainsWord(strategyComputer, "策略")) {
        std::fprintf(stderr, "FAIL: ComputerScience lve/lue aliases or mask filtering\n");
        ++failures;
    }

    const auto prefix = dictionaries.queryLookup("cel", defaults, 16, 64);
    if (!ContainsWord(prefix.prefix, "策略")) {
        std::fprintf(stderr, "FAIL: professional prefix query\n");
        ++failures;
    }

    const auto allEnabled = dictionaries.queryLookup(
        "a", kProfessionalDictionaryAllMask, 16, 64);
    if (allEnabled.exact.empty() && allEnabled.prefix.empty()) {
        std::fprintf(stderr, "FAIL: all-49 professional query returned nothing\n");
        ++failures;
    }

    IpcHeader ipc{};
    const std::uint64_t ipcMask = (1ull << 1) | (1ull << 48) | (1ull << 31);
    ipcSetRequestProfessionalMask(&ipc, ipcMask);
    if (ipcRequestProfessionalMask(ipc) != ipcMask) {
        std::fprintf(stderr, "FAIL: IPC professional mask round-trip\n");
        ++failures;
    }

    dictionaries.reset();
    DeleteTree(root);
    if (failures != 0) return 1;
    std::printf("All professional dictionary tests passed (%zu dictionaries)\n", loaded);
    return 0;
}