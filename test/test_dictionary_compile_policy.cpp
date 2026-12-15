// test/test_dictionary_compile_policy.cpp — Compiler must retain real multi-char phrases
#include <windows.h>

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "../shared/dict_binary.h"
#include "../shared/dictionary_build.h"
#include "../shared/dictionary_manifest.h"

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

DWORD RunCompilerProcess(const std::wstring& compiler,
                          const std::wstring& inputDir,
                          const std::wstring& outputFile,
                          const std::wstring& extraArgs = {}) {
    std::wstring command = L"\"" + compiler + L"\" \"" + inputDir +
        L"\" \"" + outputFile + L"\"";
    if (!extraArgs.empty()) command += L" " + extraArgs;
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');
    if (!CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return 1;
    }
    CloseHandle(pi.hThread);
    const DWORD wait = WaitForSingleObject(pi.hProcess, 60000);
    DWORD exitCode = 1;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    return wait == WAIT_OBJECT_0 ? exitCode : 124;
}

bool RunCompiler(const std::wstring& compiler,
                 const std::wstring& inputDir,
                 const std::wstring& outputFile) {
    return RunCompilerProcess(compiler, inputDir, outputFile) == 0;
}

void DeleteDirectoryFiles(const std::wstring& directory) {
    WIN32_FIND_DATAW data = {};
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
                DeleteDirectoryFiles(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(directory.c_str());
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
        "\u55a7\u5bbe\u593a\u4e3b\txuan bin duo zhu\t7480\n"
        "\u6c5f\u6cfd\u6c11\tjiang ze min\t19260817\n"
        "\u6c5f\u6cfd\u6c11\u4f20\tjiang ze min zhuan\t67\n"
        "\u6c5f\u6cfd\u6c11\u4f20\u7565\tjiang ze min zhuan lve\t67\n"
        "\u6c5f\u6cfd\u6c11\u540c\u5fd7\tjiang ze min tong zhi\t19260817\n"
        "\u4e2d\u56fd\u94f6\u884c\tzhong guo yin hang\t1000\n"
        "\u4e2d\u56fd\u94f6\u884c\u884c\tzhong guo yin xing xing\t67\n"
        "\u7532\u4e59\u4e19\u4e01\tjia yi bing ding\t67\n";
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
    const std::string extraCharYaml =
        "---\nname: 41448\nversion: test\nsort: by_weight\n...\n"
        "\u4e00\tyi\t1000\n";
    const std::string extraWordYaml =
        "---\nname: extra\nversion: test\nsort: by_weight\n...\n"
        "\u989d\u5916\tewai\t1000\n";
    if (!WriteUtf8(inputDir + L"\\41448.dict.yaml", extraCharYaml) ||
        !WriteUtf8(inputDir + L"\\ext.dict.yaml", extraWordYaml) ||
        !WriteUtf8(inputDir + L"\\others.dict.yaml", extraWordYaml)) {
        return Fail("write temporary auxiliary dictionary sources") ? 0 : 1;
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
    const bool foundJiangBase = attached && HasExactWord(
        reader, "jiangzemin", "\u6c5f\u6cfd\u6c11");
    const bool foundJiangExtension = attached && HasExactWord(
        reader, "jiangzeminzhuan", "\u6c5f\u6cfd\u6c11\u4f20");
    const bool foundChainedExtension = attached && HasExactWord(
        reader, "jiangzeminzhuanlve", "\u6c5f\u6cfd\u6c11\u4f20\u7565");
    const bool droppedWrongReadingExtension = attached && !HasExactWord(
        reader, "zhongguoyinxingxing", "\u4e2d\u56fd\u94f6\u884c\u884c");
    const bool droppedUnrelatedLowExplicit = attached && !HasExactWord(
        reader, "jiayibingding", "\u7532\u4e59\u4e19\u4e01");
    const auto jiangzeminz = attached
        ? reader.query("jiangzeminz", 16)
        : std::vector<std::pair<std::string, int>>{};
    const bool exposedJiangExtension =
        !jiangzeminz.empty() &&
        jiangzeminz.front().first == "\u6c5f\u6cfd\u6c11\u4f20";
    UnmapViewOfFile(view);

    bool compilerFailureOk = false;
    const std::wstring lockedOutput = root + L"\\locked.bin";
    HANDLE locked = CreateFileW(lockedOutput.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (locked != INVALID_HANDLE_VALUE) {
        const DWORD code = RunCompilerProcess(compiler, inputDir, lockedOutput,
                                               L"--max-chars 16");
        CloseHandle(locked);
        compilerFailureOk = code != 0;
    }
    DeleteFileW(lockedOutput.c_str());

    bool hotwordFailureOk = false;
    const std::wstring hotOutput = root + L"\\hotwords_case.bin";
    const std::wstring hotPath = root + L"\\hotwords_case_hotwords.bin";
    HANDLE hotLocked = CreateFileW(hotPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hotLocked != INVALID_HANDLE_VALUE) {
        const DWORD code = RunCompilerProcess(compiler, inputDir, hotOutput,
                                               L"--max-chars 16 --hotwords 150000");
        hotwordFailureOk = code != 0 &&
                           GetFileAttributesW(hotOutput.c_str()) == INVALID_FILE_ATTRIBUTES;
        CloseHandle(hotLocked);
    }
    DeleteFileW(hotOutput.c_str());
    DeleteFileW(hotPath.c_str());

    bool manifestOk = false;
    const std::wstring stageDir = root + L"\\stage";
    const std::wstring finalDir = root + L"\\final";
    CreateDirectoryW(stageDir.c_str(), nullptr);
    CreateDirectoryW(finalDir.c_str(), nullptr);
    const std::wstring stageDict = stageDir + L"\\dict.bin";
    if (RunCompilerProcess(compiler, inputDir, stageDict,
                           L"--max-chars 16 --hotwords 150000") == 0) {
        const wchar_t* copies[] = {
            L"en_dict.bin", L"cn_en.bin", L"cn_en_double_pinyin.bin",
            L"cn_en_flypy.bin", L"cn_en_mspy.bin", L"cn_en_sogou.bin",
            L"cn_en_abc.bin", L"cn_en_jiajia.bin", L"cn_en_ziguang.bin"
        };
        bool copied = true;
        for (const wchar_t* name : copies) {
            if (!CopyFileW(stageDict.c_str(),
                           pinyin_paths::JoinPath(stageDir, name).c_str(), FALSE)) {
                copied = false;
                break;
            }
        }
        std::wstring manifestError;
        if (copied) {
            manifestOk = pinyin_dict::PublishDictionaryStaging(
                stageDir, finalDir, L"test|manifest", &manifestError);
        }
        std::wstring generation;
        if (manifestOk) {
            manifestOk = pinyin_dict::VerifyDictionarySetWithGeneration(
                finalDir, L"test|manifest", &generation, &manifestError);
        }
        if (manifestOk) {
            const std::wstring emptyStage = root + L"\\empty-stage";
            CreateDirectoryW(emptyStage.c_str(), nullptr);
            std::wstring rejectedError;
            const bool rejected = !pinyin_dict::PublishDictionaryStaging(
                emptyStage, finalDir, L"test|manifest", &rejectedError);
            manifestOk = rejected &&
                pinyin_dict::VerifyDictionarySet(finalDir, L"test|manifest", &manifestError);
            DeleteDirectoryFiles(emptyStage);
        }
        if (manifestOk) {
            const std::wstring corruptPath =
                pinyin_dict::GenerationPath(finalDir, generation) + L"\\cn_en.bin";
            HANDLE corrupt = CreateFileW(corruptPath.c_str(), GENERIC_WRITE, 0,
                nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (corrupt != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                const char bad[] = "corrupt";
                WriteFile(corrupt, bad, sizeof(bad) - 1, &written, nullptr);
                CloseHandle(corrupt);
            }
            std::wstring verifyError;
            manifestOk = !pinyin_dict::VerifyDictionarySet(
                finalDir, L"test|manifest", &verifyError);
        }
    }
    DeleteDirectoryFiles(stageDir);
    DeleteDirectoryFiles(finalDir);

    DeleteFileW(output.c_str());
    DeleteFileW((inputDir + L"\\base.dict.yaml").c_str());
    DeleteFileW((inputDir + L"\\8105.dict.yaml").c_str());
    DeleteFileW((inputDir + L"\\tencent.dict.yaml").c_str());
    DeleteFileW((inputDir + L"\\41448.dict.yaml").c_str());
    DeleteFileW((inputDir + L"\\ext.dict.yaml").c_str());
    DeleteFileW((inputDir + L"\\others.dict.yaml").c_str());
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
    if (!foundJiangBase || !foundJiangExtension || !foundChainedExtension ||
        !exposedJiangExtension) {
        return Fail("compiler dropped an explicit incremental phrase extension") ? 0 : 1;
    }
    if (!droppedWrongReadingExtension) {
        return Fail("compiler retained a prefix word extension with a mismatched reading") ? 0 : 1;
    }
    if (!droppedUnrelatedLowExplicit) {
        return Fail("compiler retained an unrelated low-frequency explicit phrase") ? 0 : 1;
    }
    if (!compilerFailureOk) {
        return Fail("compiler returned success when output could not be opened") ? 0 : 1;
    }
    if (!hotwordFailureOk) {
        return Fail("compiler returned success when hotword output could not be opened") ? 0 : 1;
    }
    if (!manifestOk) {
        return Fail("dictionary manifest publication/verification failed") ? 0 : 1;
    }
    std::printf("Dictionary compile policy test passed\n");
    return 0;
}
