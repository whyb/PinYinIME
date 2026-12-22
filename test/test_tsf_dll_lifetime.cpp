// TSF COM module lifetime regression test.
#include <windows.h>
#include <objbase.h>
#include <msctf.h>

#include <cstdio>
#include <string>

#include "../shared/tsf_guids.h"

namespace {

int failures = 0;

constexpr GUID kPinyinDisplayAttribute = {
    0xC3D4E5F6, 0xA1B2, 0x8901, { 0xCD, 0xEF, 0x12, 0x34, 0x56, 0x78, 0x90, 0xAB }
};

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

std::wstring ModuleDirectory() {
    wchar_t path[32768] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (length == 0 || length >= ARRAYSIZE(path)) return {};
    std::wstring result(path, length);
    const size_t slash = result.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    result.resize(slash);
    return result;
}

using DllGetClassObjectFn =
    HRESULT (STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
using DllCanUnloadNowFn = HRESULT (STDAPICALLTYPE*)();

} // namespace

int wmain(int argc, wchar_t** argv) {
    const std::wstring dllPath =
        argc > 1 ? std::wstring(argv[1]) : ModuleDirectory() + L"\\PinyinIMETSF.dll";
    HMODULE module = LoadLibraryW(dllPath.c_str());
    Expect(module != nullptr, "LoadLibraryW(PinyinIMETSF.dll)");
    if (!module) {
        std::fprintf(stderr, "LoadLibraryW failed: %lu\n", GetLastError());
        return 1;
    }

    const auto getClassObject = reinterpret_cast<DllGetClassObjectFn>(
        GetProcAddress(module, "DllGetClassObject"));
    const auto canUnload = reinterpret_cast<DllCanUnloadNowFn>(
        GetProcAddress(module, "DllCanUnloadNow"));
    Expect(getClassObject != nullptr, "DllGetClassObject export");
    Expect(canUnload != nullptr, "DllCanUnloadNow export");
    if (!getClassObject || !canUnload) {
        FreeLibrary(module);
        return 1;
    }

    Expect(canUnload() == S_OK, "fresh DLL has no live COM objects");

    IClassFactory* factory = nullptr;
    HRESULT hr = getClassObject(
        CLSID_PinyinIME, __uuidof(IClassFactory), reinterpret_cast<void**>(&factory));
    Expect(SUCCEEDED(hr) && factory != nullptr, "DllGetClassObject returns factory");
    if (factory) {
        Expect(canUnload() == S_FALSE, "class factory pins DLL");
    }

    IUnknown* firstService = nullptr;
    if (factory) {
        hr = factory->CreateInstance(
            nullptr, __uuidof(IUnknown), reinterpret_cast<void**>(&firstService));
        Expect(SUCCEEDED(hr) && firstService != nullptr,
               "CreateInstance returns text service");
        factory->Release();
        factory = nullptr;
    }

    // Regression: the old DLL only counted IClassFactory and returned S_OK
    // here, allowing COM to unload the DLL while a text service and its
    // candidate window were still alive.
    Expect(canUnload() == S_FALSE,
           "releasing class factory must not unload while a service instance lives");

    ITfDisplayAttributeProvider* displayProvider = nullptr;
    ITfDisplayAttributeInfo* displayInfo = nullptr;
    IEnumTfDisplayAttributeInfo* displayEnum = nullptr;
    ITfThreadMgrEventSink* threadMgrSink = nullptr;
    ITfThreadFocusSink* threadFocusSink = nullptr;
    if (firstService) {
        hr = firstService->QueryInterface(
            IID_ITfThreadMgrEventSink,
            reinterpret_cast<void**>(&threadMgrSink));
        Expect(SUCCEEDED(hr) && threadMgrSink != nullptr,
               "text service exposes thread-manager event sink");
        if (threadMgrSink) {
            threadMgrSink->Release();
            threadMgrSink = nullptr;
        }
        hr = firstService->QueryInterface(
            IID_ITfThreadFocusSink,
            reinterpret_cast<void**>(&threadFocusSink));
        Expect(SUCCEEDED(hr) && threadFocusSink != nullptr,
               "text service exposes thread-focus sink");
        if (threadFocusSink) {
            threadFocusSink->Release();
            threadFocusSink = nullptr;
        }
        hr = firstService->QueryInterface(
            __uuidof(ITfDisplayAttributeProvider),
            reinterpret_cast<void**>(&displayProvider));
        Expect(SUCCEEDED(hr) && displayProvider != nullptr,
               "text service exposes display attribute provider");
        if (displayProvider) {
            hr = displayProvider->GetDisplayAttributeInfo(
                kPinyinDisplayAttribute, &displayInfo);
            Expect(SUCCEEDED(hr) && displayInfo != nullptr,
                   "display attribute object created");
            hr = displayProvider->EnumDisplayAttributeInfo(&displayEnum);
            Expect(SUCCEEDED(hr) && displayEnum != nullptr,
                   "display attribute enumerator created");
            displayProvider->Release();
            displayProvider = nullptr;
        }
    }

    IClassFactory* secondFactory = nullptr;
    IUnknown* secondService = nullptr;
    hr = getClassObject(
        CLSID_PinyinIME, __uuidof(IClassFactory), reinterpret_cast<void**>(&secondFactory));
    Expect(SUCCEEDED(hr) && secondFactory != nullptr,
           "second DllGetClassObject returns factory");
    if (secondFactory) {
        hr = secondFactory->CreateInstance(
            nullptr, __uuidof(IUnknown), reinterpret_cast<void**>(&secondService));
        Expect(SUCCEEDED(hr) && secondService != nullptr,
               "second CreateInstance returns text service");
        secondFactory->Release();
        secondFactory = nullptr;
    }

    Expect(firstService != nullptr && secondService != nullptr,
           "both text service instances exist");
    Expect(canUnload() == S_FALSE, "multiple live services pin DLL");

    if (firstService) {
        firstService->Release();
        firstService = nullptr;
    }
    Expect(canUnload() == S_FALSE, "one remaining service still pins DLL");
    if (secondService) {
        secondService->Release();
        secondService = nullptr;
    }
    Expect(canUnload() == S_FALSE,
           "display attribute object independently pins DLL after service release");
    if (displayInfo) {
        TF_DISPLAYATTRIBUTE attribute{};
        hr = displayInfo->GetAttributeInfo(&attribute);
        Expect(SUCCEEDED(hr), "display attribute remains valid after service release");
        displayInfo->Release();
        displayInfo = nullptr;
    }
    Expect(canUnload() == S_FALSE,
           "display attribute enumerator independently pins DLL");
    if (displayEnum) {
        ITfDisplayAttributeInfo* enumeratedInfo = nullptr;
        ULONG fetched = 0;
        hr = displayEnum->Next(1, &enumeratedInfo, &fetched);
        Expect(SUCCEEDED(hr) && enumeratedInfo != nullptr && fetched == 1,
               "display attribute enumerator returns its item");
        if (enumeratedInfo) enumeratedInfo->Release();
        displayEnum->Release();
        displayEnum = nullptr;
    }
    Expect(canUnload() == S_OK, "DLL becomes unloadable after final COM object release");

    FreeLibrary(module);
    return failures == 0 ? 0 : 1;
}
