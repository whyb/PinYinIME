// dll/candidate_ui_element.h — standalone TSF candidate list UI element data object.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include <windows.h>
#include <msctf.h>
#include <oleauto.h>

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// Defined in dll_main.cpp for the DLL. Standalone tests provide their own definition.
extern LONG g_cDllRef;

// Stable identity for PinyinIME's ITfCandidateListUIElement implementation.
// {6F1A4C7E-92B8-4D31-A5E9-9C0D4B7F2A63}
inline constexpr GUID GUID_PinyinCandidateUIElement = {
    0x6F1A4C7E,
    0x92B8,
    0x4D31,
    {0xA5, 0xE9, 0x9C, 0x0D, 0x4B, 0x7F, 0x2A, 0x63}};

// A reference-counted, thread-safe snapshot of candidate data for TSF UI-less hosts.
// The class has no dependency on PinyinEngine, CandidateWindow, or CPinyinTextService;
// the owning text service supplies all candidate strings and page metadata.
class CandidateUIElement final : public ITfCandidateListUIElement {
public:
    static constexpr UINT kNoSelection = static_cast<UINT>(-1);
    static constexpr DWORD kAllUpdatedFlags =
        TF_CLUIE_DOCUMENTMGR |
        TF_CLUIE_COUNT |
        TF_CLUIE_SELECTION |
        TF_CLUIE_STRING |
        TF_CLUIE_PAGEINDEX |
        TF_CLUIE_CURRENTPAGE;

    CandidateUIElement();
    ~CandidateUIElement();

    CandidateUIElement(const CandidateUIElement&) = delete;
    CandidateUIElement& operator=(const CandidateUIElement&) = delete;

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppvObject) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // ITfUIElement
    STDMETHODIMP GetDescription(BSTR* pbstrDescription) override;
    STDMETHODIMP GetGUID(GUID* pguid) override;
    STDMETHODIMP Show(BOOL bShow) override;
    STDMETHODIMP IsShown(BOOL* pbShow) override;

    // ITfCandidateListUIElement
    STDMETHODIMP GetUpdatedFlags(DWORD* pdwFlags) override;
    STDMETHODIMP GetDocumentMgr(ITfDocumentMgr** ppdim) override;
    STDMETHODIMP GetCount(UINT* puCount) override;
    STDMETHODIMP GetSelection(UINT* puIndex) override;
    STDMETHODIMP GetString(UINT uIndex, BSTR* pstr) override;
    STDMETHODIMP GetPageIndex(UINT* pIndex, UINT uSize, UINT* puPageCnt) override;
    STDMETHODIMP SetPageIndex(UINT* pIndex, UINT uPageCnt) override;
    STDMETHODIMP GetCurrentPage(UINT* puPage) override;

    // Atomically replaces the candidate/page snapshot. `documentManager` is borrowed
    // and AddRef'd when non-null. `selection` is a global candidate index; use
    // kNoSelection when there is no selection. When `updatedFlags` is omitted, the
    // first snapshot advertises all TF_CLUIE_* bits and later snapshots advertise
    // only fields that changed.
    void UpdateSnapshot(
        std::vector<std::wstring> candidates,
        std::vector<UINT> pageIndexes,
        UINT selection,
        UINT currentPage,
        ITfDocumentMgr* documentManager = nullptr,
        std::optional<DWORD> updatedFlags = std::nullopt);

    // Optional callback invoked after Show() updates the visible state. The callback
    // is copied under the lock and invoked without holding the mutex.
    void SetShowCallback(std::function<void(bool)> callback);

    // Clears snapshot data, releases the document manager, and detaches the callback.
    // The object remains reusable for a later snapshot.
    void Clear();

    // Final teardown helper for the text service. Currently equivalent to Clear().
    void Shutdown();

private:
    mutable std::mutex m_mutex;
    std::vector<std::wstring> m_candidates;
    std::vector<UINT> m_pageIndexes;
    UINT m_selection = kNoSelection;
    UINT m_currentPage = 0;
    ITfDocumentMgr* m_documentManager = nullptr;
    DWORD m_updatedFlags = 0;
    BOOL m_shown = FALSE;
    bool m_hasSnapshot = false;
    std::function<void(bool)> m_showCallback;
    LONG m_cRef;
};
