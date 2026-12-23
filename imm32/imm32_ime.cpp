#include "imm32_ime.h"

#include <mutex>

#include "../shared/pinyin_settings.h"
#include "../shared/runtime_paths.h"

namespace pinyin_imm32 {
namespace {

bool DirectoryHasResources(const std::wstring& directory) {
    if (directory.empty()) return false;
    const std::wstring opencc =
        pinyin_paths::JoinPath(directory, L"opencc\\s2t.json");
    const std::wstring cn_dicts =
        pinyin_paths::JoinPath(directory, L"cn_dicts\\symbols_v.yaml");
    return GetFileAttributesW(opencc.c_str()) != INVALID_FILE_ATTRIBUTES ||
           GetFileAttributesW(cn_dicts.c_str()) != INVALID_FILE_ATTRIBUTES;
}

} // namespace

std::wstring ResolveResourceDirectory() {
    // A test/diagnostic host may explicitly point at a staging tree.
    std::wstring overrideDir;
    const DWORD required =
        GetEnvironmentVariableW(L"PINYINIME_RESOURCE_DIR", nullptr, 0);
    if (required > 0) {
        overrideDir.resize(required);
        const DWORD written = GetEnvironmentVariableW(
            L"PINYINIME_RESOURCE_DIR", overrideDir.data(), required);
        if (written > 0 && written < required) {
            overrideDir.resize(written);
            if (DirectoryHasResources(overrideDir)) return overrideDir;
        }
    }

    const std::wstring moduleDir = pinyin_paths::ModuleDirectoryW(g_hDllInst);
    if (DirectoryHasResources(moduleDir)) return moduleDir;

    // The .ime is installed into SysWOW64 for 32-bit IMM32 hosts, while its
    // OpenCC/symbol resources remain in the normal Program Files installation.
    const std::wstring installDir = pinyin_paths::GetPinyinInstallDirectoryW();
    if (DirectoryHasResources(installDir)) return installDir;

    return moduleDir;
}

Imm32SharedResources& SharedResources() {
    static Imm32SharedResources* resources = [] {
        auto* value = new Imm32SharedResources();
        value->resource_directory = ResolveResourceDirectory();
        value->opencc.initialize(
            pinyin_paths::JoinPath(value->resource_directory, L"opencc"));
        const std::wstring cnDicts =
            pinyin_paths::JoinPath(value->resource_directory, L"cn_dicts");
        value->symbols_v.initialize(cnDicts);
        value->smart_candidates.initialize(cnDicts);
        value->initialized = true;
        return value;
    }();
    return *resources;
}

void PrewarmConversion(ChineseConversion conversion) {
    if (conversion == ChineseConversion::None) return;
    auto& resources = SharedResources();
    // Load the requested OpenCC converter outside the first candidate hot path.
    (void)resources.opencc.convertUtf8("汉", conversion);
}

} // namespace pinyin_imm32