// test/test_dictionary_compile_policy.cpp — Compiler must retain real multi-char phrases
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "../shared/dict_binary.h"
#include "../shared/dictionary_build.h"

namespace {

bool Fail(const char* message) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    return false;
}

bool WriteUtf8(const std::wstring& path, const std::string& text) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()),
                              &written, nullptr);
    CloseHandle(file);
    return ok && written == text.size();
}

std::wstring ExecutableDirectory() {
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring result(path, length);
    const size_t slash = result.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    result.resize(slash + 1);
    return result;
}

bool RunCompiler(const std::wstring& compiler,
                 const std::wstring& inputDir,
                 const std::wstring& outputFile) {
    std::wstring command = L"\"" + compiler + L"\" \"" + inputDir + L"\" \"" +
        outputFile + L"\"";
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');
    if (!CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    const DWORD wait = WaitForSingleObject(pi.hProcess, 60000);
    DWORD exitCode = 1;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    return wait == WAIT_OBJECT_0 && exitCode == 0;
}

bool HasExactWord(const BinaryDictReader& reader,
                  const char* key,
                  const char* expected) {
    uint32_t count = 0;
    const DictFileEntry* entries = reader.find(key, count);
    if (!entries) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const char* word = reader.getWord(entries[i].word_offset);
        if (word && std::string(word) == expected) return true;
    }
    return false;
}

}  // namespace

int main() {
    if (kPinyinDictionaryMaxChars < 4) {
        return Fail("dictionary policy must retain four-character phrases") ? 0 : 1;
    }

    wchar_t tempRoot[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tempRoot) == 0) return 1;
    const std::wstring root = std::wstring(tempRoot) +
        L"pinyinime_dict_policy_" + std::to_wstring(GetCurrentProcessId());
    if (!CreateDirectoryW(root.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) return 1;
    const std::wstring inputDir = root + L"\\cn_dicts";
    if (!CreateDirectoryW(inputDir.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) return 1;

    const std::string baseYaml =
        "---\n"
        "name: base\n"
        "version: test\n"
        "sort: by_weight\n"
        "...\n"
        "\u55a7\u5bbe\u593a\u4e3b\txuan bin duo zhu\t7480\n";
    if (!WriteUtf8(inputDir + L"\\base.dict.yaml", baseYaml)) {
        return Fail("write temporary base.dict.yaml") ? 0 : 1;
    }

    // tencent.dict.yaml deliberately stores only word+weight and relies on the
    // character table for pinyin. 血 has two equally weighted readings in
    // rime-ice (xie and xue), so the compiler must generate both phrase keys.
    // The old single-reading path emitted only bixiejian and made the valid
    // bixuejian input return zero candidates.
    const std::string characterYaml =
        "---\n"
        "name: 8105\n"
        "version: test\n"
        "sort: by_weight\n"
        "...\n"
        "\u78a7\tbi\t1000\n"
        "\u8840\txie\t1000\n"
        "\u8840\txue\t1000\n"
        "\u5251\tjian\t1000\n";
    if (!WriteUtf8(inputDir + L"\\8105.dict.yaml", characterYaml)) {
        return Fail("write temporary 8105.dict.yaml") ? 0 : 1;
    }

    const std::string tencentYaml =
        "---\n"
        "name: tencent\n"
        "version: test\n"
        "sort: by_weight\n"
        "...\n"
        "\u78a7\u8840\u5251\t100\n";
    if (!WriteUtf8(inputDir + L"\\tencent.dict.yaml", tencentYaml)) {
        return Fail("write temporary tencent.dict.yaml") ? 0 : 1;
    }

    const std::wstring compiler = ExecutableDirectory() + L"dict_compiler.exe";
    const std::wstring output = root + L"\\dict.bin";
    if (!RunCompiler(compiler, inputDir, output)) {
        return Fail("dict_compiler failed") ? 0 : 1;
    }

    HANDLE file = CreateFileW(output.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return Fail("open compiled dict.bin") ? 0 : 1;
    }
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    void* view = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) : nullptr;
    if (mapping) CloseHandle(mapping);
    if (!view) return Fail("map compiled dict.bin") ? 0 : 1;

    BinaryDictReader reader;
    const bool attached = reader.attach(view);
    const bool foundPhrase = attached && HasExactWord(
        reader, "xuanbinduozhu", "\u55a7\u5bbe\u593a\u4e3b");
    const bool foundBixuejian = attached && HasExactWord(
        reader, "bixuejian", "\u78a7\u8840\u5251");
    const bool foundBixiejian = attached && HasExactWord(
        reader, "bixiejian", "\u78a7\u8840\u5251");
    UnmapViewOfFile(view);

    DeleteFileW(output.c_str());
    DeleteFileW((inputDir + L"\\base.dict.yaml").c_str());
    DeleteFileW((inputDir + L"\\8105.dict.yaml").c_str());
    DeleteFileW((inputDir + L"\\tencent.dict.yaml").c_str());
    RemoveDirectoryW(inputDir.c_str());
    RemoveDirectoryW(root.c_str());

    if (!attached) return Fail("attach compiled dict.bin") ? 0 : 1;
    if (!foundPhrase) return Fail("compiler dropped four-character phrase") ? 0 : 1;
    if (!foundBixuejian) {
        return Fail("compiler dropped the xue reading of polyphonic tencent word") ? 0 : 1;
    }
    if (!foundBixiejian) {
        return Fail("compiler dropped the xie reading of polyphonic tencent word") ? 0 : 1;
    }
    std::printf("Dictionary compile policy test passed\n");
    return 0;
}
