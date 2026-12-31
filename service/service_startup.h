// service/service_startup.h — pure startup safety policy for dictionary and
// installation lifecycle. Used by dict_service.cpp and isolated tests so the
// same fail-closed rules are exercised without touching ProgramData.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <string>

#include "../shared/dictionary_manifest.h"
#include "../shared/runtime_paths.h"
#include "mixed_service.h"

namespace pinyin_service {

struct DictionaryStartupPlan {
    bool legacyReady = false;
    bool manifestValid = false;
    bool mixedIndexAllowed = false;
    bool customDictionary = false;
    std::wstring generation;
    std::wstring dictPath;
    std::wstring mixedPath;
    std::wstring detail;
};

inline DictionaryStartupPlan PlanDictionaryStartup(
        const std::wstring& dataDir,
        const std::wstring& expectedStamp,
        bool customDictionary,
        const std::wstring& customDictPath) {
    DictionaryStartupPlan plan;
    plan.customDictionary = customDictionary;
    if (customDictionary) {
        plan.dictPath = customDictPath;
        plan.legacyReady = !customDictPath.empty();
        // A custom dictionary bypasses the manifest commit pointer. It may
        // serve legacy queries, but mode 3 must remain disabled until the
        // normal verified manifest generation is used.
        plan.mixedIndexAllowed = false;
        plan.mixedPath = plan.legacyReady
            ? pinyin_mixed::DeriveMixedSidecarPath(customDictPath)
            : std::wstring();
        plan.detail = L"自定义词典未经过 manifest 校验，禁用混合索引";
        return plan;
    }

    bool mixedOk = false;
    std::wstring generation;
    std::wstring error;
    if (!pinyin_dict::VerifyManifestCore(
            dataDir, expectedStamp, &generation, &mixedOk, &error)) {
        plan.detail = error.empty()
            ? L"词典 manifest 或核心文件校验失败"
            : error;
        return plan;
    }

    plan.manifestValid = true;
    plan.legacyReady = true;
    plan.generation = generation;
    plan.dictPath = pinyin_paths::JoinPath(
        pinyin_dict::GenerationPath(dataDir, generation), L"dict.bin");
    plan.mixedPath = pinyin_mixed::DeriveMixedSidecarPath(plan.dictPath);
    plan.mixedIndexAllowed = mixedOk;
    if (!mixedOk) {
        plan.detail =
            L"manifest 中的 dict_mixed.bin 缺失、大小或 hash 不匹配；仅启用 legacy 模式";
    }
    return plan;
}

}  // namespace pinyin_service
