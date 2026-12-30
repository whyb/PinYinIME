// shared/windows_architecture.h — Windows host architecture and component names.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <string>
#include <vector>

namespace pinyin_platform {

enum class Architecture {
    X86,
    X64,
    Arm64,
};

struct PlatformInfo {
    Architecture native_architecture = Architecture::X64;
    bool is_windows_11_or_later = false;
    bool is_process_64_bit = true;
};

inline constexpr wchar_t kTsfDllX86[] = L"PinyinIMETSFx86.dll";
inline constexpr wchar_t kTsfDllX64[] = L"PinyinIMETSFx64.dll";
inline constexpr wchar_t kTsfDllArm64[] = L"PinyinIMETSFarm64.dll";
inline constexpr wchar_t kTsfDllArm64X[] = L"PinyinIMETSFarm64x.dll";
inline constexpr wchar_t kImeX86[] = L"PinyinIMEIMMx86.ime";

// Names used by releases before the unified multi-architecture package.
inline constexpr wchar_t kLegacyTsfDll64[] = L"PinyinIMETSF.dll";
inline constexpr wchar_t kLegacyTsfDll32[] = L"PinyinIMETSF32.dll";
inline constexpr wchar_t kLegacyIme32[] = L"PinyinIMEIMM32.ime";
inline constexpr wchar_t kOlderIme32[] = L"PinyinIME32.ime";

inline bool IsCurrentProcess64Bit() {
    return sizeof(void*) == 8;
}

inline Architecture ArchitectureFromMachine(WORD machine) {
    switch (machine) {
    case IMAGE_FILE_MACHINE_I386:
        return Architecture::X86;
    case IMAGE_FILE_MACHINE_ARM64:
    case 0xA641:  // ARM64EC
        return Architecture::Arm64;
    case IMAGE_FILE_MACHINE_AMD64:
    default:
        return Architecture::X64;
    }
}

inline bool DetectWindows11OrLater() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll != nullptr) {
        auto fn = reinterpret_cast<RtlGetVersionFn>(
            GetProcAddress(ntdll, "RtlGetVersion"));
        if (fn != nullptr) {
            OSVERSIONINFOW version = {};
            version.dwOSVersionInfoSize = sizeof(version);
            if (fn(&version) == 0) return version.dwBuildNumber >= 22000;
        }
    }
    OSVERSIONINFOW version = {};
    version.dwOSVersionInfoSize = sizeof(version);
    return GetVersionExW(&version) && version.dwBuildNumber >= 22000;
}

inline PlatformInfo DetectPlatform() {
    PlatformInfo info;
    info.is_process_64_bit = IsCurrentProcess64Bit();
    info.is_windows_11_or_later = DetectWindows11OrLater();

    bool detected = false;
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    if (kernel != nullptr) {
        using IsWow64Process2Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
        auto fn = reinterpret_cast<IsWow64Process2Fn>(
            GetProcAddress(kernel, "IsWow64Process2"));
        if (fn != nullptr) {
            USHORT process_machine = 0;
            USHORT native_machine = 0;
            if (fn(GetCurrentProcess(), &process_machine, &native_machine)) {
                info.native_architecture = ArchitectureFromMachine(native_machine);
                detected = true;
            }
        }
    }
    if (!detected) {
        SYSTEM_INFO system = {};
        GetNativeSystemInfo(&system);
        switch (system.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_INTEL:
            info.native_architecture = Architecture::X86;
            break;
        case PROCESSOR_ARCHITECTURE_ARM64:
            info.native_architecture = Architecture::Arm64;
            break;
        default:
            info.native_architecture = Architecture::X64;
            break;
        }
    }
    return info;
}

inline const PlatformInfo& CurrentPlatform() {
    static const PlatformInfo platform = DetectPlatform();
    return platform;
}

inline const wchar_t* ArchitectureDirectoryName(Architecture architecture) {
    switch (architecture) {
    case Architecture::X86:
        return L"x86";
    case Architecture::Arm64:
        return L"arm64";
    case Architecture::X64:
    default:
        return L"x64";
    }
}

inline const wchar_t* PrimaryTsfDllName(const PlatformInfo& platform) {
    switch (platform.native_architecture) {
    case Architecture::X86:
        return kTsfDllX86;
    case Architecture::Arm64:
        return platform.is_windows_11_or_later ? kTsfDllArm64X : kTsfDllArm64;
    case Architecture::X64:
    default:
        return kTsfDllX64;
    }
}

// Components selected for deployment on the current host, matching the
// unified installer's documented architecture matrix.
inline std::vector<std::wstring> RequiredInputComponentNames(
    const PlatformInfo& platform) {
    std::vector<std::wstring> names;
    switch (platform.native_architecture) {
    case Architecture::X86:
        names.push_back(kTsfDllX86);
        break;
    case Architecture::Arm64:
        if (platform.is_windows_11_or_later) names.push_back(kTsfDllX64);
        names.push_back(kTsfDllX86);
        names.push_back(kTsfDllArm64);
        if (platform.is_windows_11_or_later) names.push_back(kTsfDllArm64X);
        break;
    case Architecture::X64:
    default:
        names.push_back(kTsfDllX64);
        names.push_back(kTsfDllX86);
        break;
    }
    names.push_back(kImeX86);
    return names;
}

inline bool IsKnownTsfDllName(const std::wstring& name) {
    return _wcsicmp(name.c_str(), kTsfDllX86) == 0 ||
           _wcsicmp(name.c_str(), kTsfDllX64) == 0 ||
           _wcsicmp(name.c_str(), kTsfDllArm64) == 0 ||
           _wcsicmp(name.c_str(), kTsfDllArm64X) == 0 ||
           _wcsicmp(name.c_str(), kLegacyTsfDll64) == 0 ||
           _wcsicmp(name.c_str(), kLegacyTsfDll32) == 0;
}

inline bool IsKnownTsfOrImeName(const std::wstring& name) {
    return IsKnownTsfDllName(name) ||
           _wcsicmp(name.c_str(), kImeX86) == 0 ||
           _wcsicmp(name.c_str(), kLegacyIme32) == 0 ||
           _wcsicmp(name.c_str(), kOlderIme32) == 0;
}

}  // namespace pinyin_platform
