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

// Minimal TSF manager used to exercise ActivateEx/Deactivate without a real
// document. It intentionally implements only the interfaces ActivateEx queries;
// missing optional sinks are reported through E_NOINTERFACE.
class FakeCompartment final : public ITfCompartment {
public:
    LONG m_ref = 1;
    LONG m_value = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_ITfCompartment) {
            *ppv = static_cast<ITfCompartment*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
    ULONG STDMETHODCALLTYPE Release() override { return static_cast<ULONG>(InterlockedDecrement(&m_ref)); }
    HRESULT STDMETHODCALLTYPE SetValue(TfClientId, const VARIANT* value) override {
        if (!value) return E_POINTER;
        if (value->vt != VT_I4) return E_INVALIDARG;
        m_value = value->lVal;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetValue(VARIANT* value) override {
        if (!value) return E_POINTER;
        VariantInit(value);
        value->vt = VT_I4;
        value->lVal = m_value;
        return S_OK;
    }
};

class FakeThreadMgr final : public ITfThreadMgrEx, public ITfCompartmentMgr {
public:
    FakeCompartment m_conversion;
    LONG m_ref = 1;
    DWORD m_activeFlags = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_ITfThreadMgr) {
            *ppv = static_cast<ITfThreadMgr*>(static_cast<ITfThreadMgrEx*>(this));
        } else if (riid == IID_ITfThreadMgrEx) {
            *ppv = static_cast<ITfThreadMgrEx*>(this);
        } else if (riid == IID_ITfCompartmentMgr) {
            *ppv = static_cast<ITfCompartmentMgr*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
    ULONG STDMETHODCALLTYPE Release() override { return static_cast<ULONG>(InterlockedDecrement(&m_ref)); }

    HRESULT STDMETHODCALLTYPE Activate(TfClientId* tid) override { if (tid) *tid = 1; return S_OK; }
    HRESULT STDMETHODCALLTYPE Deactivate() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateDocumentMgr(ITfDocumentMgr** dim) override { if (dim) *dim = nullptr; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumDocumentMgrs(IEnumTfDocumentMgrs** e) override { if (e) *e = nullptr; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFocus(ITfDocumentMgr** dim) override { if (dim) *dim = nullptr; return S_FALSE; }
    HRESULT STDMETHODCALLTYPE SetFocus(ITfDocumentMgr*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AssociateFocus(HWND, ITfDocumentMgr*, ITfDocumentMgr** prev) override { if (prev) *prev = nullptr; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsThreadFocus(BOOL* focused) override { if (focused) *focused = FALSE; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetFunctionProvider(REFCLSID, ITfFunctionProvider** provider) override { if (provider) *provider = nullptr; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFunctionProviders(IEnumTfFunctionProviders** e) override { if (e) *e = nullptr; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetGlobalCompartment(ITfCompartmentMgr** mgr) override { if (mgr) *mgr = nullptr; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ActivateEx(TfClientId* tid, DWORD) override { if (tid) *tid = 1; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetActiveFlags(DWORD* flags) override { if (flags) *flags = m_activeFlags; return S_OK; }

    HRESULT STDMETHODCALLTYPE GetCompartment(REFGUID guid, ITfCompartment** compartment) override {
        if (!compartment) return E_POINTER;
        *compartment = nullptr;
        if (guid != GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION) return E_FAIL;
        m_conversion.AddRef();
        *compartment = &m_conversion;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ClearCompartment(TfClientId, REFGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumCompartments(IEnumGUID** e) override { if (e) *e = nullptr; return E_NOTIMPL; }
};

BOOL CALLBACK FindCandidateWindowProc(HWND hwnd, LPARAM lParam) {
    wchar_t className[64] = {};
    if (GetClassNameW(hwnd, className, ARRAYSIZE(className)) > 0 &&
        wcscmp(className, L"PinyinIMECandidateDLL") == 0) {
        *reinterpret_cast<bool*>(lParam) = true;
        return FALSE;
    }
    return TRUE;
}

bool ThreadHasCandidateWindow() {
    bool found = false;
    EnumThreadWindows(GetCurrentThreadId(), FindCandidateWindowProc,
                      reinterpret_cast<LPARAM>(&found));
    return found;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
#if defined(_M_IX86)
    constexpr wchar_t kDefaultDllName[] = L"PinyinIMETSFx86.dll";
#elif defined(_M_ARM64)
    constexpr wchar_t kDefaultDllName[] = L"PinyinIMETSFarm64.dll";
#else
    constexpr wchar_t kDefaultDllName[] = L"PinyinIMETSFx64.dll";
#endif
    const std::wstring dllPath = argc > 1
        ? std::wstring(argv[1])
        : ModuleDirectory() + L"\\" + kDefaultDllName;
    HMODULE module = LoadLibraryW(dllPath.c_str());
    Expect(module != nullptr, "LoadLibraryW(architecture TSF DLL)");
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

    // ── Activation / UI-less / conversion-mode regression tests ─────────────
    {
        IClassFactory* activationFactory = nullptr;
        hr = getClassObject(
            CLSID_PinyinIME, __uuidof(IClassFactory),
            reinterpret_cast<void**>(&activationFactory));
        Expect(SUCCEEDED(hr) && activationFactory != nullptr,
               "activation test factory created");

        auto activateOne = [&](DWORD flags, DWORD threadFlags, LONG initialMode) {
            FakeThreadMgr manager;
            manager.m_activeFlags = threadFlags;
            manager.m_conversion.m_value = initialMode;

            IUnknown* service = nullptr;
            ITfTextInputProcessorEx* processor = nullptr;
            HRESULT createHr = activationFactory
                ? activationFactory->CreateInstance(
                      nullptr, __uuidof(IUnknown), reinterpret_cast<void**>(&service))
                : E_FAIL;
            Expect(SUCCEEDED(createHr) && service != nullptr,
                   "activation test service created");
            if (service) {
                createHr = service->QueryInterface(
                    __uuidof(ITfTextInputProcessorEx), reinterpret_cast<void**>(&processor));
                Expect(SUCCEEDED(createHr) && processor != nullptr,
                       "activation test service exposes ITfTextInputProcessorEx");
            }

            Expect(!ThreadHasCandidateWindow(),
                   "no candidate window before ActivateEx");
            if (processor) {
                const HRESULT activateHr = processor->ActivateEx(&manager, 7, flags);
                Expect(SUCCEEDED(activateHr), "ActivateEx succeeds with fake TSF manager");
                const bool uiLess = ((flags | threadFlags) & TF_TMAE_UIELEMENTENABLEDONLY) != 0;
                Expect(ThreadHasCandidateWindow() != uiLess,
                       "normal activation creates candidate window and UI-less activation defers it");
                if (!uiLess) {
                    Expect((manager.m_conversion.m_value & TF_CONVERSIONMODE_NATIVE) != 0,
                           "ActivateEx forces native Chinese conversion mode");
                }
                Expect((manager.m_conversion.m_value & TF_CONVERSIONMODE_FULLSHAPE) ==
                           (initialMode & TF_CONVERSIONMODE_FULLSHAPE),
                       "ActivateEx preserves the full-shape bit");
                const HRESULT deactivateHr = processor->Deactivate();
                Expect(SUCCEEDED(deactivateHr), "Deactivate succeeds");
                Expect(!ThreadHasCandidateWindow(),
                       "Deactivate destroys the candidate window");
                processor->Release();
            }
            if (service) service->Release();
        };

        activateOne(0, 0, TF_CONVERSIONMODE_FULLSHAPE);
        activateOne(TF_TMAE_UIELEMENTENABLEDONLY, 0, 0);
        activateOne(0, TF_TMAE_UIELEMENTENABLEDONLY, 0);

        if (activationFactory) activationFactory->Release();
        Expect(canUnload() == S_OK,
               "DLL becomes unloadable after activation regression services release");
    }

    FreeLibrary(module);
    return failures == 0 ? 0 : 1;
}
