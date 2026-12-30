#include <cstdio>
#include <string>
#include <vector>

#include "windows_architecture.h"

namespace {

using pinyin_platform::Architecture;
using pinyin_platform::PlatformInfo;

std::vector<std::wstring> Expected(std::initializer_list<const wchar_t*> values) {
    return std::vector<std::wstring>(values.begin(), values.end());
}

bool ExpectEqual(const std::vector<std::wstring>& actual,
                 const std::vector<std::wstring>& expected,
                 const char* label) {
    if (actual == expected) return true;
    std::fprintf(stderr, "FAILED: %s\n", label);
    return false;
}

}  // namespace

int wmain() {
    bool ok = true;

    PlatformInfo x86;
    x86.native_architecture = Architecture::X86;
    x86.is_windows_11_or_later = true;
    ok &= ExpectEqual(
        pinyin_platform::RequiredInputComponentNames(x86),
        Expected({L"PinyinIMETSFx86.dll", L"PinyinIMEIMMx86.ime"}),
        "x86 deployment set");
    ok &= std::wstring(pinyin_platform::PrimaryTsfDllName(x86)) ==
          L"PinyinIMETSFx86.dll";

    PlatformInfo x64;
    x64.native_architecture = Architecture::X64;
    x64.is_windows_11_or_later = true;
    ok &= ExpectEqual(
        pinyin_platform::RequiredInputComponentNames(x64),
        Expected({L"PinyinIMETSFx64.dll", L"PinyinIMETSFx86.dll",
                  L"PinyinIMEIMMx86.ime"}),
        "x64 deployment set");
    ok &= std::wstring(pinyin_platform::PrimaryTsfDllName(x64)) ==
          L"PinyinIMETSFx64.dll";

    PlatformInfo arm64_10;
    arm64_10.native_architecture = Architecture::Arm64;
    arm64_10.is_windows_11_or_later = false;
    ok &= ExpectEqual(
        pinyin_platform::RequiredInputComponentNames(arm64_10),
        Expected({L"PinyinIMETSFx86.dll", L"PinyinIMETSFarm64.dll",
                  L"PinyinIMEIMMx86.ime"}),
        "Windows 10 ARM64 deployment set");
    ok &= std::wstring(pinyin_platform::PrimaryTsfDllName(arm64_10)) ==
          L"PinyinIMETSFarm64.dll";

    PlatformInfo arm64_11;
    arm64_11.native_architecture = Architecture::Arm64;
    arm64_11.is_windows_11_or_later = true;
    ok &= ExpectEqual(
        pinyin_platform::RequiredInputComponentNames(arm64_11),
        Expected({L"PinyinIMETSFx64.dll", L"PinyinIMETSFx86.dll",
                  L"PinyinIMETSFarm64.dll", L"PinyinIMETSFarm64x.dll",
                  L"PinyinIMEIMMx86.ime"}),
        "Windows 11 ARM64 deployment set");
    ok &= std::wstring(pinyin_platform::PrimaryTsfDllName(arm64_11)) ==
          L"PinyinIMETSFarm64x.dll";

    if (ok) std::puts("windows architecture dispatch tests passed");
    return ok ? 0 : 1;
}
