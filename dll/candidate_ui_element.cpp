// dll/candidate_ui_element.cpp — standalone TSF candidate list UI element data object.
#include "candidate_ui_element.h"

#include <utility>

CandidateUIElement::CandidateUIElement() : m_cRef(1) {
    InterlockedIncrement(&g_cDllRef);
}

CandidateUIElement::~CandidateUIElement() {
    Clear();
}

STDMETHODIMP CandidateUIElement::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) {
        return E_POINTER;
    }
    *ppvObject = nullptr;

    if (riid == IID_IUnknown) {
        *ppvObject = static_cast<IUnknown*>(static_cast<ITfUIElement*>(this));
    } else if (riid == IID_ITfUIElement) {
        *ppvObject = static_cast<ITfUIElement*>(this);
    } else if (riid == IID_ITfCandidateListUIElement) {
        *ppvObject = static_cast<ITfCandidateListUIElement*>(this);
    } else {
        return E_NOINTERFACE;
    }

    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) CandidateUIElement::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&m_cRef));
}

STDMETHODIMP_(ULONG) CandidateUIElement::Release() {
    const LONG remaining = InterlockedDecrement(&m_cRef);
    if (remaining == 0) {
        delete this;
        InterlockedDecrement(&g_cDllRef);
    }
    return static_cast<ULONG>(remaining);
}

STDMETHODIMP CandidateUIElement::GetDescription(BSTR* pbstrDescription) {
    if (!pbstrDescription) {
        return E_POINTER;
    }
    *pbstrDescription = SysAllocString(L"PinyinIME Candidates");
    return *pbstrDescription ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP CandidateUIElement::GetGUID(GUID* pguid) {
    if (!pguid) {
        return E_POINTER;
    }
    *pguid = GUID_PinyinCandidateUIElement;
    return S_OK;
}

STDMETHODIMP CandidateUIElement::Show(BOOL bShow) {
    std::function<void(bool)> callback;
    const bool show = bShow != FALSE;

    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_shown = show ? TRUE : FALSE;
        callback = m_showCallback;
    } catch (...) {
        return E_FAIL;
    }

    if (!callback) {
        return S_OK;
    }

    try {
        callback(show);
    } catch (...) {
        return E_FAIL;
    }
    return S_OK;
}

STDMETHODIMP CandidateUIElement::IsShown(BOOL* pbShow) {
    if (!pbShow) {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pbShow = m_shown;
    return S_OK;
}

STDMETHODIMP CandidateUIElement::GetUpdatedFlags(DWORD* pdwFlags) {
    if (!pdwFlags) {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pdwFlags = m_updatedFlags;
    return S_OK;
}

STDMETHODIMP CandidateUIElement::GetDocumentMgr(ITfDocumentMgr** ppdim) {
    if (!ppdim) {
        return E_POINTER;
    }
    *ppdim = nullptr;

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_documentManager) {
        // Documented failure for a missing target document (some CUAS hosts
        // query this before focus has been fully propagated).
        return E_FAIL;
    }
    m_documentManager->AddRef();
    *ppdim = m_documentManager;
    return S_OK;
}

STDMETHODIMP CandidateUIElement::GetCount(UINT* puCount) {
    if (!puCount) {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *puCount = static_cast<UINT>(m_candidates.size());
    return S_OK;
}

STDMETHODIMP CandidateUIElement::GetSelection(UINT* puIndex) {
    if (!puIndex) {
        return E_POINTER;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_selection == kNoSelection ||
        static_cast<size_t>(m_selection) >= m_candidates.size()) {
        *puIndex = 0;
        return S_FALSE;
    }
    *puIndex = m_selection;
    return S_OK;
}

STDMETHODIMP CandidateUIElement::GetString(UINT uIndex, BSTR* pstr) {
    if (!pstr) {
        return E_POINTER;
    }
    *pstr = nullptr;

    std::wstring value;
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (static_cast<size_t>(uIndex) >= m_candidates.size()) {
            return E_INVALIDARG;
        }
        value = m_candidates[uIndex];
    } catch (...) {
        return E_OUTOFMEMORY;
    }

    BSTR result = SysAllocStringLen(value.c_str(), static_cast<UINT>(value.size()));
    if (!result) {
        return E_OUTOFMEMORY;
    }
    *pstr = result;
    return S_OK;
}

STDMETHODIMP CandidateUIElement::GetPageIndex(UINT* pIndex, UINT uSize, UINT* puPageCnt) {
    if (!puPageCnt) {
        return E_POINTER;
    }

    std::vector<UINT> pageIndexes;
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        pageIndexes = m_pageIndexes;
    } catch (...) {
        return E_OUTOFMEMORY;
    }

    const UINT total = static_cast<UINT>(pageIndexes.size());
    *puPageCnt = total;

    if (!pIndex) {
        return S_OK;
    }

    const UINT copyCount = uSize < total ? uSize : total;
    for (UINT i = 0; i < copyCount; ++i) {
        pIndex[i] = pageIndexes[i];
    }
    return uSize < total ? S_FALSE : S_OK;
}

STDMETHODIMP CandidateUIElement::SetPageIndex(UINT* pIndex, UINT uPageCnt) {
    if (uPageCnt > 0 && !pIndex) {
        return E_POINTER;
    }

    std::vector<UINT> pageIndexes;
    try {
        if (uPageCnt > 0) {
            pageIndexes.assign(pIndex, pIndex + uPageCnt);
        }
    } catch (...) {
        return E_OUTOFMEMORY;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_pageIndexes = std::move(pageIndexes);
    if (!m_pageIndexes.empty() && m_selection != kNoSelection) {
        UINT page = 0;
        for (UINT i = 1; i < m_pageIndexes.size(); ++i) {
            if (m_pageIndexes[i] > m_selection) break;
            page = i;
        }
        m_currentPage = page;
    } else if (m_pageIndexes.empty()) {
        m_currentPage = 0;
    }
    m_updatedFlags |= TF_CLUIE_PAGEINDEX | TF_CLUIE_CURRENTPAGE;
    return S_OK;
}

STDMETHODIMP CandidateUIElement::GetCurrentPage(UINT* puPage) {
    if (!puPage) {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_pageIndexes.empty() && m_selection != kNoSelection) {
        UINT page = 0;
        for (UINT i = 1; i < m_pageIndexes.size(); ++i) {
            if (m_pageIndexes[i] > m_selection) break;
            page = i;
        }
        *puPage = page;
    } else {
        *puPage = m_pageIndexes.empty() ? 0 : m_currentPage;
    }
    return S_OK;
}

void CandidateUIElement::UpdateSnapshot(
    std::vector<std::wstring> candidates,
    std::vector<UINT> pageIndexes,
    UINT selection,
    UINT currentPage,
    ITfDocumentMgr* documentManager,
    std::optional<DWORD> updatedFlags) {
    if (documentManager) {
        documentManager->AddRef();
    }

    const UINT normalizedSelection =
        static_cast<size_t>(selection) < candidates.size() ? selection : kNoSelection;

    ITfDocumentMgr* previousDocumentManager = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        DWORD effectiveFlags = updatedFlags.value_or(0);
        if (!updatedFlags.has_value()) {
            if (!m_hasSnapshot) {
                effectiveFlags = kAllUpdatedFlags;
            } else {
                effectiveFlags = 0;
                if (m_documentManager != documentManager) {
                    effectiveFlags |= TF_CLUIE_DOCUMENTMGR;
                }
                if (m_candidates.size() != candidates.size()) {
                    effectiveFlags |= TF_CLUIE_COUNT;
                }
                if (m_candidates != candidates) {
                    effectiveFlags |= TF_CLUIE_STRING;
                }
                if (m_selection != normalizedSelection) {
                    effectiveFlags |= TF_CLUIE_SELECTION;
                }
                if (m_pageIndexes != pageIndexes) {
                    effectiveFlags |= TF_CLUIE_PAGEINDEX;
                }
                if (m_currentPage != currentPage) {
                    effectiveFlags |= TF_CLUIE_CURRENTPAGE;
                }
            }
        }

        previousDocumentManager = m_documentManager;
        m_documentManager = documentManager;
        m_candidates = std::move(candidates);
        m_pageIndexes = std::move(pageIndexes);
        m_selection = normalizedSelection;
        m_currentPage = currentPage;
        m_updatedFlags = effectiveFlags;
        m_hasSnapshot = true;
    }

    if (previousDocumentManager) {
        previousDocumentManager->Release();
    }
}

void CandidateUIElement::SetShowCallback(std::function<void(bool)> callback) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_showCallback = std::move(callback);
}

void CandidateUIElement::Clear() {
    ITfDocumentMgr* documentManager = nullptr;
    std::function<void(bool)> callback;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        documentManager = m_documentManager;
        m_documentManager = nullptr;
        callback = std::move(m_showCallback);
        m_showCallback = nullptr;

        m_candidates.clear();
        m_pageIndexes.clear();
        m_selection = kNoSelection;
        m_currentPage = 0;
        m_updatedFlags = 0;
        m_shown = FALSE;
        m_hasSnapshot = false;
    }

    if (documentManager) {
        documentManager->Release();
    }
}

void CandidateUIElement::Shutdown() {
    Clear();
}
