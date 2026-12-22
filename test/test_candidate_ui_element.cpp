// test/test_candidate_ui_element.cpp — standalone tests for CandidateUIElement.
#include "../dll/candidate_ui_element.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>

LONG g_cDllRef = 0;

namespace {

int g_failures = 0;

#define EXPECT(condition, message)                              \
    do {                                                        \
        if (!(condition)) {                                     \
            std::fprintf(stderr, "FAIL: %s\n", (message));      \
            ++g_failures;                                       \
        }                                                       \
    } while (false)

bool BstrEquals(BSTR value, const wchar_t* expected) {
    if (!value || !expected) {
        return value == nullptr && expected == nullptr;
    }
    return std::wcscmp(value, expected) == 0;
}

bool GuidsEqual(const GUID& lhs, const GUID& rhs) {
    return lhs.Data1 == rhs.Data1 &&
           lhs.Data2 == rhs.Data2 &&
           lhs.Data3 == rhs.Data3 &&
           std::memcmp(lhs.Data4, rhs.Data4, sizeof(lhs.Data4)) == 0;
}

class FakeDocumentMgr final : public ITfDocumentMgr {
public:
    FakeDocumentMgr(int& liveCount, int& refCount)
        : m_liveCount(liveCount), m_refCount(refCount) {
        ++m_liveCount;
        m_refCount = 1;
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) {
            return E_POINTER;
        }
        *ppvObject = nullptr;
        if (riid == IID_IUnknown || riid == IID_ITfDocumentMgr) {
            *ppvObject = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        ++m_refCount;
        return static_cast<ULONG>(m_refCount);
    }

    STDMETHODIMP_(ULONG) Release() override {
        --m_refCount;
        if (m_refCount == 0) {
            --m_liveCount;
            delete this;
            return 0;
        }
        return static_cast<ULONG>(m_refCount);
    }

    STDMETHODIMP CreateContext(
        TfClientId, DWORD, IUnknown*, ITfContext** ppic, TfEditCookie*) override {
        if (ppic) {
            *ppic = nullptr;
        }
        return E_NOTIMPL;
    }

    STDMETHODIMP Push(ITfContext*) override { return E_NOTIMPL; }
    STDMETHODIMP Pop(DWORD) override { return E_NOTIMPL; }

    STDMETHODIMP GetTop(ITfContext** ppic) override {
        if (ppic) {
            *ppic = nullptr;
        }
        return E_NOTIMPL;
    }

    STDMETHODIMP GetBase(ITfContext** ppic) override {
        if (ppic) {
            *ppic = nullptr;
        }
        return E_NOTIMPL;
    }

    STDMETHODIMP EnumContexts(IEnumTfContexts** ppEnum) override {
        if (ppEnum) {
            *ppEnum = nullptr;
        }
        return E_NOTIMPL;
    }

private:
    int& m_liveCount;
    int& m_refCount;
};

void TestIdentityAndLifetime(CandidateUIElement* element) {
    EXPECT(g_cDllRef == 1, "constructing the element must pin the DLL");

    IUnknown* unknown = nullptr;
    EXPECT(SUCCEEDED(element->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&unknown))) &&
               unknown != nullptr,
           "QueryInterface must expose IUnknown");
    if (unknown) {
        unknown->Release();
    }

    ITfUIElement* uiElement = nullptr;
    EXPECT(SUCCEEDED(element->QueryInterface(
                   IID_ITfUIElement, reinterpret_cast<void**>(&uiElement))) &&
               uiElement != nullptr,
           "QueryInterface must expose ITfUIElement");
    if (uiElement) {
        uiElement->Release();
    }

    ITfCandidateListUIElement* candidateList = nullptr;
    EXPECT(SUCCEEDED(element->QueryInterface(
                   IID_ITfCandidateListUIElement, reinterpret_cast<void**>(&candidateList))) &&
               candidateList != nullptr,
           "QueryInterface must expose ITfCandidateListUIElement");
    if (candidateList) {
        candidateList->Release();
    }

    void* unsupported = reinterpret_cast<void*>(static_cast<uintptr_t>(0x1));
    EXPECT(element->QueryInterface(IID_IDispatch, &unsupported) == E_NOINTERFACE &&
               unsupported == nullptr,
           "QueryInterface must reject unsupported interfaces and clear the output");
    EXPECT(element->QueryInterface(IID_IUnknown, nullptr) == E_POINTER,
           "QueryInterface must reject a null output pointer");

    BSTR description = nullptr;
    EXPECT(element->GetDescription(&description) == S_OK &&
               BstrEquals(description, L"PinyinIME Candidates"),
           "GetDescription must return the stable candidate description");
    SysFreeString(description);
    EXPECT(element->GetDescription(nullptr) == E_POINTER,
           "GetDescription must reject a null output pointer");

    GUID first = {};
    GUID second = {};
    EXPECT(element->GetGUID(&first) == S_OK &&
               element->GetGUID(&second) == S_OK &&
               GuidsEqual(first, second) &&
               GuidsEqual(first, GUID_PinyinCandidateUIElement),
           "GetGUID must return the stable candidate element GUID");
    EXPECT(element->GetGUID(nullptr) == E_POINTER,
           "GetGUID must reject a null output pointer");
}

void TestShowStateAndCallback(CandidateUIElement* element) {
    BOOL shown = TRUE;
    EXPECT(element->IsShown(&shown) == S_OK && !shown,
           "new candidates element must initially be hidden");
    EXPECT(element->IsShown(nullptr) == E_POINTER,
           "IsShown must reject a null output pointer");

    int callbackCalls = 0;
    bool lastShow = false;
    element->SetShowCallback([&](bool show) {
        ++callbackCalls;
        lastShow = show;
    });

    EXPECT(element->Show(TRUE) == S_OK && callbackCalls == 1 && lastShow,
           "Show(TRUE) must update state and notify the copied callback");
    EXPECT(element->IsShown(&shown) == S_OK && shown,
           "IsShown must report the value passed to Show(TRUE)");

    EXPECT(element->Show(FALSE) == S_OK && callbackCalls == 2 && !lastShow,
           "Show(FALSE) must update state and notify the copied callback");
    EXPECT(element->IsShown(&shown) == S_OK && !shown,
           "IsShown must report the value passed to Show(FALSE)");

    element->SetShowCallback([](bool) { throw 1; });
    EXPECT(element->Show(TRUE) == E_FAIL,
           "exceptions from a show callback must not cross the COM boundary");

    element->Clear();
    const int callsAfterClear = callbackCalls;
    EXPECT(element->Show(FALSE) == S_OK && callbackCalls == callsAfterClear,
           "Clear must detach the show callback");
}

void TestSnapshotAndGetters(CandidateUIElement* element) {
    const std::vector<std::wstring> candidates = {
        L"alpha", L"beta", L"gamma", L"delta", L"epsilon"};
    element->UpdateSnapshot(candidates, {0, 2, 4}, 3, 1, nullptr);

    DWORD flags = 0;
    EXPECT(element->GetUpdatedFlags(&flags) == S_OK &&
               flags == CandidateUIElement::kAllUpdatedFlags,
           "first automatic snapshot must advertise all TF_CLUIE flags");
    EXPECT(element->GetUpdatedFlags(nullptr) == E_POINTER,
           "GetUpdatedFlags must reject a null output pointer");

    UINT count = 0;
    EXPECT(element->GetCount(&count) == S_OK && count == 5,
           "GetCount must reflect the snapshot candidate count");
    EXPECT(element->GetCount(nullptr) == E_POINTER,
           "GetCount must reject a null output pointer");

    BSTR text = nullptr;
    EXPECT(element->GetString(0, &text) == S_OK && BstrEquals(text, L"alpha"),
           "GetString must return candidate zero");
    SysFreeString(text);
    text = nullptr;
    EXPECT(element->GetString(4, &text) == S_OK && BstrEquals(text, L"epsilon"),
           "GetString must return candidates across pages");
    SysFreeString(text);
    text = nullptr;
    EXPECT(element->GetString(5, &text) == E_INVALIDARG && text == nullptr,
           "GetString must reject an out-of-range index");
    EXPECT(element->GetString(0, nullptr) == E_POINTER,
           "GetString must reject a null BSTR output pointer");

    UINT selection = 0;
    EXPECT(element->GetSelection(&selection) == S_OK && selection == 3,
           "GetSelection must expose the global candidate index");
    EXPECT(element->GetSelection(nullptr) == E_POINTER,
           "GetSelection must reject a null output pointer");

    element->UpdateSnapshot(candidates, {0, 2, 4}, 4, 1, nullptr);
    EXPECT(element->GetUpdatedFlags(&flags) == S_OK &&
               flags == TF_CLUIE_SELECTION,
           "automatic snapshot flags must report only changed selection");
    EXPECT(element->GetSelection(&selection) == S_OK && selection == 4,
           "GetSelection must follow snapshot updates");

    std::vector<std::wstring> updatedCandidates = candidates;
    updatedCandidates[4] = L"zeta";
    element->UpdateSnapshot(updatedCandidates, {0, 2, 4}, 4, 1, nullptr);
    EXPECT(element->GetUpdatedFlags(&flags) == S_OK &&
               flags == TF_CLUIE_STRING,
           "automatic snapshot flags must report changed strings");
    text = nullptr;
    EXPECT(element->GetString(4, &text) == S_OK && BstrEquals(text, L"zeta"),
           "GetString must observe the replaced snapshot string");
    SysFreeString(text);

    element->UpdateSnapshot(
        updatedCandidates, {0, 2, 4}, 1, 0, nullptr, TF_CLUIE_SELECTION);
    EXPECT(element->GetUpdatedFlags(&flags) == S_OK &&
               flags == TF_CLUIE_SELECTION,
           "explicit updated flags must override automatic flag calculation");
    EXPECT(element->GetSelection(&selection) == S_OK && selection == 1,
           "explicit-flag snapshot must still update selection");
    UINT currentPage = 0;
    EXPECT(element->GetCurrentPage(&currentPage) == S_OK && currentPage == 0,
           "GetCurrentPage must reflect the snapshot current page");
    EXPECT(element->GetCurrentPage(nullptr) == E_POINTER,
           "GetCurrentPage must reject a null output pointer");

    element->UpdateSnapshot(
        updatedCandidates, {0, 2, 4}, CandidateUIElement::kNoSelection, 0, nullptr);
    selection = 999;
    EXPECT(element->GetSelection(&selection) == S_FALSE,
           "GetSelection must return S_FALSE when no candidate is selected");

    element->UpdateSnapshot(updatedCandidates, {0, 2, 4}, 99, 0, nullptr);
    EXPECT(element->GetSelection(&selection) == S_FALSE,
           "GetSelection must return S_FALSE for an out-of-range selection");
}

void TestPaging(CandidateUIElement* element) {
    UINT pageCount = 0;
    EXPECT(element->GetPageIndex(nullptr, 0, &pageCount) == S_OK && pageCount == 3,
           "GetPageIndex(NULL) must report the page count");
    EXPECT(element->GetPageIndex(nullptr, 0, nullptr) == E_POINTER,
           "GetPageIndex must reject a null page-count output");

    UINT shortBuffer[2] = {0xFEEDu, 0xBEEFu};
    pageCount = 0;
    EXPECT(element->GetPageIndex(shortBuffer, 2, &pageCount) == S_FALSE &&
               pageCount == 3 &&
               shortBuffer[0] == 0 &&
               shortBuffer[1] == 2,
           "GetPageIndex must fill available entries and return S_FALSE when too small");

    UINT fullBuffer[3] = {0xFEEDu, 0xBEEFu, 0xCAFEu};
    pageCount = 0;
    EXPECT(element->GetPageIndex(fullBuffer, 3, &pageCount) == S_OK &&
               pageCount == 3 &&
               fullBuffer[0] == 0 &&
               fullBuffer[1] == 2 &&
               fullBuffer[2] == 4,
           "GetPageIndex must return all page starts when the buffer is large enough");

    UINT hostPages[2] = {0, 3};
    element->UpdateSnapshot(
        {L"a", L"b", L"c", L"d", L"e"}, {0, 2, 4}, 2, 1, nullptr);
    UINT currentPage = 99;
    EXPECT(element->GetCurrentPage(&currentPage) == S_OK && currentPage == 1,
           "GetCurrentPage must use the provided page starts and selection");
    EXPECT(element->SetPageIndex(hostPages, 2) == S_OK,
           "SetPageIndex must accept host-supplied page starts");
    currentPage = 99;
    EXPECT(element->GetCurrentPage(&currentPage) == S_OK && currentPage == 0,
           "SetPageIndex must recalculate the current page from host page starts");
    pageCount = 0;
    EXPECT(element->GetPageIndex(nullptr, 0, &pageCount) == S_OK && pageCount == 2,
           "SetPageIndex must replace the stored page index array");
    UINT storedPages[2] = {0xFEEDu, 0xBEEFu};
    EXPECT(element->GetPageIndex(storedPages, 2, &pageCount) == S_OK &&
               storedPages[0] == 0 &&
               storedPages[1] == 3,
           "GetPageIndex must return the host-supplied page starts");

    EXPECT(element->SetPageIndex(nullptr, 1) == E_POINTER,
           "SetPageIndex must reject a null array with a non-zero count");
    EXPECT(element->SetPageIndex(nullptr, 0) == S_OK,
           "SetPageIndex must allow clearing the page index array");
    pageCount = 99;
    EXPECT(element->GetPageIndex(nullptr, 0, &pageCount) == S_OK && pageCount == 0,
           "SetPageIndex(NULL, 0) must clear the page index array");
}

void TestDocumentManagerAndClear(CandidateUIElement* element) {
    ITfDocumentMgr* returned = reinterpret_cast<ITfDocumentMgr*>(
        static_cast<uintptr_t>(0x1));
    EXPECT(element->GetDocumentMgr(&returned) == E_NOTIMPL && returned == nullptr,
           "GetDocumentMgr must return E_NOTIMPL and null when no manager is stored");
    EXPECT(element->GetDocumentMgr(nullptr) == E_POINTER,
           "GetDocumentMgr must reject a null output pointer");

    int liveCount = 0;
    int refCount = 0;
    auto* documentManager = new FakeDocumentMgr(liveCount, refCount);
    EXPECT(liveCount == 1 && refCount == 1,
           "fake document manager must start with one live owner");

    element->UpdateSnapshot({L"one"}, {0}, 0, 0, documentManager);
    EXPECT(refCount == 2,
           "UpdateSnapshot must AddRef a non-null document manager");
    documentManager->Release();
    EXPECT(liveCount == 1 && refCount == 1,
           "candidate element must hold one document manager reference");

    returned = nullptr;
    EXPECT(element->GetDocumentMgr(&returned) == S_OK && returned == documentManager,
           "GetDocumentMgr must return the stored manager");
    EXPECT(refCount == 2,
           "GetDocumentMgr must AddRef the returned document manager");
    returned->Release();
    EXPECT(refCount == 1,
           "releasing the returned document manager must drop only that reference");

    element->UpdateSnapshot({L"one"}, {0}, 0, 0, nullptr);
    EXPECT(liveCount == 0 && refCount == 0,
           "replacing the document manager with null must release the old manager");

    auto* secondManager = new FakeDocumentMgr(liveCount, refCount);
    element->UpdateSnapshot({L"one", L"two"}, {0, 1}, 1, 0, secondManager);
    secondManager->Release();
    EXPECT(liveCount == 1 && refCount == 1,
           "second document manager must be held only by the element");

    int callbackCalls = 0;
    element->SetShowCallback([&](bool) { ++callbackCalls; });
    element->Show(TRUE);
    EXPECT(callbackCalls == 1, "callback must be active before Clear");

    element->Clear();
    EXPECT(liveCount == 0 && refCount == 0,
           "Clear must release the owned document manager");
    const int callsAfterClear = callbackCalls;
    element->Show(FALSE);
    EXPECT(callbackCalls == callsAfterClear,
           "Clear must detach the callback");

    UINT count = 99;
    EXPECT(element->GetCount(&count) == S_OK && count == 0,
           "Clear must empty the candidate list");
    UINT pageCount = 99;
    EXPECT(element->GetPageIndex(nullptr, 0, &pageCount) == S_OK && pageCount == 0,
           "Clear must empty the page list");
    UINT selection = 99;
    EXPECT(element->GetSelection(&selection) == S_FALSE,
           "Clear must remove selection");
    UINT currentPage = 99;
    EXPECT(element->GetCurrentPage(&currentPage) == S_OK && currentPage == 0,
           "Clear must reset the current page");
    DWORD flags = 99;
    EXPECT(element->GetUpdatedFlags(&flags) == S_OK && flags == 0,
           "Clear must reset updated flags");
    BOOL shown = TRUE;
    EXPECT(element->IsShown(&shown) == S_OK && !shown,
           "Clear must reset shown state");
}

void TestShutdown(CandidateUIElement* element) {
    int liveCount = 0;
    int refCount = 0;
    auto* documentManager = new FakeDocumentMgr(liveCount, refCount);
    element->UpdateSnapshot({L"x"}, {0}, 0, 0, documentManager);
    documentManager->Release();

    int callbackCalls = 0;
    element->SetShowCallback([&](bool) { ++callbackCalls; });
    element->Show(TRUE);
    EXPECT(callbackCalls == 1,
           "show callback must still work before Shutdown");

    element->Shutdown();
    EXPECT(liveCount == 0 && refCount == 0,
           "Shutdown must release the owned document manager");
    const int callsAfterShutdown = callbackCalls;
    element->Show(FALSE);
    EXPECT(callbackCalls == callsAfterShutdown,
           "Shutdown must clear the show callback");

    UINT count = 99;
    EXPECT(element->GetCount(&count) == S_OK && count == 0,
           "Shutdown must clear candidate data");
}

}  // namespace

int main() {
    EXPECT(g_cDllRef == 0, "DLL lifetime counter must start at zero");

    auto* element = new CandidateUIElement();
    TestIdentityAndLifetime(element);
    TestShowStateAndCallback(element);
    TestSnapshotAndGetters(element);
    TestPaging(element);
    TestDocumentManagerAndClear(element);
    TestShutdown(element);

    element->Release();
    EXPECT(g_cDllRef == 0,
           "releasing the final candidate element must release the DLL pin");

    if (g_failures == 0) {
        std::puts("CandidateUIElement tests passed");
    }
    return g_failures == 0 ? 0 : 1;
}
