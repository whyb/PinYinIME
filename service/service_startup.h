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
#include "../shared/install_state.h"
#include "../shared/runtime_paths.h"
#include "mixed_service.h"

namespace pinyin_service {

enum class InstallStateDisposition {
    Normal = 0,
    PendingRebootApplied = 1,
    PendingRebootNotApplied = 2,
    RepairRequired = 3,
    Invalid = 4,
};

struct InstallStateDecision {
    InstallStateDisposition disposition = InstallStateDisposition::Invalid;
    install_state::State state = install_state::State::Normal;
    std::wstring detail;
};

inline const wchar_t* InstallStateDispositionName(
        InstallStateDisposition disposition) {
    switch (disposition) {
        case InstallStateDisposition::Normal: return L"Normal";
        case InstallStateDisposition::PendingRebootApplied:
            return L"PendingRebootApplied";
        case InstallStateDisposition::PendingRebootNotApplied:
            return L"PendingRebootNotApplied";
        case InstallStateDisposition::RepairRequired: return L"RepairRequired";
        case InstallStateDisposition::Invalid: return L"Invalid";
        default: return L"Unknown";
    }
}

inline bool ShouldStartService(const InstallStateDecision& decision) {
    return decision.disposition == InstallStateDisposition::Normal ||
           decision.disposition == InstallStateDisposition::PendingRebootApplied;
}

inline bool ShouldFinalizePendingReboot(const InstallStateDecision& decision) {
    return decision.disposition ==
           InstallStateDisposition::PendingRebootApplied;
}

inline std::wstring Utf8DetailToWide(const std::string& value) {
    if (value.empty()) return {};
    const int length = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (length <= 0) return L"(安装状态详情编码无效)";
    std::wstring result(static_cast<size_t>(length), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), result.data(), length) != length) {
        return L"(安装状态详情编码无效)";
    }
    return result;
}

inline InstallStateDecision EvaluateInstallState(
        const std::wstring& statePath) {
    InstallStateDecision decision;
    if (statePath.empty()) {
        decision.disposition = InstallStateDisposition::Invalid;
        decision.detail = L"安装状态文件路径为空";
        return decision;
    }

    const DWORD attributes = GetFileAttributesW(statePath.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            decision.disposition = InstallStateDisposition::Normal;
            decision.state = install_state::State::Normal;
            return decision;
        }
        decision.disposition = InstallStateDisposition::Invalid;
        decision.detail = L"无法检查安装状态文件: " +
                          pinyin_dict::FormatWin32Error(error);
        return decision;
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        decision.disposition = InstallStateDisposition::Invalid;
        decision.detail = L"安装状态文件路径指向目录";
        return decision;
    }

    install_state::Record record;
    std::wstring error;
    if (!install_state::Load(&record, statePath, &error)) {
        decision.disposition = InstallStateDisposition::Invalid;
        decision.detail = error.empty() ? L"无法读取安装状态文件" : error;
        return decision;
    }
    decision.state = record.state;

    switch (record.state) {
        case install_state::State::Normal:
        case install_state::State::RebootCompleted:
            decision.disposition = InstallStateDisposition::Normal;
            return decision;

        case install_state::State::RepairRequired:
            decision.disposition = InstallStateDisposition::RepairRequired;
            decision.detail = record.detail.empty()
                ? L"安装上次未完整生效，需要重新运行安装程序修复"
                : Utf8DetailToWide(record.detail);
            return decision;

        case install_state::State::PendingReboot: {
            if (record.pending_files.empty()) {
                decision.disposition = InstallStateDisposition::Invalid;
                decision.detail = L"PendingReboot 状态缺少待替换文件清单";
                return decision;
            }
            std::wstring verifyError;
            if (install_state::VerifyFiles(record, &verifyError)) {
                decision.disposition =
                    InstallStateDisposition::PendingRebootApplied;
                return decision;
            }
            decision.disposition =
                InstallStateDisposition::PendingRebootNotApplied;
            decision.detail = verifyError.empty()
                ? L"待替换核心文件尚未全部生效，请先重启 Windows"
                : verifyError;
            return decision;
        }
    }
    decision.disposition = InstallStateDisposition::Invalid;
    decision.detail = L"未知安装状态";
    return decision;
}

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
