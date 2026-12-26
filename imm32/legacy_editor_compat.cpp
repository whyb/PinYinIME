#include "legacy_editor_compat.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <imm.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "../shared/utf_utils.h"
#include "imm32_trace.h"

namespace pinyin_imm32 {
namespace {

struct LegacyEditorProfile {
    const char* marker;
    DWORD imeFlagOffset;
    DWORD editBufferOffset;
    DWORD editLengthOffset;
    DWORD ownerFieldOffset;
    DWORD primaryVtableRva;
    DWORD secondaryVtableOffset;
    DWORD secondaryVtableRva;
    DWORD focusControlGlobalRva;
    DWORD setImeActiveRva;
};

// A legacy host identifies its self-drawn edit control by this marker and
// stores the IME switch, text buffer and UTF-8 length in the following fields.
// Keeping the signature as profile data lets the patching machinery stay
// independent from a particular executable or module name.
constexpr char kLegacyEditorMarker[] = "PlayerNameEditBox";
constexpr LegacyEditorProfile kLegacyEditorProfile{
    kLegacyEditorMarker, 0x204, 0x1E4, 0x1E8, 0x1C4,
    0x95BCBC, 0xB4, 0x95BDD4, 0xBB9D98, 0x153280};

constexpr std::uint8_t kCursorCallPrefix[] = {
    0x0F, 0x45, 0xCF, 0x51, 0x8B, 0xCE, 0xE8};
constexpr std::uint8_t kCursorCallSuffix[] = {0x3B, 0xFB, 0x75, 0x17};
constexpr std::uint8_t kSetCursorOffsetPrologue[] = {
    0x55, 0x8B, 0xEC, 0x8B, 0x91, 0xE8, 0x01, 0x00, 0x00};
constexpr std::uint8_t kFindNamedWidgetPrefix[] = {
    0x55, 0x8B, 0xEC, 0x51, 0x8D, 0x45, 0xFC, 0x50, 0x6A, 0x00, 0xE8};
constexpr std::uint8_t kFindNamedWidgetSuffix[] = {
    0x85, 0xC0, 0x74, 0x07, 0x8B, 0x40, 0x18, 0x8B, 0xE5,
    0x5D, 0xC3, 0x33, 0xC0, 0x8B, 0xE5, 0x5D, 0xC3};
constexpr std::uint8_t kSetImeActivePrefix[] = {
    0x56, 0x8B, 0xF1, 0x33, 0xC9, 0x89, 0x35};

constexpr UINT_PTR kLegacyEditorRepairTimerId = 0x50494D45;
constexpr int kMaxEditBufferBytes = 4096;

struct SectionSpan {
    std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

struct LoadedModule {
    HMODULE handle = nullptr;
    std::uintptr_t base = 0;
};

using OriginalSetCursorOffsetFn = void (*)();
using FindNamedWidgetFn = void* (__fastcall *)(const char*, int);
using SetImeActiveFn = void (__fastcall *)(int);

std::mutex g_mutex;
bool g_compatDisabled = false;
bool g_flagPatched = false;
bool g_cursorPatched = false;
bool g_profileNotFoundLogged = false;
std::unordered_set<std::uintptr_t> g_scannedModuleBases;
OriginalSetCursorOffsetFn g_originalSetCursorOffset = nullptr;
FindNamedWidgetFn g_findNamedWidget = nullptr;
std::uintptr_t g_legacyEditorModuleBase = 0;
bool g_liveLookupUnavailableLogged = false;

void CompatibilityModuleAnchor() {}

std::uintptr_t GetCompatibilityModuleBase() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&CompatibilityModuleAnchor), &module)) {
        return 0;
    }
    return reinterpret_cast<std::uintptr_t>(module);
}

bool IsCompatibilityDisabledByEnvironment() {
    constexpr DWORD kValueCapacity = 16;
    wchar_t value[kValueCapacity] = {};
    const DWORD length = GetEnvironmentVariableW(
        L"PINYINIME_DISABLE_LEGACY_EDITOR_COMPAT", value, kValueCapacity);
    return length > 0 && length < kValueCapacity && value[0] != L'0';
}

bool EnumerateLoadedModules(std::vector<LoadedModule>& modules) {
    HANDLE snapshot = CreateToolhelp32Snapshot(
        TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (snapshot == INVALID_HANDLE_VALUE) {
        Imm32Trace("IMM32 legacy editor compat: module snapshot failed err=%lu",
                   GetLastError());
        return false;
    }

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Module32FirstW(snapshot, &entry)) {
        Imm32Trace("IMM32 legacy editor compat: module enumeration failed err=%lu",
                   GetLastError());
        CloseHandle(snapshot);
        return false;
    }

    do {
        if (entry.modBaseAddr == nullptr) continue;
        modules.push_back(LoadedModule{
            reinterpret_cast<HMODULE>(entry.modBaseAddr),
            reinterpret_cast<std::uintptr_t>(entry.modBaseAddr)});
    } while (Module32NextW(snapshot, &entry));

    CloseHandle(snapshot);
    return !modules.empty();
}

std::uint32_t ReadU32(const std::uint8_t* p) {
    std::uint32_t value = 0;
    std::memcpy(&value, p, sizeof(value));
    return value;
}

std::int32_t ReadI32(const std::uint8_t* p) {
    std::int32_t value = 0;
    std::memcpy(&value, p, sizeof(value));
    return value;
}

bool WriteCodeBytes(void* address, const void* data, std::size_t size) {
    if (!address || !data || size == 0) return false;

    SYSTEM_INFO systemInfo{};
    GetSystemInfo(&systemInfo);
    const std::uintptr_t pageSize = systemInfo.dwPageSize;
    const std::uintptr_t start =
        reinterpret_cast<std::uintptr_t>(address) & ~(pageSize - 1);
    const std::uintptr_t end =
        (reinterpret_cast<std::uintptr_t>(address) + size + pageSize - 1) &
        ~(pageSize - 1);

    DWORD oldProtect = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(start), end - start,
                        PAGE_EXECUTE_READWRITE, &oldProtect)) {
        return false;
    }
    std::memcpy(address, data, size);
    DWORD ignored = 0;
    VirtualProtect(reinterpret_cast<void*>(start), end - start, oldProtect,
                   &ignored);
    FlushInstructionCache(GetCurrentProcess(), address, size);
    return true;
}

bool IsMemoryRangeAccessible(const void* address, std::size_t size,
                             bool writable) {
    if (!address || size == 0) return false;
    std::uintptr_t cursor = reinterpret_cast<std::uintptr_t>(address);
    const std::uintptr_t end = cursor + size;
    if (end < cursor) return false;

    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cursor), &info,
                         sizeof(info)) != sizeof(info)) {
            return false;
        }
        if (info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }
        const DWORD protection = info.Protect & 0xFF;
        const bool readable =
            protection == PAGE_READONLY || protection == PAGE_READWRITE ||
            protection == PAGE_WRITECOPY ||
            protection == PAGE_EXECUTE_READ ||
            protection == PAGE_EXECUTE_READWRITE ||
            protection == PAGE_EXECUTE_WRITECOPY;
        const bool isWritable =
            protection == PAGE_READWRITE || protection == PAGE_WRITECOPY ||
            protection == PAGE_EXECUTE_READWRITE ||
            protection == PAGE_EXECUTE_WRITECOPY;
        if (!readable || (writable && !isWritable)) return false;

        const std::uintptr_t regionBase =
            reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        const std::uintptr_t regionEnd =
            regionBase + static_cast<std::uintptr_t>(info.RegionSize);
        if (regionEnd <= cursor || regionBase > cursor) return false;
        cursor = std::min(end, regionEnd);
    }
    return true;
}

const std::uint8_t* FindSectionBytes(const std::vector<SectionSpan>& sections,
                                     std::uintptr_t address,
                                     std::size_t size) {
    if (size == 0) return nullptr;
    for (const SectionSpan& section : sections) {
        const std::uintptr_t begin =
            reinterpret_cast<std::uintptr_t>(section.data);
        const std::uintptr_t end = begin + section.size;
        if (address >= begin && address < end &&
            size <= end - address) {
            return reinterpret_cast<const std::uint8_t*>(address);
        }
    }
    return nullptr;
}

bool MatchesWidgetLookupFunction(const std::uint8_t* function) {
    if (!function) return false;
    constexpr std::size_t kPrefixSize = sizeof(kFindNamedWidgetPrefix);
    constexpr std::size_t kRelCallSize = 4;
    if (std::memcmp(function, kFindNamedWidgetPrefix, kPrefixSize) != 0) {
        return false;
    }
    return std::memcmp(function + kPrefixSize + kRelCallSize,
                       kFindNamedWidgetSuffix,
                       sizeof(kFindNamedWidgetSuffix)) == 0;
}

bool MatchesSetImeActiveFunction(const std::uint8_t* function) {
    if (!function) return false;
    constexpr std::size_t kPrefixSize = sizeof(kSetImeActivePrefix);
    if (std::memcmp(function, kSetImeActivePrefix, kPrefixSize) != 0) {
        return false;
    }
    return function[kPrefixSize + sizeof(std::uint32_t)] == 0xE8;
}

bool GetImageSections(HMODULE module, std::vector<SectionSpan>& codeSections,
                      std::vector<SectionSpan>& readableSections) {
    if (!module) return false;
    auto* base = reinterpret_cast<std::uint8_t*>(module);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        return false;
    }

    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        const DWORD virtualSize = section->Misc.VirtualSize;
        const DWORD rawSize = section->SizeOfRawData;
        const std::size_t span =
            std::min<std::size_t>(virtualSize ? virtualSize : rawSize, rawSize);
        if (span == 0) continue;

        std::uint8_t* data = base + section->VirtualAddress;
        if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0 &&
            (section->Characteristics & IMAGE_SCN_MEM_READ) != 0) {
            codeSections.push_back({data, span});
        }
        if ((section->Characteristics & IMAGE_SCN_MEM_READ) != 0) {
            readableSections.push_back({data, span});
        }
    }
    return !codeSections.empty() && !readableSections.empty();
}

const std::uint8_t* FindUniqueMarker(const std::vector<SectionSpan>& sections,
                                     const std::uint8_t* needle,
                                     std::size_t needleSize,
                                     std::size_t* occurrences) {
    *occurrences = 0;
    const std::uint8_t* found = nullptr;
    for (const SectionSpan& section : sections) {
        if (!section.data || section.size < needleSize) continue;
        const auto* cursor = section.data;
        const auto* end = section.data + section.size;
        while (cursor + needleSize <= end) {
            const auto* hit = std::search(cursor, end, needle, needle + needleSize);
            if (hit == end) break;
            ++*occurrences;
            if (*occurrences == 1) found = hit;
            cursor = hit + 1;
        }
    }
    return *occurrences == 1 ? found : nullptr;
}

bool HasFieldLoadIntoRegister(const std::uint8_t* begin,
                              const std::uint8_t* end,
                              std::uint8_t destinationRegister,
                              DWORD fieldOffset) {
    if (end - begin < 7) return false;
    for (const std::uint8_t* p = begin; p + 6 <= end; ++p) {
        if (p[0] != 0x8B) continue;
        const std::uint8_t modrm = p[1];
        if ((modrm & 0xC0) != 0x80 || (modrm & 0x07) == 0x04) continue;
        if (((modrm >> 3) & 0x07) != destinationRegister) continue;
        if (ReadU32(p + 2) == fieldOffset) return true;
    }
    return false;
}

bool PatchEditBoxImeFlag(std::uintptr_t moduleBase,
                         const std::vector<SectionSpan>& codeSections,
                         const std::vector<SectionSpan>& readableSections) {
    const auto* needle = reinterpret_cast<const std::uint8_t*>(
        kLegacyEditorProfile.marker);
    const std::size_t needleSize = std::strlen(kLegacyEditorProfile.marker) + 1;
    std::size_t markerOccurrences = 0;
    const std::uint8_t* markerAddress = FindUniqueMarker(
        readableSections, needle, needleSize, &markerOccurrences);
    if (!markerAddress) {
        if (markerOccurrences > 1) {
            Imm32Trace(
                "IMM32 legacy editor compat: edit-box marker count=%zu",
                markerOccurrences);
        }
        return false;
    }

    const std::uintptr_t markerVa =
        reinterpret_cast<std::uintptr_t>(markerAddress);
    std::uint8_t* matchedPatch = nullptr;
    const std::uint8_t* matchedMarkerReference = nullptr;

    for (const SectionSpan& section : codeSections) {
        for (std::size_t i = 0; i + 5 <= section.size; ++i) {
            std::uint8_t* p = section.data + i;
            const bool movEcx = p[0] == 0xB9;
            const bool pushImm = p[0] == 0x68;
            if ((!movEcx && !pushImm) || ReadU32(p + 1) != markerVa) continue;

            const std::size_t searchStart = i + 5;
            const std::size_t searchEnd =
                std::min(section.size, i + 5 + 0x200);
            for (std::size_t j = searchStart; j + 10 <= searchEnd; ++j) {
                std::uint8_t* candidate = section.data + j;
                if (candidate[0] != 0xC7) continue;
                const std::uint8_t modrm = candidate[1];
                if ((modrm & 0xC0) != 0x80 || (modrm & 0x07) == 0x04) continue;
                if (ReadU32(candidate + 2) != kLegacyEditorProfile.imeFlagOffset) {
                    continue;
                }
                // C7 /0 uses the ModRM r/m field as the object pointer base.
                const std::uint8_t objectRegister = modrm & 0x07;
                const std::uint8_t* contextBegin =
                    candidate > section.data + 0x20
                        ? candidate - 0x20
                        : section.data;
                if (!HasFieldLoadIntoRegister(
                        contextBegin, candidate, objectRegister,
                        kLegacyEditorProfile.ownerFieldOffset)) {
                    continue;
                }
                if (matchedPatch && matchedPatch != candidate) {
                    Imm32Trace(
                        "IMM32 legacy editor compat: ambiguous edit-box IME flag pattern");
                    return false;
                }
                if (!matchedPatch) {
                    matchedMarkerReference = p;
                }
                matchedPatch = candidate;
            }
        }
    }

    if (!matchedPatch) return false;

    // The constructors release builds look up the edit control by the marker
    // name and then overwrite its IME flag. Capture that lookup function so an
    // object created before this IME was selected can also be repaired.
    FindNamedWidgetFn findNamedWidget = nullptr;
    if (matchedMarkerReference && matchedMarkerReference[5] == 0xE8) {
        const std::intptr_t delta = static_cast<std::intptr_t>(
            ReadI32(matchedMarkerReference + 6));
        const std::uintptr_t lookupAddress =
            reinterpret_cast<std::uintptr_t>(matchedMarkerReference + 10) +
            delta;
        const std::size_t lookupSize =
            sizeof(kFindNamedWidgetPrefix) + sizeof(std::uint32_t) +
            sizeof(kFindNamedWidgetSuffix);
        const std::uint8_t* lookup = FindSectionBytes(
            codeSections, lookupAddress, lookupSize);
        if (MatchesWidgetLookupFunction(lookup)) {
            findNamedWidget = reinterpret_cast<FindNamedWidgetFn>(
                const_cast<std::uint8_t*>(lookup));
        }
    }

    SetImeActiveFn setImeActive = nullptr;
    const std::uint8_t* setImeActiveCode = FindSectionBytes(
        codeSections,
        moduleBase + kLegacyEditorProfile.setImeActiveRva, 16);
    if (MatchesSetImeActiveFunction(setImeActiveCode)) {
        setImeActive = reinterpret_cast<SetImeActiveFn>(
            const_cast<std::uint8_t*>(setImeActiveCode));
    }
    if (!findNamedWidget || !setImeActive) {
        if (!g_liveLookupUnavailableLogged) {
            g_liveLookupUnavailableLogged = true;
            Imm32Trace(
                "IMM32 legacy editor compat: live edit-box lookup unavailable");
        }
    } else {
        g_legacyEditorModuleBase = moduleBase;
        g_findNamedWidget = findNamedWidget;
    }

    if (ReadU32(matchedPatch + 6) != 0) {
        g_flagPatched = true;
        Imm32Trace(
            "IMM32 legacy editor compat: edit-box IME flag already enabled at %p",
            matchedPatch);
        return true;
    }

    const std::uint32_t enabled = 1;
    if (!WriteCodeBytes(matchedPatch + 6, &enabled, sizeof(enabled))) {
        Imm32Trace(
            "IMM32 legacy editor compat: failed to enable edit-box IME flag err=%lu",
            GetLastError());
        return false;
    }

    g_flagPatched = true;
    Imm32Trace("IMM32 legacy editor compat: enabled edit-box IME flag at %p",
               matchedPatch);
    return true;
}

// A legacy self-drawn edit control can report a character index from hit
// testing while its caret setter consumes a byte offset into a UTF-8 buffer.
// This relay converts the index before forwarding to the host's original code.
extern "C" void __stdcall LegacyEditorCursorRelayImpl(void* self,
                                                       int characterIndex);

extern "C" __declspec(naked) void LegacyEditorCursorRelayThunk() {
    __asm {
        mov eax, dword ptr [esp + 4]
        push eax
        push ecx
        call LegacyEditorCursorRelayImpl
        ret 4
    }
}

void CallOriginalSetCursorOffset(void* self, int byteOffset) {
    __asm {
        mov ecx, self
        push byteOffset
        call dword ptr [g_originalSetCursorOffset]
    }
}

extern "C" void __stdcall LegacyEditorCursorRelayImpl(void* self,
                                                       int characterIndex) {
    if (!g_originalSetCursorOffset) return;

    int byteOffset = characterIndex;
    if (self) {
        auto* bytes = static_cast<std::uint8_t*>(self);
        auto* buffer = *reinterpret_cast<const std::uint8_t**>(
            bytes + kLegacyEditorProfile.editBufferOffset);
        const int byteLength = *reinterpret_cast<const int*>(
            bytes + kLegacyEditorProfile.editLengthOffset);
        if (buffer && byteLength > 0 && byteLength <= kMaxEditBufferBytes) {
            byteOffset = utf8CharacterIndexToByteOffset(
                buffer, byteLength, characterIndex);
        }
    }
    CallOriginalSetCursorOffset(self, byteOffset);
}

bool PatchUtf8CursorMapping(const std::vector<SectionSpan>& codeSections) {
    std::uint8_t* callSite = nullptr;
    std::uint8_t* originalTarget = nullptr;

    for (const SectionSpan& section : codeSections) {
        if (section.size <
            sizeof(kCursorCallPrefix) + sizeof(kCursorCallSuffix)) {
            continue;
        }
        for (std::size_t i = 0;
             i + sizeof(kCursorCallPrefix) + 4 + sizeof(kCursorCallSuffix) <=
             section.size;
             ++i) {
            std::uint8_t* p = section.data + i;
            if (std::memcmp(p, kCursorCallPrefix, sizeof(kCursorCallPrefix)) != 0) {
                continue;
            }
            if (std::memcmp(p + sizeof(kCursorCallPrefix) + 4,
                            kCursorCallSuffix, sizeof(kCursorCallSuffix)) != 0) {
                continue;
            }
            std::uint8_t* candidateCall = p + sizeof(kCursorCallPrefix) - 1;
            const std::intptr_t targetDelta =
                static_cast<std::intptr_t>(candidateCall + 5 - section.data) +
                ReadI32(candidateCall + 1);
            if (targetDelta < 0 ||
                targetDelta + static_cast<std::intptr_t>(
                                   sizeof(kSetCursorOffsetPrologue)) >
                    static_cast<std::intptr_t>(section.size)) {
                continue;
            }
            std::uint8_t* candidateTarget = section.data + targetDelta;
            if (std::memcmp(candidateTarget, kSetCursorOffsetPrologue,
                            sizeof(kSetCursorOffsetPrologue)) != 0) {
                continue;
            }
            if (callSite && callSite != candidateCall) {
                Imm32Trace(
                    "IMM32 legacy editor compat: ambiguous UTF-8 cursor mapping pattern");
                return false;
            }
            callSite = candidateCall;
            originalTarget = candidateTarget;
        }
    }

    if (!callSite || !originalTarget) return false;

    g_originalSetCursorOffset =
        reinterpret_cast<OriginalSetCursorOffsetFn>(originalTarget);
    std::uint8_t* relay =
        reinterpret_cast<std::uint8_t*>(&LegacyEditorCursorRelayThunk);
    const std::intptr_t delta =
        reinterpret_cast<std::intptr_t>(relay) -
        reinterpret_cast<std::intptr_t>(callSite + 5);
    if (delta < INT32_MIN || delta > INT32_MAX) {
        Imm32Trace("IMM32 legacy editor compat: cursor relay out of range");
        g_originalSetCursorOffset = nullptr;
        return false;
    }

    const std::int32_t relative = static_cast<std::int32_t>(delta);
    if (!WriteCodeBytes(callSite + 1, &relative, sizeof(relative))) {
        Imm32Trace(
            "IMM32 legacy editor compat: failed to patch UTF-8 cursor mapping err=%lu",
            GetLastError());
        g_originalSetCursorOffset = nullptr;
        return false;
    }

    g_cursorPatched = true;
    Imm32Trace(
        "IMM32 legacy editor compat: patched UTF-8 cursor mapping at %p -> %p",
        callSite, relay);
    return true;
}

struct LegacyEditorSnapshot {
    FindNamedWidgetFn findNamedWidget = nullptr;
    std::uintptr_t moduleBase = 0;
};

LegacyEditorSnapshot GetLegacyEditorSnapshot() {
    std::lock_guard<std::mutex> lock(g_mutex);
    LegacyEditorSnapshot snapshot;
    snapshot.moduleBase = g_legacyEditorModuleBase;
    snapshot.findNamedWidget = g_findNamedWidget;
    return snapshot;
}

bool IsCurrentThreadForegroundOwner() {
    const HWND foreground = GetForegroundWindow();
    if (!foreground) return false;
    DWORD processId = 0;
    const DWORD threadId = GetWindowThreadProcessId(foreground, &processId);
    return processId == GetCurrentProcessId() &&
           threadId == GetCurrentThreadId();
}

bool CurrentThreadUsesThisIme() {
    const HKL layout = GetKeyboardLayout(0);
    if (!layout) return false;

    wchar_t imePath[MAX_PATH] = {};
    if (ImmGetIMEFileNameW(layout, imePath, _countof(imePath)) == 0) {
        return false;
    }
    const wchar_t* imeName = std::wcsrchr(imePath, L'\\');
    imeName = imeName ? imeName + 1 : imePath;

    HMODULE self = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&CompatibilityModuleAnchor), &self)) {
        return false;
    }
    wchar_t selfPath[MAX_PATH] = {};
    if (GetModuleFileNameW(self, selfPath, _countof(selfPath)) == 0) {
        return false;
    }
    const wchar_t* selfName = std::wcsrchr(selfPath, L'\\');
    selfName = selfName ? selfName + 1 : selfPath;
    return _wcsicmp(imeName, selfName) == 0;
}

void* LookupLegacyEditorObject(const LegacyEditorSnapshot& snapshot) {
    if (!snapshot.findNamedWidget || !snapshot.moduleBase) return nullptr;
    return snapshot.findNamedWidget(kLegacyEditorMarker, 0);
}

bool ValidateLegacyEditorObject(void* object, std::uintptr_t moduleBase) {
    if (!object || !moduleBase) return false;
    const std::size_t requiredSize = std::max<std::size_t>(
        kLegacyEditorProfile.imeFlagOffset + sizeof(std::uint32_t),
        std::max<std::size_t>(
            kLegacyEditorProfile.secondaryVtableOffset + sizeof(std::uint32_t),
            sizeof(std::uint32_t)));
    if (!IsMemoryRangeAccessible(object, requiredSize, false)) return false;

    const auto* bytes = static_cast<const std::uint8_t*>(object);
    if (!IsMemoryRangeAccessible(
            bytes + kLegacyEditorProfile.imeFlagOffset,
            sizeof(std::uint32_t), true)) {
        return false;
    }
    const std::uint32_t expectedPrimary = static_cast<std::uint32_t>(
        moduleBase + kLegacyEditorProfile.primaryVtableRva);
    const std::uint32_t expectedSecondary = static_cast<std::uint32_t>(
        moduleBase + kLegacyEditorProfile.secondaryVtableRva);
    return ReadU32(bytes) == expectedPrimary &&
           ReadU32(bytes + kLegacyEditorProfile.secondaryVtableOffset) ==
               expectedSecondary;
}

std::uint32_t ReadLegacyEditorFocusControl(
    const LegacyEditorSnapshot& snapshot) {
    if (!snapshot.moduleBase) return 0;
    const void* focusAddress = reinterpret_cast<const void*>(
        snapshot.moduleBase + kLegacyEditorProfile.focusControlGlobalRva);
    if (!IsMemoryRangeAccessible(focusAddress, sizeof(std::uint32_t), false)) {
        return 0;
    }
    std::uint32_t focused = 0;
    std::memcpy(&focused, focusAddress, sizeof(focused));
    return focused;
}

bool IsLegacyEditorFocused(const LegacyEditorSnapshot& snapshot,
                           void* object) {
    if (!snapshot.moduleBase || !object) return false;
    return ReadLegacyEditorFocusControl(snapshot) ==
           static_cast<std::uint32_t>(
               reinterpret_cast<std::uintptr_t>(object));
}

void ActivateFocusedLegacyEditor() {
    const LegacyEditorSnapshot snapshot = GetLegacyEditorSnapshot();
    if (!snapshot.findNamedWidget || !snapshot.moduleBase) return;
    if (!IsCurrentThreadForegroundOwner()) {
        Imm32Trace(
            "IMM32 legacy editor compat: delayed activation skipped (not foreground UI thread)");
        return;
    }
    if (!CurrentThreadUsesThisIme()) {
        Imm32Trace(
            "IMM32 legacy editor compat: delayed activation skipped (layout changed)");
        return;
    }

    void* object = LookupLegacyEditorObject(snapshot);
    if (!object || !ValidateLegacyEditorObject(object, snapshot.moduleBase)) {
        Imm32Trace(
            "IMM32 legacy editor compat: delayed activation skipped (no matching edit box)");
        return;
    }
    if (!IsLegacyEditorFocused(snapshot, object)) {
        Imm32Trace(
            "IMM32 legacy editor compat: delayed activation skipped (edit box not focused)");
        return;
    }

    auto* flag = reinterpret_cast<volatile LONG*>(
        static_cast<std::uint8_t*>(object) +
        kLegacyEditorProfile.imeFlagOffset);
    const LONG previous = InterlockedCompareExchange(flag, 1, 0);
    if (previous != 0 && previous != 1) return;

    auto setImeActive = reinterpret_cast<SetImeActiveFn>(
        snapshot.moduleBase + kLegacyEditorProfile.setImeActiveRva);
    setImeActive(1);
    Imm32Trace(
        "IMM32 legacy editor compat: restored IME association for focused edit box %p",
        object);
}

void CALLBACK LegacyEditorRepairTimerProc(HWND, UINT, UINT_PTR timerId, DWORD) {
    KillTimer(nullptr, timerId);
    ActivateFocusedLegacyEditor();
}

void RepairLegacyEditorIfPresentImpl() {
    const LegacyEditorSnapshot snapshot = GetLegacyEditorSnapshot();
    if (!snapshot.findNamedWidget || !snapshot.moduleBase) return;
    if (!IsCurrentThreadForegroundOwner()) return;

    void* object = LookupLegacyEditorObject(snapshot);
    if (!object || !ValidateLegacyEditorObject(object, snapshot.moduleBase)) {
        return;
    }

    auto* flag = reinterpret_cast<volatile LONG*>(
        static_cast<std::uint8_t*>(object) +
        kLegacyEditorProfile.imeFlagOffset);
    const LONG previous = InterlockedCompareExchange(flag, 1, 0);
    if (previous == 0) {
        Imm32Trace(
            "IMM32 legacy editor compat: enabled existing edit-box IME flag at %p",
            object);
    } else if (previous != 1) {
        Imm32Trace(
            "IMM32 legacy editor compat: unexpected existing edit-box IME flag=%ld at %p",
            previous, object);
        return;
    }

    const bool focused = IsLegacyEditorFocused(snapshot, object);
    const std::uint32_t focusControl = ReadLegacyEditorFocusControl(snapshot);
    Imm32Trace(
        "IMM32 legacy editor compat: existing edit box=%p focus=0x%08lX focused=%d",
        object, static_cast<unsigned long>(focusControl), focused ? 1 : 0);
    if (!focused) return;

    if (SetTimer(nullptr, kLegacyEditorRepairTimerId, USER_TIMER_MINIMUM,
                 LegacyEditorRepairTimerProc) == 0) {
        Imm32Trace(
            "IMM32 legacy editor compat: failed to schedule IME re-association err=%lu",
            GetLastError());
    } else {
        Imm32Trace(
            "IMM32 legacy editor compat: scheduled IME re-association for focused edit box %p",
            object);
    }
}

} // namespace

void RepairLegacyEditorIfPresent() {
    pinyin_imm32::RepairLegacyEditorIfPresentImpl();
}

void EnsureLegacyEditorCompatibility() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_compatDisabled) return;
    if (g_flagPatched && g_cursorPatched) return;

    if (IsCompatibilityDisabledByEnvironment()) {
        g_compatDisabled = true;
        Imm32Trace(
            "IMM32 legacy editor compat: disabled by environment");
        return;
    }

    std::vector<LoadedModule> modules;
    if (!EnumerateLoadedModules(modules)) return;

    const std::uintptr_t compatibilityModuleBase = GetCompatibilityModuleBase();
    bool scannedNewModule = false;
    for (const LoadedModule& module : modules) {
        if (module.base == compatibilityModuleBase) continue;
        if (!g_scannedModuleBases.insert(module.base).second) continue;
        scannedNewModule = true;

        std::vector<SectionSpan> codeSections;
        std::vector<SectionSpan> readableSections;
        if (!GetImageSections(module.handle, codeSections, readableSections)) {
            continue;
        }

        if (!g_flagPatched) {
            PatchEditBoxImeFlag(module.base, codeSections, readableSections);
        }
        if (!g_cursorPatched) {
            PatchUtf8CursorMapping(codeSections);
        }
        if (g_flagPatched && g_cursorPatched) {
            Imm32Trace(
                "IMM32 legacy editor compat: compatibility hooks installed");
            return;
        }
    }

    if (scannedNewModule && !g_flagPatched && !g_cursorPatched &&
        !g_profileNotFoundLogged) {
        g_profileNotFoundLogged = true;
        Imm32Trace(
            "IMM32 legacy editor compat: no matching self-drawn edit control profile");
    }
}

} // namespace pinyin_imm32
