#include "imm32_ime.h"

#include <mutex>
#include <vector>

#include "../shared/pinyin_settings.h"
#include "../shared/runtime_paths.h"

namespace pinyin_imm32 {
namespace {

std::wstring QueryUninstallString(HKEY key, const wchar_t* name) {
    DWORD type = 0;
    DWORD bytes = 0;
    LONG error = RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes);
    if (error != ERROR_SUCCESS || type != REG_SZ ||
        bytes < sizeof(wchar_t) || bytes > 32768 * sizeof(wchar_t)) {
        return {};
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD actual = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    error = RegQueryValueExW(key, name, nullptr, &type,
                             reinterpret_cast<BYTE*>(buffer.data()), &actual);
    if (error != ERROR_SUCCESS || type != REG_SZ) return {};
    buffer.back() = L'\0';
    std::wstring value(buffer.data());
    while (!value.empty() && (value.back() == L'\\' || value.back() == L'/')) {
        value.pop_back();
    }
    return value;
}

std::wstring InstalledDirectoryFromRegistry() {
    HKEY key = nullptr;
    const wchar_t* subkey =
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PinyinIME";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey, 0,
                      KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
        return {};
    }
    // CurrentVersionDir identifies the active version directory. Older
    // releases wrote the flat binary/resource directory to InstallLocation;
    // keep that as a fallback when upgrading from the old layout.
    std::wstring value = QueryUninstallString(key, L"CurrentVersionDir");
    if (value.empty()) value = QueryUninstallString(key, L"InstallLocation");
    RegCloseKey(key);
    return value;
}

bool DirectoryHasResources(const std::wstring& directory) {
    if (directory.empty()) return false;
    const std::wstring opencc =
        pinyin_paths::JoinPath(directory, L"opencc\\s2t.json");
    const std::wstring cn_dicts =
        pinyin_paths::JoinPath(directory, L"cn_dicts\\symbols_v.yaml");
    const std::wstring emoji =
        pinyin_paths::JoinPath(directory, L"cn_dicts\\emoji.txt");
    return GetFileAttributesW(opencc.c_str()) != INVALID_FILE_ATTRIBUTES &&
           GetFileAttributesW(cn_dicts.c_str()) != INVALID_FILE_ATTRIBUTES &&
           GetFileAttributesW(emoji.c_str()) != INVALID_FILE_ATTRIBUTES;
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
    // OpenCC/symbol resources remain in the actual (possibly custom) install
    // directory recorded by the x64 installer.
    const std::wstring registeredDir = InstalledDirectoryFromRegistry();
    if (DirectoryHasResources(registeredDir)) return registeredDir;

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
        (void)value->typo_map.loadFromFile(pinyin_paths::Utf8FromWide(
            pinyin_paths::JoinPath(cnDicts, L"pinyin_typo.tsv")));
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