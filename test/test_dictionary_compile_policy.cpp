// test/test_dictionary_compile_policy.cpp — Compiler must retain real multi-char phrases
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "../shared/dict_binary.h"
#include "../shared/dictionary_build.h"
#include "../shared/dictionary_manifest.h"
#include "../shared/mixed_index.h"
#include "../service/service_startup.h"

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

bool CopyDirectoryTree(const std::wstring& source, const std::wstring& target) {
    if (!CreateDirectoryW(target.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) {
        return false;
    }
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(
        pinyin_paths::JoinPath(source, L"*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    do {
        if (wcscmp(data.cFileName, L".") == 0 ||
            wcscmp(data.cFileName, L"..") == 0) {
            continue;
        }
        const std::wstring childSource = pinyin_paths::JoinPath(source, data.cFileName);
        const std::wstring childTarget = pinyin_paths::JoinPath(target, data.cFileName);
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!CopyDirectoryTree(childSource, childTarget)) {
                ok = false;
                break;
            }
        } else if (!CopyFileW(childSource.c_str(), childTarget.c_str(), FALSE)) {
            ok = false;
            break;
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return ok;
}

bool ModifyFileBytes(const std::wstring& path, uint64_t offset,
                     const void* bytes, size_t length) {
    if (!bytes || length == 0) return false;
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER position = {};
    position.QuadPart = static_cast<LONGLONG>(offset);
    DWORD written = 0;
    const bool ok = SetFilePointerEx(file, position, nullptr, FILE_BEGIN) &&
                    WriteFile(file, bytes, static_cast<DWORD>(length), &written, nullptr) &&
                    written == length;
    CloseHandle(file);
    return ok;
}

bool RewriteManifest(const std::wstring& directory,
                     const std::wstring& generation,
                     std::wstring* error) {
    std::string manifest;
    const std::wstring generationDir = pinyin_dict::GenerationPath(
        directory, generation);
    if (!pinyin_dict::BuildManifestText(generationDir, L"test|manifest",
                                        generation, &manifest, error)) {
        return false;
    }
    return WriteUtf8(pinyin_dict::ManifestPath(directory), manifest);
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
    LARGE_INTEGER dictFileSize = {};
    if (!GetFileSizeEx(file, &dictFileSize) || dictFileSize.QuadPart <= 0) {
        CloseHandle(file);
        return Fail("query compiled dict.bin size") ? 0 : 1;
    }
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    void* view = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) : nullptr;
    if (mapping) CloseHandle(mapping);
    if (!view) return Fail("map compiled dict.bin") ? 0 : 1;

    const std::wstring mixedOutput = root + L"\\dict_mixed.bin";
    HANDLE mixedFile = CreateFileW(mixedOutput.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    LARGE_INTEGER mixedFileSize = {};
    HANDLE mixedMapping = nullptr;
    void* mixedView = nullptr;
    if (mixedFile != INVALID_HANDLE_VALUE &&
        GetFileSizeEx(mixedFile, &mixedFileSize) && mixedFileSize.QuadPart > 0) {
        mixedMapping = CreateFileMappingW(mixedFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (mixedMapping) mixedView = MapViewOfFile(mixedMapping, FILE_MAP_READ, 0, 0, 0);
    }
    if (mixedFile != INVALID_HANDLE_VALUE) CloseHandle(mixedFile);
    if (mixedMapping) CloseHandle(mixedMapping);
    pinyin_mixed::MixedIndexReader mixedReader;
    std::string mixedError;
    const bool mixedIndexOk = mixedView &&
        mixedReader.attach(mixedView, static_cast<size_t>(mixedFileSize.QuadPart),
                           view, static_cast<size_t>(dictFileSize.QuadPart),
                           &mixedError) &&
        mixedReader.header().term_count > 0;
    if (mixedView) UnmapViewOfFile(mixedView);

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

    bool sidecarFailureOk = false;
    const std::wstring sidecarOutput = root + L"\\sidecar_case.bin";
    const std::wstring sidecarPath = root + L"\\sidecar_case_mixed.bin";
    HANDLE sidecarLocked = CreateFileW(sidecarPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (sidecarLocked != INVALID_HANDLE_VALUE) {
        const DWORD code = RunCompilerProcess(compiler, inputDir, sidecarOutput,
                                               L"--max-chars 16");
        sidecarFailureOk = code != 0 &&
                           GetFileAttributesW(sidecarOutput.c_str()) == INVALID_FILE_ATTRIBUTES;
        CloseHandle(sidecarLocked);
    }
    DeleteFileW(sidecarOutput.c_str());
    DeleteFileW(sidecarPath.c_str());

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
        const std::wstring professionalDir = pinyin_paths::JoinPath(
            stageDir, L"professional");
        if (copied && !pinyin_paths::EnsureDirectoryW(professionalDir)) {
            copied = false;
        }
        if (copied) {
            for (const ProfessionalDictionaryInfo& info : kProfessionalDictionaries) {
                if (!CopyFileW(stageDict.c_str(),
                        pinyin_paths::JoinPath(
                            professionalDir, info.compiledFileName).c_str(), FALSE)) {
                    copied = false;
                    break;
                }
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
            std::string manifestText;
            DWORD manifestReadError = ERROR_SUCCESS;
            manifestOk = pinyin_dict::ReadSmallFile(
                pinyin_dict::ManifestPath(finalDir), &manifestText,
                &manifestReadError) &&
                manifestText.find("file=dict_mixed.bin|") != std::string::npos &&
                manifestText.find("file=professional/Game.bin|") != std::string::npos &&
                manifestText.find("file=professional/Histology.bin|") != std::string::npos;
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
            std::wstring coreGeneration;
            bool mixedOk = false;
            std::wstring coreError;
            manifestOk = pinyin_dict::VerifyManifestCore(
                finalDir, L"test|manifest", &coreGeneration, &mixedOk, &coreError) &&
                coreGeneration == generation && mixedOk;
        }
        if (manifestOk) {
            const std::wstring mixedPath =
                pinyin_dict::GenerationPath(finalDir, generation) + L"\\dict_mixed.bin";
            const std::wstring savedMixed = root + L"\\saved_mixed.bin";
            if (!CopyFileW(mixedPath.c_str(), savedMixed.c_str(), FALSE)) {
                manifestOk = false;
            } else {
                DeleteFileW(mixedPath.c_str());
                std::wstring coreGeneration;
                bool mixedOk = true;
                std::wstring coreError;
                const bool coreValid = pinyin_dict::VerifyManifestCore(
                    finalDir, L"test|manifest", &coreGeneration, &mixedOk, &coreError);
                const bool strictRejected = !pinyin_dict::VerifyDictionarySet(
                    finalDir, L"test|manifest", &coreError);
                manifestOk = coreValid && coreGeneration == generation && !mixedOk && strictRejected &&
                    CopyFileW(savedMixed.c_str(), mixedPath.c_str(), FALSE);
                DeleteFileW(savedMixed.c_str());
            }
        }
        if (manifestOk) {
            bool m1Ok = true;
            const std::wstring caseDir = root + L"\\m1_case";
            auto resetCase = [&]() -> bool {
                DeleteDirectoryFiles(caseDir);
                return CopyDirectoryTree(finalDir, caseDir);
            };
            const std::wstring validDictPath = pinyin_dict::GenerationPath(
                finalDir, generation) + L"\\dict.bin";
            const auto normalPlan = pinyin_service::PlanDictionaryStartup(
                finalDir, L"test|manifest", false, L"");
            m1Ok = m1Ok && normalPlan.legacyReady && normalPlan.manifestValid &&
                   normalPlan.mixedIndexAllowed && normalPlan.generation == generation &&
                   normalPlan.dictPath == validDictPath;
            const auto customPlan = pinyin_service::PlanDictionaryStartup(
                finalDir, L"test|manifest", true, validDictPath);
            m1Ok = m1Ok && customPlan.legacyReady && !customPlan.mixedIndexAllowed;

            if (m1Ok && resetCase()) {
                DeleteFileW(pinyin_dict::ManifestPath(caseDir).c_str());
                const auto plan = pinyin_service::PlanDictionaryStartup(
                    caseDir, L"test|manifest", false, L"");
                m1Ok = !plan.legacyReady && !plan.mixedIndexAllowed &&
                       !plan.detail.empty();
            }
            if (m1Ok && resetCase()) {
                WriteUtf8(pinyin_dict::ManifestPath(caseDir), "broken\n");
                const auto plan = pinyin_service::PlanDictionaryStartup(
                    caseDir, L"test|manifest", false, L"");
                m1Ok = !plan.legacyReady && !plan.mixedIndexAllowed;
            }
            if (m1Ok && resetCase()) {
                DeleteFileW((pinyin_dict::GenerationPath(caseDir, generation) +
                             L"\\dict_mixed.bin").c_str());
                const auto plan = pinyin_service::PlanDictionaryStartup(
                    caseDir, L"test|manifest", false, L"");
                m1Ok = plan.legacyReady && !plan.mixedIndexAllowed;
            }
            if (m1Ok && resetCase()) {
                const std::wstring mixedPath =
                    pinyin_dict::GenerationPath(caseDir, generation) +
                    L"\\dict_mixed.bin";
                const unsigned char bad = 0xA5;
                m1Ok = ModifyFileBytes(mixedPath, 256, &bad, 1);
                const auto plan = pinyin_service::PlanDictionaryStartup(
                    caseDir, L"test|manifest", false, L"");
                m1Ok = m1Ok && plan.legacyReady && !plan.mixedIndexAllowed;
            }
            if (m1Ok && resetCase()) {
                std::string manifestText;
                DWORD readError = ERROR_SUCCESS;
                m1Ok = pinyin_dict::ReadSmallFile(
                    pinyin_dict::ManifestPath(caseDir), &manifestText, &readError);
                if (m1Ok) {
                    const std::string oldGeneration = "generation=" +
                        pinyin_paths::Utf8FromWide(generation);
                    const size_t position = manifestText.find(oldGeneration);
                    m1Ok = position != std::string::npos;
                    if (m1Ok) {
                        manifestText.replace(position, oldGeneration.size(),
                                             "generation=gen-missing");
                        m1Ok = WriteUtf8(pinyin_dict::ManifestPath(caseDir), manifestText);
                    }
                }
                const auto plan = pinyin_service::PlanDictionaryStartup(
                    caseDir, L"test|manifest", false, L"");
                m1Ok = m1Ok && !plan.legacyReady && !plan.mixedIndexAllowed;
            }
            if (m1Ok && resetCase()) {
                const std::wstring dictPath = pinyin_dict::GenerationPath(
                    caseDir, generation) + L"\\dict.bin";
                const unsigned char bad = 0x7F;
                m1Ok = ModifyFileBytes(dictPath, 4, &bad, 1);
                const auto plan = pinyin_service::PlanDictionaryStartup(
                    caseDir, L"test|manifest", false, L"");
                m1Ok = m1Ok && !plan.legacyReady && !plan.mixedIndexAllowed;
            }
            if (m1Ok && resetCase()) {
                // The sidecar remains structurally valid and self-consistent
                // with dict.bin, but the manifest records a different hash.
                // The planner must still disable mode 3.
                std::string manifestText;
                DWORD readError = ERROR_SUCCESS;
                m1Ok = pinyin_dict::ReadSmallFile(
                    pinyin_dict::ManifestPath(caseDir), &manifestText, &readError);
                if (m1Ok) {
                    const std::string prefix = "file=dict_mixed.bin|";
                    const size_t lineStart = manifestText.find(prefix);
                    const size_t lineEnd = lineStart == std::string::npos
                        ? std::string::npos
                        : manifestText.find('\n', lineStart);
                    const size_t hashSep = lineEnd == std::string::npos
                        ? std::string::npos
                        : manifestText.rfind('|', lineEnd);
                    m1Ok = lineStart != std::string::npos &&
                           lineEnd != std::string::npos &&
                           hashSep != std::string::npos &&
                           lineEnd - hashSep - 1 == 16;
                    if (m1Ok) {
                        manifestText.replace(hashSep + 1, 16, std::string(16, '0'));
                        m1Ok = WriteUtf8(pinyin_dict::ManifestPath(caseDir), manifestText);
                    }
                }
                const std::wstring mixedPath =
                    pinyin_dict::GenerationPath(caseDir, generation) + L"\\dict_mixed.bin";
                const std::wstring dictPath =
                    pinyin_dict::GenerationPath(caseDir, generation) + L"\\dict.bin";
                std::wstring reason;
                const auto plan = pinyin_service::PlanDictionaryStartup(
                    caseDir, L"test|manifest", false, L"");
                m1Ok = m1Ok && plan.legacyReady && !plan.mixedIndexAllowed &&
                       pinyin_dict::ValidateMixedIndexFile(mixedPath, dictPath, &reason);
            }
            if (m1Ok && resetCase()) {
                // Content is corrupt, but the manifest hash is recomputed so
                // the manifest gate alone would authorize it. The actual
                // sidecar reader must still reject the incompatible bytes.
                const std::wstring mixedPath =
                    pinyin_dict::GenerationPath(caseDir, generation) +
                    L"\\dict_mixed.bin";
                const unsigned char bad = 0xFF;
                std::wstring reason;
                m1Ok = ModifyFileBytes(mixedPath, 256, &bad, 1) &&
                       RewriteManifest(caseDir, generation, &reason);
                const auto plan = pinyin_service::PlanDictionaryStartup(
                    caseDir, L"test|manifest", false, L"");
                m1Ok = m1Ok && plan.legacyReady && plan.mixedIndexAllowed &&
                       !pinyin_dict::ValidateMixedIndexFile(
                           mixedPath,
                           pinyin_dict::GenerationPath(caseDir, generation) + L"\\dict.bin",
                           &reason);
            }
            if (m1Ok && resetCase()) {
                // Format version is unsupported, while manifest hash matches.
                const std::wstring mixedPath =
                    pinyin_dict::GenerationPath(caseDir, generation) +
                    L"\\dict_mixed.bin";
                const uint32_t unsupportedVersion = 0x7FFFFFFFu;
                std::wstring reason;
                m1Ok = ModifyFileBytes(mixedPath, 4, &unsupportedVersion,
                                       sizeof(unsupportedVersion)) &&
                       RewriteManifest(caseDir, generation, &reason);
                const auto plan = pinyin_service::PlanDictionaryStartup(
                    caseDir, L"test|manifest", false, L"");
                m1Ok = m1Ok && plan.legacyReady && plan.mixedIndexAllowed &&
                       !pinyin_dict::ValidateMixedIndexFile(
                           mixedPath,
                           pinyin_dict::GenerationPath(caseDir, generation) + L"\\dict.bin",
                           &reason);
            }
            if (m1Ok) {
                // Publish a second complete generation, then corrupt the new
                // generation. The older generation must remain untouched and
                // must not be silently substituted by the manifest planner.
                const std::wstring genA = pinyin_dict::GenerationPath(
                    finalDir, generation);
                const std::wstring stageB = root + L"\\stage-b";
                DeleteDirectoryFiles(stageB);
                std::wstring reason;
                const bool copiedB = CopyDirectoryTree(genA, stageB);
                const bool publishedB = copiedB && pinyin_dict::PublishDictionaryStaging(
                    stageB, finalDir, L"test|manifest", &reason);
                const std::wstring savedGenADict = root + L"\\saved-gen-a-dict.bin";
                const std::wstring genADict = genA + L"\\dict.bin";
                std::wstring genB;
                bool mixedB = false;
                const bool verifiedB = publishedB && pinyin_dict::VerifyManifestCore(
                    finalDir, L"test|manifest", &genB, &mixedB, &reason);
                const bool differentGeneration =
                    verifiedB && !genB.empty() && genB != generation;
                m1Ok = verifiedB && mixedB && differentGeneration &&
                       CopyFileW(genADict.c_str(), savedGenADict.c_str(), FALSE);
                if (verifiedB && !genB.empty()) generation = genB;
                if (m1Ok) {
                    const std::wstring genBDir = pinyin_dict::GenerationPath(
                        finalDir, genB);
                    const unsigned char bad = 0x7F;
                    m1Ok = ModifyFileBytes(genBDir + L"\\dict.bin", 4, &bad, 1);
                    const auto brokenPlan = pinyin_service::PlanDictionaryStartup(
                        finalDir, L"test|manifest", false, L"");
                    m1Ok = m1Ok && !brokenPlan.legacyReady &&
                           !brokenPlan.mixedIndexAllowed &&
                           GetFileAttributesW(genADict.c_str()) != INVALID_FILE_ATTRIBUTES;
                    // Both the old and new generations are now corrupt; the
                    // planner must not silently select either one.
                    const unsigned char oldBad = 0x7E;
                    if (m1Ok) {
                        m1Ok = ModifyFileBytes(genADict, 4, &oldBad, 1);
                        const auto bothPlan = pinyin_service::PlanDictionaryStartup(
                            finalDir, L"test|manifest", false, L"");
                        m1Ok = m1Ok && !bothPlan.legacyReady &&
                               !bothPlan.mixedIndexAllowed;
                    }
                    if (m1Ok) {
                        m1Ok = CopyFileW(savedGenADict.c_str(), genADict.c_str(), FALSE);
                    }
                    // Repair the new generation by restoring the byte-identical
                    // valid dictionary and verify startup can proceed again.
                    if (m1Ok) {
                        m1Ok = CopyFileW(genADict.c_str(),
                                         (genBDir + L"\\dict.bin").c_str(), FALSE) &&
                               pinyin_dict::VerifyManifestCore(
                                   finalDir, L"test|manifest", &genB, &mixedB, &reason) &&
                               pinyin_service::PlanDictionaryStartup(
                                   finalDir, L"test|manifest", false, L"").legacyReady;
                    }
                }
                DeleteFileW(savedGenADict.c_str());
            }
            DeleteDirectoryFiles(caseDir);
            manifestOk = m1Ok;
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
    DeleteFileW((root + L"\\dict_mixed.bin").c_str());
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
    if (!mixedIndexOk) {
        return Fail("compiler did not produce a valid dict_mixed.bin") ? 0 : 1;
    }
    if (!compilerFailureOk) {
        return Fail("compiler returned success when output could not be opened") ? 0 : 1;
    }
    if (!hotwordFailureOk) {
        return Fail("compiler returned success when hotword output could not be opened") ? 0 : 1;
    }
    if (!sidecarFailureOk) {
        return Fail("compiler returned success when mixed sidecar could not be published") ? 0 : 1;
    }
    if (!manifestOk) {
        return Fail("dictionary manifest publication/verification failed") ? 0 : 1;
    }
    std::printf("Dictionary compile policy test passed\n");
    return 0;
}
