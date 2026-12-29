// dll/text_service.h — CPinyinTextService 声明
// 实现 TSF 文本服务接口
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
// windows.h may already have been included by the translation unit before
// NOMINMAX was defined.  Remove its function-like macros before including
// shared headers that use std::min/std::max.
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif
#include <windows.h>
#include <msctf.h>
#include <ctfutb.h>
#include <ctffunc.h>
#include <gdiplus.h>
#include <string>
#include <vector>
#include <algorithm>
#include <unordered_set>
#include "../shared/pinyin_settings.h"
#include "../shared/tsf_guids.h"
#include "pinyin_engine.h"
#include "candidate_window.h"
#include "candidate_ui_element.h"
#include "composition_controller.h"
#include "opencc_converter.h"
#include "smart_candidate_decorator.h"
#include "symbols_v_repository.h"

// ==================== 前向声明 ====================
class CPinyinTextService;

// COM objects exported by this DLL must pin the module while they are alive.
extern LONG g_cDllRef;

// ==================== Display Attribute GUID ====================
// {C3D4E5F6-A1B2-8901-CDEF-1234567890AB}
static const GUID GUID_PinyinDisplayAttribute =
    { 0xC3D4E5F6, 0xA1B2, 0x8901, { 0xCD, 0xEF, 0x12, 0x34, 0x56, 0x78, 0x90, 0xAB } };

// ==================== Display Attribute Info ====================
class CPinyinDisplayAttributeInfo : public ITfDisplayAttributeInfo {
private:
    LONG m_cRef;
    PinyinSettings m_settings;  // 独立快照，TSF 可继续持有本对象

public:
    CPinyinDisplayAttributeInfo(const PinyinSettings& settings)
        : m_cRef(1), m_settings(settings) {
        InterlockedIncrement(&g_cDllRef);
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_ITfDisplayAttributeInfo) {
            *ppv = static_cast<ITfDisplayAttributeInfo*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_cRef); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG c = InterlockedDecrement(&m_cRef);
        if (c == 0) {
            delete this;
            InterlockedDecrement(&g_cDllRef);
        }
        return c;
    }

    // ITfDisplayAttributeInfo
    STDMETHODIMP GetGUID(GUID* pGuid) override {
        if (!pGuid) return E_POINTER;
        *pGuid = GUID_PinyinDisplayAttribute;
        return S_OK;
    }
    STDMETHODIMP GetDescription(BSTR* pbstrDesc) override {
        if (!pbstrDesc) return E_POINTER;
        *pbstrDesc = SysAllocString(L"极简拼音输入法组合");
        return S_OK;
    }
    STDMETHODIMP GetAttributeInfo(TF_DISPLAYATTRIBUTE* pAttr) override {
        if (!pAttr) return E_POINTER;
        const COLORREF inputC =
            pinyin_theme::ResolveCandidatePalette(m_settings).accent;
        pAttr->crText.type = TF_CT_COLORREF;
        pAttr->crText.cr = inputC;
        pAttr->crBk.type = TF_CT_NONE;
        pAttr->crBk.cr = 0;
        pAttr->lsStyle = TF_LS_DASH;      // 虚线下划线
        pAttr->fBoldLine = FALSE;
        pAttr->crLine.type = TF_CT_COLORREF;
        pAttr->crLine.cr = inputC;
        pAttr->bAttr = TF_ATTR_INPUT;
        return S_OK;
    }
    STDMETHODIMP SetAttributeInfo(const TF_DISPLAYATTRIBUTE* /*pAttr*/) override { return S_OK; }
    STDMETHODIMP Reset() override { return S_OK; }
};

// ==================== Display Attribute Enumerator ====================
class CPinyinDisplayAttributeEnum : public IEnumTfDisplayAttributeInfo {
private:
    LONG m_cRef;
    ULONG m_index;
    CPinyinDisplayAttributeInfo* m_pInfo;

public:
    CPinyinDisplayAttributeEnum(CPinyinDisplayAttributeInfo* pInfo)
        : m_cRef(1), m_index(0), m_pInfo(pInfo) {
        InterlockedIncrement(&g_cDllRef);
        if (m_pInfo) m_pInfo->AddRef();
    }
    ~CPinyinDisplayAttributeEnum() {
        if (m_pInfo) m_pInfo->Release();
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IEnumTfDisplayAttributeInfo) {
            *ppv = static_cast<IEnumTfDisplayAttributeInfo*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_cRef); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG c = InterlockedDecrement(&m_cRef);
        if (c == 0) {
            delete this;
            InterlockedDecrement(&g_cDllRef);
        }
        return c;
    }

    STDMETHODIMP Clone(IEnumTfDisplayAttributeInfo** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        auto* pClone = new (std::nothrow) CPinyinDisplayAttributeEnum(m_pInfo);
        if (!pClone) return E_OUTOFMEMORY;
        pClone->m_index = m_index;
        *ppEnum = pClone;
        return S_OK;
    }
    STDMETHODIMP Next(ULONG ulCount, ITfDisplayAttributeInfo** rgInfo, ULONG* pcFetched) override {
        if (!rgInfo) return E_POINTER;
        if (pcFetched) *pcFetched = 0;
        if (ulCount == 0) return S_OK;
        if (m_index >= 1) return S_FALSE;  // 只有一项
        rgInfo[0] = m_pInfo;
        m_pInfo->AddRef();
        m_index++;
        if (pcFetched) *pcFetched = 1;
        return (ulCount == 1) ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override { m_index = 0; return S_OK; }
    STDMETHODIMP Skip(ULONG ulCount) override {
        m_index += ulCount;
        return S_OK;
    }
};

// ==================== Edit Session (文本提交) ====================
// 注意: ITfEditSession 作为独立对象使用 RequestEditSession
class CPinyinEditSession : public ITfEditSession {
private:
    LONG m_cRef;
    CPinyinTextService* m_pService;
    ITfContext* m_targetContext;
    int m_requestedAction;
    CommitPlan m_partialPlan;

public:
    explicit CPinyinEditSession(CPinyinTextService* pService, ITfContext* targetContext = nullptr);
    ~CPinyinEditSession();

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_cRef); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG c = InterlockedDecrement(&m_cRef);
        if (c == 0) {
            delete this;
            InterlockedDecrement(&g_cDllRef);
        }
        return c;
    }
    STDMETHODIMP DoEditSession(TfEditCookie ec) override;
};

// ==================== Shift 中英文切换状态机 ====================
struct ShiftToggleState
{
    bool shiftDown = false;
    bool modifierUsed = false;
    DWORD shiftDownTick = 0;
    DWORD firstModifiedKey = 0;
    DWORD shiftKey = 0;
};

// ==================== 主文本服务类 ====================
class CPinyinTextService : public ITfTextInputProcessorEx,
                           public ITfKeyEventSink,
                           public ITfCompositionSink,
                           public ITfDisplayAttributeProvider,
                           public ITfCompartmentEventSink,
                           public ITfLangBarItemButton,
                           public ITfSource,
                           public ITfThreadMgrEventSink,
                           public ITfThreadFocusSink {
    friend class CPinyinEditSession;

private:
    LONG m_cRef;
    ITfThreadMgr* m_pThreadMgr;
    TfClientId m_clientId;
    DWORD m_activateFlags;
    ITfDocumentMgr* m_focusDocumentMgr;
    bool m_uiLessMode;
    bool m_comLessMode;
    bool m_secureMode;
    bool m_consoleMode;
    bool m_hostBandMode;
    DWORD m_dwKeyEventCookie;
    DWORD m_dwCompositionCookie;
    DWORD m_dwDisplayAttrCookie;
    DWORD m_dwCompartmentKeyboardCookie;     // GUID_COMPARTMENT_KEYBOARD_OPENCLOSE
    DWORD m_dwCompartmentConversionCookie;   // GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION
    DWORD m_dwThreadMgrEventCookie;
    DWORD m_dwThreadFocusCookie;

    // 引擎和 UI
    PinyinEngine m_engine;
    CandidateWindow m_candidateWin;
    CandidateUIElement* m_pCandidateUI;
    ITfUIElementMgr* m_pUIElementMgr;
    DWORD m_candidateUIElementId;
    bool m_candidateUIElementActive;
    bool m_hostDrawsCandidates;
    bool m_syncingCandidateUIShownState;
    PinyinSettings m_settings;
    OpenCCConverter m_opencc;
    SmartCandidateDecorator m_smartCandidates;
    SymbolsVRepository m_symbolsV;
    pinyin_typo::PinyinTypoMap m_typoMap;
    ULONG_PTR m_gdiplusToken;
    ITfLangBarItemSink* m_pLangBarItemSink;
    DWORD m_dwLangBarSinkCookie;
    bool m_langBarItemAdded;
    // TSF Compartment 是唯一真实状态源；此字段只保存同步后的本地缓存。
    bool m_chineseModeCache;
    bool m_fullShapeModeCache;
    ShiftToggleState m_shiftToggle;
    ShiftToggleState m_ctrlToggle;

    // 组合 (Composition) 状态
    enum PendingAction {
        ACT_NONE,
        ACT_START,
        ACT_UPDATE,
        ACT_COMMIT,
        ACT_CANCEL,
        ACT_PARTIAL_COMMIT
    };
    PendingAction m_pendingAction;
    ITfComposition* m_pComposition;
    ITfContext* m_pCompositionContext;
    bool m_bComposing;
    bool m_candidateNavigationActive;
    bool m_internalCompositionTransition;
    std::wstring m_pendingCommit;
    CommitPlan m_pendingPartialCommit;
    bool m_pendingStripQuote;
    // 中文单/双引号按按键次数交替输出开引号与闭引号。
    bool m_nextDoubleQuoteOpen;
    bool m_nextSingleQuoteOpen;

    // 候选窗口 (在 TSF 激活线程上创建, 由应用程序消息泵驱动)

public:
    CPinyinTextService();
    ~CPinyinTextService();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // ITfTextInputProcessor (基类)
    STDMETHODIMP Activate(ITfThreadMgr* ptim, TfClientId tid) override {
        return ActivateEx(ptim, tid, 0);
    }
    STDMETHODIMP Deactivate() override;

    // ITfTextInputProcessorEx
    STDMETHODIMP ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD dwFlags) override;

    // ITfKeyEventSink — 替代 keyboardProc
    STDMETHODIMP OnKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnKeyUp(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnTestKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnTestKeyUp(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnSetFocus(BOOL fForeground) override;
    STDMETHODIMP OnPreservedKey(ITfContext*, const GUID&, BOOL*) override { return S_OK; }

    // ITfThreadMgrEventSink — document/context focus and context-stack changes.
    STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr* pdim) override;
    STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr* pdim) override;
    STDMETHODIMP OnSetFocus(ITfDocumentMgr* pdimFocus, ITfDocumentMgr* pdimPrevFocus) override;
    STDMETHODIMP OnPushContext(ITfContext* pic) override;
    STDMETHODIMP OnPopContext(ITfContext* pic) override;

    // ITfThreadFocusSink — application-window focus transitions. TSF does not
    // guarantee that ITfKeyEventSink::OnSetFocus fires when another app gains
    // the foreground, so both paths must clear composition/candidate state.
    STDMETHODIMP OnSetThreadFocus() override;
    STDMETHODIMP OnKillThreadFocus() override;

    // ITfCompositionSink — 组合终止通知
    STDMETHODIMP OnCompositionTerminated(TfEditCookie ecWrite, ITfComposition* pComposition) override;

    // ITfDisplayAttributeProvider
    STDMETHODIMP EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** ppEnum) override;
    STDMETHODIMP GetDisplayAttributeInfo(REFGUID guidInfo, ITfDisplayAttributeInfo** ppInfo) override;

    // ITfCompartmentEventSink — 监听键盘开关/转换模式变化
    STDMETHODIMP OnChange(REFGUID rguid) override;

    // ITfLangBarItem / ITfLangBarItemButton — Windows 8+ Input Indicator 的
    // GUID_LBI_INPUTMODE 模式按钮（中/英/A）。
    STDMETHODIMP GetInfo(TF_LANGBARITEMINFO* pInfo) override;
    STDMETHODIMP GetStatus(DWORD* pdwStatus) override;
    STDMETHODIMP Show(BOOL fShow) override;
    STDMETHODIMP GetTooltipString(BSTR* pbstrToolTip) override;
    STDMETHODIMP OnClick(TfLBIClick click, POINT pt, const RECT* prcArea) override;
    STDMETHODIMP InitMenu(ITfMenu* pMenu) override;
    STDMETHODIMP OnMenuSelect(UINT wID) override;
    STDMETHODIMP GetIcon(HICON* phIcon) override;
    STDMETHODIMP GetText(BSTR* pbstrText) override;

    // ITfSource — 语言栏通过它注册 ITfLangBarItemSink。
    STDMETHODIMP AdviseSink(REFIID riid, IUnknown* punk, DWORD* pdwCookie) override;
    STDMETHODIMP UnadviseSink(DWORD dwCookie) override;

    // 组合管理
    bool startComposition(ITfContext* pContext, TfEditCookie ec);
    bool updateComposition(ITfContext* pContext, TfEditCookie ec);
    bool commitComposition(const std::wstring& text,
                           bool synchronous = false,
                           ITfContext* preferredContext = nullptr);
    bool commitRawInputBuffer(ITfContext* preferredContext = nullptr);
    bool commitChinesePunctuation(DWORD vk, bool shift, ITfContext* preferredContext = nullptr);
    void handleShiftKeyDown(DWORD vk, LPARAM lParam);
    void handleShiftKeyUp();
    void handleCtrlKeyDown(DWORD vk, LPARAM lParam);
    void handleCtrlKeyUp();
    void toggleChineseEnglishMode();
    void toggleTraditionalConversion();
    void persistSettings();
    void cancelComposition(bool synchronous = false);

    // 辅助
    void loadSettings();
    void handleSettingsChanged();
    std::wstring convertForDisplay(const std::wstring& text);
    std::wstring convertForCommit(const std::wstring& text);
    std::wstring formatCandidateForCommit(
        const std::wstring& sourceText,
        bool vModeCandidate);
    void ensureCandidateWindow();
    void showCandidateWindow();
    void hideCandidateWindow();
    void updateCandidateUIElement(DWORD updatedFlags = 0);
    void refreshCandidateUIElement(DWORD updatedFlags = 0);
    void syncCandidateUIShownState(bool shown);
    void requestCompositionUpdate(ITfContext* pContext, bool allowStart = false);
    void appendInputCharacter(char ch, bool preserveCase, ITfContext* pContext);
    bool requestPartialCommit(const CommitPlan& plan);
    bool performPartialCommit(
        ITfContext* pContext,
        TfEditCookie ec,
        const CommitPlan& plan);
    void handleKeyCommit(int candidateIndex);
    bool shouldHandleDoublePinyinSemicolon();
    bool canStartDoublePinyinVMode(
        DWORD vk,
        bool shiftDown,
        bool ctrlDown,
        bool altDown,
        bool winDown,
        bool chineseMode,
        bool capsLock) const;

    bool addLangBarItem();
    void removeLangBarItem();
    void updateLangBarIcon();
    bool openHelper(bool feedback);
    HICON createModeIcon();
    void handleLangBarMenuCommand(UINT command);

    // TSF 中英文状态: GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION
    bool isChineseMode();
    bool readChineseModeFromCompartment(bool* chineseMode) const;
    HRESULT writeChineseModeToCompartment(bool chineseMode);
    bool readConversionFlags(DWORD* flags) const;
    HRESULT writeConversionFlags(DWORD flags);
    HRESULT setFullShapeMode(bool fullShape);
    HRESULT setChineseMode(bool chineseMode);
    bool syncChineseModeFromCompartment(bool applyTransition);
    void applyChineseModeTransition(bool chineseMode);
    void initializeConversionCompartment();
    void setCompositionContext(ITfContext* pContext);
    void releaseCompositionContext();
    void setFocusDocumentManager(ITfDocumentMgr* pDocumentMgr);
    void releaseFocusDocumentManager();
    ITfContext* resolveEditContext(ITfContext* preferredContext = nullptr) const;
    bool isUiLessMode() const { return m_uiLessMode; }
    void clearTransientInputState(bool requestCancel);
    void handleServiceFocusLost();
    void handleServiceFocusGained();
};

// QueryInterface 实现在 text_service.cpp (需要完整类型)
inline STDMETHODIMP CPinyinEditSession::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (riid == IID_IUnknown || riid == IID_ITfEditSession) {
        *ppv = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}
