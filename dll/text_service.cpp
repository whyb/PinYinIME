// dll/text_service.cpp — CPinyinTextService 实现
// TSF 文本服务核心: 激活/停用, 按键处理, 组合管理, 候选窗口
#include "text_service.h"
#include "class_factory.h"
#include "window_class_utils.h"
#include "tsf_trace.h"
#include <atomic>
#include "../shared/dpi_helper.h"
#include "../shared/system_theme.h"
#include "../shared/utf_utils.h"
#include "../shared/runtime_paths.h"
#include "../shared/chinese_punctuation.h"
#include "../shared/ipc_fail_open.h"
#include "../shared/emoji_text_renderer.h"

// 中文标点映射与引号开闭状态由 shared/chinese_punctuation.h 统一维护。

static bool IsSearchBoxHostProcess() {
    wchar_t path[32768] = {};
    const DWORD length = GetModuleFileNameW(
        nullptr, path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path)) return false;
    const wchar_t* base = path;
    for (DWORD i = 0; i < length; ++i) {
        if (path[i] == L'\\' || path[i] == L'/') base = path + i + 1;
    }
    return _wcsicmp(base, L"SearchHost.exe") == 0 ||
           _wcsicmp(base, L"searchapp.exe") == 0;
}

static bool isChinesePunctVK(DWORD vk) {
    return vk == VK_OEM_1 || vk == VK_OEM_2 || vk == VK_OEM_3 ||
           vk == VK_OEM_4 || vk == VK_OEM_5 || vk == VK_OEM_6 ||
           vk == VK_OEM_7 || vk == VK_OEM_COMMA || vk == VK_OEM_PERIOD ||
           vk == VK_OEM_MINUS || vk == VK_OEM_PLUS || vk == VK_OEM_102;
}

static bool isFailOpenTextKey(DWORD vk, bool shiftDown, bool capsLock,
                              bool chinesePunctuationEnabled) {
    return pinyin_ipc::ShouldFailOpenTextInput(
        vk, shiftDown, capsLock, true, false, false, false, false,
        chinesePunctuationEnabled, false);
}
static bool isPrintableKeyboardKey(DWORD vk) {
    return (vk >= '0' && vk <= '9') ||
           (vk >= 'A' && vk <= 'Z') ||
           vk == VK_SPACE || vk == VK_OEM_1 || vk == VK_OEM_2 ||
           vk == VK_OEM_3 || vk == VK_OEM_4 || vk == VK_OEM_5 ||
           vk == VK_OEM_6 || vk == VK_OEM_7 || vk == VK_OEM_COMMA ||
           vk == VK_OEM_PERIOD || vk == VK_OEM_MINUS || vk == VK_OEM_PLUS ||
           vk == VK_OEM_102;
}

static bool translateFullWidthCharacter(DWORD vk, wchar_t* result) {
    if (!result || !isPrintableKeyboardKey(vk)) return false;

    BYTE keyboardState[256] = {};
    if (!GetKeyboardState(keyboardState)) return false;
    wchar_t buffer[8] = {};
    const int length = ToUnicodeEx(vk, MapVirtualKeyW(vk, MAPVK_VK_TO_VSC),
        keyboardState, buffer, 8, 0,
        GetKeyboardLayout(0));
    if (length != 1) return false;

    wchar_t ch = buffer[0];
    if (ch == L' ') ch = L'\u3000';
    else if (ch >= L'!' && ch <= L'~') ch = static_cast<wchar_t>(ch + 0xFEE0);
    else return false;
    *result = ch;
    return true;
}

// Build a genuinely collapsed TSF range at the display-cursor offset. The
// previous implementation collapsed at start and called ShiftEnd(), which
// produced a non-empty prefix range; GetTextExt then returned that prefix's
// bounding box instead of the insertion point.
static ITfRange* createCollapsedCaretRangeAtOffset(
    ITfRange* baseRange,
    TfEditCookie ec,
    LONG cursorOffset) {
    if (!baseRange || cursorOffset < 0) return nullptr;

    ITfRange* caretRange = nullptr;
    if (FAILED(baseRange->Clone(&caretRange)) || !caretRange) return nullptr;
    if (FAILED(caretRange->Collapse(ec, TF_ANCHOR_START))) {
        caretRange->Release();
        return nullptr;
    }

    if (cursorOffset > 0) {
        LONG shifted = 0;
        if (FAILED(caretRange->ShiftStart(
                ec, cursorOffset, &shifted, nullptr)) ||
            shifted != cursorOffset) {
            caretRange->Release();
            return nullptr;
        }
    }
    BOOL isEmpty = FALSE;
    if (FAILED(caretRange->IsEmpty(ec, &isEmpty)) || !isEmpty) {
        caretRange->Release();
        return nullptr;
    }
    return caretRange;
}

static bool captureTsfCaretRect(
    ITfContext* pContext,
    TfEditCookie ec,
    ITfRange* pRange,
    CandidateWindow& candidateWindow,
    bool preComposition) {
    if (!pContext || !pRange) return false;

    ITfContextView* pView = nullptr;
    if (FAILED(pContext->GetActiveView(&pView)) || !pView) return false;

    HWND viewHwnd = nullptr;
    if (SUCCEEDED(pView->GetWnd(&viewHwnd))) {
        candidateWindow.setViewWindow(viewHwnd);
    }

    RECT rc = {};
    BOOL clipped = FALSE;
    const HRESULT hr = pView->GetTextExt(ec, pRange, &rc, &clipped);
    (void)clipped;  // A non-empty clipped caret rectangle is still usable.
    pView->Release();
    if (FAILED(hr)) {
        OutputDebugStringA(preComposition
            ? "[PinyinIME] Pre-composition GetTextExt unavailable; keeping last anchor\n"
            : "[PinyinIME] Composition GetTextExt unavailable; keeping last anchor\n");
        return false;
    }

    if (!candidateWindow.recordTsfCaretRect(rc, preComposition)) {
        OutputDebugStringA("[PinyinIME] Ignored unusable GetTextExt rectangle; keeping last anchor\n");
        return false;
    }
    return true;
}

static bool captureTsfCaretFromSelection(
    ITfContext* pContext,
    TfEditCookie ec,
    CandidateWindow& candidateWindow) {
    if (!pContext) return false;
    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(pContext->GetSelection(
            ec, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) ||
        fetched == 0 || !selection.range) {
        return false;
    }
    BOOL isEmpty = FALSE;
    const bool captured =
        SUCCEEDED(selection.range->IsEmpty(ec, &isEmpty)) && isEmpty &&
        captureTsfCaretRect(
            pContext, ec, selection.range, candidateWindow, false);
    selection.range->Release();
    return captured;
}

static bool setCollapsedCaretSelection(
    ITfContext* pContext,
    TfEditCookie ec,
    ITfRange* compositionRange,
    LONG cursorOffset,
    CandidateWindow* candidateWindow) {
    if (!pContext) return false;
    ITfRange* caretRange = createCollapsedCaretRangeAtOffset(
        compositionRange, ec, cursorOffset);
    if (!caretRange) return false;

    TF_SELECTION selection{};
    selection.range = caretRange;
    selection.style.ase = TF_AE_END;
    selection.style.fInterimChar = FALSE;
    const BOOL selected = SUCCEEDED(pContext->SetSelection(ec, 1, &selection));
    if (selected && candidateWindow) {
        if (!captureTsfCaretFromSelection(pContext, ec, *candidateWindow)) {
            captureTsfCaretRect(pContext, ec, caretRange, *candidateWindow, false);
        }
    }
    caretRange->Release();
    return selected != FALSE;
}

// Prefer the normal selection. Some CUAS/windowless/wrapped contexts expose
// no explicit selection range (cFetched == 0); in that case TSF's
// ITfInsertAtSelection query-only mode still provides an insertion range.
static ITfRange* acquireInsertionRange(ITfContext* pContext, TfEditCookie ec) {
    if (!pContext) return nullptr;

    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (SUCCEEDED(pContext->GetSelection(
            ec, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) &&
        fetched > 0 && selection.range) {
        return selection.range;
    }

    ITfInsertAtSelection* insert = nullptr;
    if (FAILED(pContext->QueryInterface(
            IID_ITfInsertAtSelection, reinterpret_cast<void**>(&insert))) ||
        !insert) {
        return nullptr;
    }
    ITfRange* range = nullptr;
    const HRESULT hr = insert->InsertTextAtSelection(
        ec, TF_IAS_QUERYONLY, nullptr, 0, &range);
    insert->Release();
    if (FAILED(hr) || !range) return nullptr;
    return range;
}

// ==================== CPinyinTextService 构造 / 析构 ====================
CPinyinTextService::CPinyinTextService()
    : m_cRef(1), m_pThreadMgr(nullptr), m_clientId(0), m_activateFlags(0),
      m_focusDocumentMgr(nullptr), m_uiLessMode(false), m_comLessMode(false),
      m_secureMode(false), m_consoleMode(false), m_hostBandMode(false),
      m_dwKeyEventCookie(0), m_dwCompositionCookie(0), m_dwDisplayAttrCookie(0),
      m_dwCompartmentKeyboardCookie(0), m_dwCompartmentConversionCookie(0),
      m_dwThreadMgrEventCookie(0), m_dwThreadFocusCookie(0),
      m_gdiplusToken(0), m_pLangBarItemSink(nullptr),
      m_dwLangBarSinkCookie(0), m_langBarItemAdded(false),
      m_pCandidateUI(nullptr), m_pUIElementMgr(nullptr),
      m_candidateUIElementId(0), m_candidateUIElementActive(false),
      m_hostDrawsCandidates(false), m_syncingCandidateUIShownState(false),
      m_chineseModeCache(true), m_fullShapeModeCache(false),
      m_shiftToggle(), m_ctrlToggle(),
      m_pendingAction(ACT_NONE), m_pComposition(nullptr), m_pCompositionContext(nullptr), m_bComposing(false),
      m_candidateNavigationActive(false), m_internalCompositionTransition(false),
      m_pendingStripQuote(false), m_nextDoubleQuoteOpen(true),
      m_nextSingleQuoteOpen(true)
{
    // Every live text service instance owns module-lifetime state (including
    // its candidate window). DllCanUnloadNow must stay S_FALSE until it dies.
    InterlockedIncrement(&g_cDllRef);
}

CPinyinTextService::~CPinyinTextService() {
    hideCandidateWindow();
    if (m_pComposition) {
        m_pComposition->Release();
        m_pComposition = nullptr;
    }
    if (m_pCandidateUI) {
        m_pCandidateUI->SetShowCallback(nullptr);
        m_pCandidateUI->Shutdown();
        m_pCandidateUI->Release();
        m_pCandidateUI = nullptr;
    }
    if (m_pUIElementMgr) {
        m_pUIElementMgr->Release();
        m_pUIElementMgr = nullptr;
    }
    m_candidateWin.m_onCandidateClick = nullptr;
    m_candidateWin.m_onThemeChanged = nullptr;
    m_candidateWin.m_onSettingsChanged = nullptr;
    m_candidateWin.m_convertForDisplay = nullptr;
    m_candidateWin.destroy();
    if (g_pSharedEngine == &m_engine) g_pSharedEngine = nullptr;
    removeLangBarItem();
    releaseCompositionContext();
    releaseFocusDocumentManager();
    if (m_pThreadMgr) {
        m_pThreadMgr->Release();
        m_pThreadMgr = nullptr;
    }
}

// ==================== Language Bar / Input Indicator ====================
bool CPinyinTextService::addLangBarItem() {
    if (m_langBarItemAdded || !m_pThreadMgr) return m_langBarItemAdded;
    ITfLangBarItemMgr* manager = nullptr;
    if (FAILED(m_pThreadMgr->QueryInterface(IID_ITfLangBarItemMgr, (void**)&manager)) ||
        !manager) {
        return false;
    }
    const HRESULT hr = manager->AddItem(static_cast<ITfLangBarItemButton*>(this));
    manager->Release();
    m_langBarItemAdded = SUCCEEDED(hr);
    return m_langBarItemAdded;
}

void CPinyinTextService::removeLangBarItem() {
    if (m_pThreadMgr && m_langBarItemAdded) {
        ITfLangBarItemMgr* manager = nullptr;
        if (SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfLangBarItemMgr, (void**)&manager)) &&
            manager) {
            manager->RemoveItem(static_cast<ITfLangBarItemButton*>(this));
            manager->Release();
        }
    }
    m_langBarItemAdded = false;
    if (m_pLangBarItemSink) {
        m_pLangBarItemSink->Release();
        m_pLangBarItemSink = nullptr;
    }
    m_dwLangBarSinkCookie = 0;
}

void CPinyinTextService::updateLangBarIcon() {
    if (m_pLangBarItemSink) {
        m_pLangBarItemSink->OnUpdate(TF_LBI_ICON | TF_LBI_TOOLTIP);
    }
}

bool CPinyinTextService::openHelper(bool feedback) {
    HWND helper = FindWindowW(PinyinIME_MAIN_WINDOW_CLASS, nullptr);
    const UINT message = RegisterWindowMessageW(
        feedback ? PinyinIME_MSG_OPEN_FEEDBACK : PinyinIME_MSG_OPEN_SETTINGS);
    if (helper && message) {
        DWORD processId = 0;
        GetWindowThreadProcessId(helper, &processId);
        if (processId) AllowSetForegroundWindow(processId);
        if (PostMessageW(helper, message, 0, 0)) return true;
    }

    wchar_t dllPath[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(g_hDllInst, dllPath, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return false;
    std::wstring directory(dllPath);
    const size_t slash = directory.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    directory.resize(slash + 1);
    const std::wstring host = directory + L"PinyinIME.exe";

    SHELLEXECUTEINFOW execute = { sizeof(execute) };
    execute.fMask = SEE_MASK_NOCLOSEPROCESS;
    execute.lpVerb = L"open";
    execute.lpFile = host.c_str();
    execute.lpParameters = feedback ? L"--feedback" : nullptr;
    execute.lpDirectory = directory.c_str();
    execute.nShow = SW_SHOWNORMAL;
    const bool started = ShellExecuteExW(&execute) != FALSE;
    if (execute.hProcess) CloseHandle(execute.hProcess);
    return started;
}

namespace {

bool IsWindows11OrLater() {
    static const bool result = []() {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return false;
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        auto rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(
            GetProcAddress(ntdll, "RtlGetVersion"));
        if (!rtlGetVersion) return false;
        OSVERSIONINFOW version{};
        version.dwOSVersionInfoSize = sizeof(version);
        return rtlGetVersion(&version) == 0 && version.dwBuildNumber >= 22000;
    }();
    return result;
}

class ScopedThreadDpiAwareness {
public:
    ScopedThreadDpiAwareness() {
        previous_ = DpiHelper::SetThreadDpiAwarenessContextCompat(
            DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        if (!previous_) {
            previous_ = DpiHelper::SetThreadDpiAwarenessContextCompat(
                DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
        }
    }

    ~ScopedThreadDpiAwareness() {
        if (previous_) {
            DpiHelper::SetThreadDpiAwarenessContextCompat(previous_);
        }
    }

    bool IsActive() const { return previous_ != nullptr; }

    ScopedThreadDpiAwareness(const ScopedThreadDpiAwareness&) = delete;
    ScopedThreadDpiAwareness& operator=(const ScopedThreadDpiAwareness&) = delete;

private:
    DPI_AWARENESS_CONTEXT previous_ = nullptr;
};

bool ReadAverageLuminance(HDC dc, const RECT& sampleRect, double& luminance) {
    const int width = sampleRect.right - sampleRect.left;
    const int height = sampleRect.bottom - sampleRect.top;
    if (width <= 0 || height <= 0) return false;

    constexpr int kGridSize = 9;
    double red = 0.0;
    double green = 0.0;
    double blue = 0.0;
    int sampleCount = 0;
    for (int row = 1; row <= kGridSize; ++row) {
        const int y = sampleRect.top + MulDiv(height - 1, row, kGridSize + 1);
        for (int column = 1; column <= kGridSize; ++column) {
            const int x = sampleRect.left + MulDiv(width - 1, column, kGridSize + 1);
            const COLORREF color = GetPixel(dc, x, y);
            if (color == CLR_INVALID) continue;
            red += GetRValue(color);
            green += GetGValue(color);
            blue += GetBValue(color);
            ++sampleCount;
        }
    }
    if (sampleCount == 0) return false;

    red /= sampleCount;
    green /= sampleCount;
    blue /= sampleCount;
    // 与采样方案保持一致：直接对最终 RGB 值计算感知亮度。
    luminance = 0.2126 * red + 0.7152 * green + 0.0722 * blue;
    return true;
}

bool ReadTaskbarLuminance(double& luminance) {
    // GetWindowRect 会按调用线程的 DPI 感知级别虚拟化；截图前切到物理像素坐标，
    // 结束后立即恢复，避免影响宿主应用当前的 TSF 窗口。
    ScopedThreadDpiAwareness dpiAwareness;
    if (!dpiAwareness.IsActive()) return false;

    HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!taskbar) return false;

    HWND sampleWindow = taskbar;
    if (IsWindows11OrLater()) {
        HWND trayNotify = FindWindowExW(
            taskbar, nullptr, L"TrayNotifyWnd", nullptr);
        if (trayNotify) sampleWindow = trayNotify;
    }

    RECT windowRect{};
    if (!GetWindowRect(sampleWindow, &windowRect)) return false;
    const int width = windowRect.right - windowRect.left;
    const int height = windowRect.bottom - windowRect.top;
    if (width <= 0 || height <= 0) return false;

    // 自动隐藏时窗口可能只露出边缘；此时截图内容不可信，交给主题兜底。
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    RECT visibleRect{};
    if (!GetMonitorInfoW(MonitorFromWindow(sampleWindow, MONITOR_DEFAULTTONEAREST),
                          &monitorInfo) ||
        !IntersectRect(&visibleRect, &windowRect, &monitorInfo.rcMonitor) ||
        visibleRect.right - visibleRect.left < (width + 1) / 2 ||
        visibleRect.bottom - visibleRect.top < (height + 1) / 2) {
        return false;
    }

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return false;
    HDC memoryDc = CreateCompatibleDC(screenDc);
    HBITMAP bitmap = memoryDc
        ? CreateCompatibleBitmap(screenDc, width, height)
        : nullptr;
    HGDIOBJ oldBitmap = nullptr;
    if (memoryDc && bitmap) {
        oldBitmap = SelectObject(memoryDc, bitmap);
    }

    bool sampled = false;
    if (memoryDc && bitmap && oldBitmap && oldBitmap != HGDI_ERROR &&
        BitBlt(memoryDc, 0, 0, width, height, screenDc,
               windowRect.left, windowRect.top, SRCCOPY)) {
        RECT sampleRect{};
        if (sampleWindow == taskbar) {
            // Windows 10：截取整个任务栏，在托盘一侧中心附近取 9x9 网格。
            if (width >= height) {
                const int centerX = width - std::min(50, width / 2);
                const int centerY = height / 2;
                const int halfWidth = std::min(20, width / 2);
                const int halfHeight = std::min(20, height / 2);
                sampleRect = { centerX - halfWidth, centerY - halfHeight,
                               centerX + halfWidth + 1, centerY + halfHeight + 1 };
            } else {
                const int centerX = width / 2;
                const int centerY = height - std::min(50, height / 2);
                const int halfWidth = std::min(20, width / 2);
                const int halfHeight = std::min(20, height / 2);
                sampleRect = { centerX - halfWidth, centerY - halfHeight,
                               centerX + halfWidth + 1, centerY + halfHeight + 1 };
            }
        } else {
            // Windows 11：对 TrayNotifyWnd 的最终合成画面做 9x9 网格采样。
            sampleRect = { width / 10, height / 10,
                           width - width / 10, height - height / 10 };
        }
        sampled = ReadAverageLuminance(memoryDc, sampleRect, luminance);
    }

    if (oldBitmap && oldBitmap != HGDI_ERROR) SelectObject(memoryDc, oldBitmap);
    if (bitmap) DeleteObject(bitmap);
    if (memoryDc) DeleteDC(memoryDc);
    ReleaseDC(nullptr, screenDc);
    return sampled;
}

bool TaskbarBackgroundIsDark() {
    static std::atomic<int> lastKnownState{0}; // 0=unknown, 1=dark, 2=light

    double luminance = 0.0;
    if (ReadTaskbarLuminance(luminance)) {
        const bool dark = luminance < 128.0;
        lastKnownState.store(dark ? 1 : 2, std::memory_order_relaxed);
        return dark;
    }

    const int lastKnown = lastKnownState.load(std::memory_order_relaxed);
    if (lastKnown != 0) return lastKnown == 1;

    // 首次截图失败时保留注册表作为最后兜底，不再把它作为正常判断依据。
    return pinyin_theme::TaskbarUsesDarkTheme();
}

Gdiplus::Color ModeIconTextColor(bool darkTaskbar) {
    HIGHCONTRASTW highContrast{};
    highContrast.cbSize = sizeof(highContrast);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(highContrast), &highContrast, 0) &&
        (highContrast.dwFlags & HCF_HIGHCONTRASTON) != 0) {
        // 高对比度下托盘可能使用任意系统配色，跟随菜单文字的系统颜色。
        const COLORREF systemText = GetSysColor(COLOR_MENUTEXT);
        return Gdiplus::Color(255, GetRValue(systemText), GetGValue(systemText), GetBValue(systemText));
    }

    if (darkTaskbar) {
        // 深色任务栏/输入指示器必须使用完全不透明的纯白，而不是浅灰或细描边。
        return Gdiplus::Color(255, 255, 255, 255);
    }
    return Gdiplus::Color(255, 16, 16, 16);
}

constexpr Gdiplus::REAL kModeIconLayoutSize = 64.0f;

constexpr UINT kLangBarCommandChineseMode = 1;
constexpr UINT kLangBarCommandEnglishMode = 2;
constexpr UINT kLangBarCommandSettings = 3;
constexpr UINT kLangBarCommandFeedback = 4;
constexpr UINT kLangBarCommandInputSchemeFirst = 100;
constexpr UINT kLangBarCommandInputSchemeSubmenu = kLangBarCommandInputSchemeFirst - 1;
constexpr UINT kLangBarCommandFullPinyin = kLangBarCommandInputSchemeFirst;
constexpr UINT kLangBarCommandDoublePinyinFirst = kLangBarCommandInputSchemeFirst + 1;
constexpr UINT kLangBarCommandInputSchemeLast =
    kLangBarCommandDoublePinyinFirst + static_cast<UINT>(kDoublePinyinSchemeCount) - 1;
std::atomic<bool> g_langBarThemedMenuActive{false};

bool IsInputSchemeChecked(const PinyinSettings& settings, bool doublePinyin, size_t index) {
    if (!doublePinyin) return settings.inputMode == InputMode::FullPinyin;
    return settings.inputMode == InputMode::DoublePinyin &&
           index < kDoublePinyinSchemeCount &&
           settings.doublePinyinScheme == static_cast<DoublePinyinScheme>(index);
}

bool DecodeInputSchemeCommand(
    UINT command,
    InputMode* inputMode,
    DoublePinyinScheme* scheme) {
    if (command == kLangBarCommandFullPinyin) {
        if (inputMode) *inputMode = InputMode::FullPinyin;
        return true;
    }
    if (command < kLangBarCommandDoublePinyinFirst ||
        command > kLangBarCommandInputSchemeLast) {
        return false;
    }
    const UINT index = command - kLangBarCommandDoublePinyinFirst;
    if (static_cast<size_t>(index) >= kDoublePinyinSchemeCount) return false;
    if (inputMode) *inputMode = InputMode::DoublePinyin;
    if (scheme) *scheme = static_cast<DoublePinyinScheme>(index);
    return true;
}

HRESULT AddInputSchemeItemsToTfMenu(ITfMenu* menu, const PinyinSettings& settings) {
    if (!menu) return E_INVALIDARG;
    auto addItem = [&](UINT commandId, DWORD flags, const wchar_t* text) -> HRESULT {
        return menu->AddMenuItem(
            commandId, flags, nullptr, nullptr, text,
            static_cast<ULONG>(wcslen(text)), nullptr);
    };

    HRESULT hr = addItem(
        kLangBarCommandFullPinyin,
        IsInputSchemeChecked(settings, false, 0) ? TF_LBMENUF_CHECKED : 0,
        L"全拼");
    if (FAILED(hr)) return hr;
    for (size_t i = 0; i < kDoublePinyinSchemeCount; ++i) {
        const UINT commandId =
            kLangBarCommandDoublePinyinFirst + static_cast<UINT>(i);
        const DWORD flags =
            IsInputSchemeChecked(settings, true, i) ? TF_LBMENUF_CHECKED : 0;
        hr = addItem(commandId, flags, kDoublePinyinSchemes[i].displayName);
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}

Gdiplus::RectF GetModeIconGlyphBounds(const wchar_t* glyph, Gdiplus::REAL emSize) {
    // 这里只提供足够大的排版矩形，最终位置统一由实际字形轮廓包围盒计算。
    // 不能再叠加 StringAlignment，否则会重复居中，并放大中英文字体的度量差异。
    Gdiplus::FontFamily family(L"Microsoft YaHei UI");
    Gdiplus::StringFormat format;
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::GraphicsPath path;
    if (path.AddString(glyph, -1, &family, Gdiplus::FontStyleRegular, emSize,
                       Gdiplus::RectF(0.0f, 0.0f, kModeIconLayoutSize, kModeIconLayoutSize), &format) != Gdiplus::Ok) {
        return {};
    }
    Gdiplus::RectF bounds;
    return path.GetBounds(&bounds) == Gdiplus::Ok ? bounds : Gdiplus::RectF{};
}

struct ThemedMenuItem {
    enum class Kind { Command, Submenu, Separator };
    Kind kind = Kind::Command;
    UINT commandId = 0;
    std::wstring label;
    bool checked = false;
    bool disabled = false;
};

class ThemedLangBarMenu {
public:
    static UINT Show(
        HINSTANCE instance,
        HWND owner,
        POINT anchor,
        const PinyinSettings& settings,
        bool chineseMode,
        bool capsLock) {
        ScopedThreadDpiAwareness dpiScope;
        ThemedLangBarMenu menu;
        return menu.Execute(instance, owner, anchor, settings, chineseMode, capsLock);
    }

private:
    static constexpr wchar_t kWindowClassName[] = L"PinyinIMEThemedLangBarMenuDLL";
    static constexpr UINT_PTR kSubmenuCloseTimerId = 0x504D4D31;
    static constexpr UINT kSubmenuCloseDelayMs = 220;

    enum class PressRegion { None, Top, Submenu };
    struct PressState {
        PressRegion region = PressRegion::None;
        int index = -1;
    };

    HINSTANCE m_instance = nullptr;
    HWND m_owner = nullptr;
    HWND m_hwnd = nullptr;
    bool m_done = false;
    UINT m_result = 0;

    POINT m_anchor{};
    PinyinSettings m_settings;
    pinyin_theme::UiPalette m_theme;
    UINT m_dpi = 96;
    bool m_chineseMode = true;
    bool m_capsLock = false;

    HFONT m_fontBody = nullptr;
    HFONT m_fontBold = nullptr;
    HDC m_memDc = nullptr;
    HBITMAP m_memBitmap = nullptr;
    HGDIOBJ m_oldBitmap = nullptr;
    SIZE m_memSize{};

    std::vector<ThemedMenuItem> m_topItems;
    std::vector<ThemedMenuItem> m_subItems;
    std::vector<RECT> m_topRects;
    std::vector<RECT> m_subRects;

    SIZE m_topPanelSize{};
    SIZE m_subPanelSize{};
    RECT m_topPanelScreen{};
    RECT m_subPanelScreen{};
    RECT m_topPanel{};
    RECT m_subPanel{};
    POINT m_windowOrigin{};
    int m_submenuTopIndex = 0;
    bool m_submenuOpen = false;

    int m_activeTop = -1;
    int m_activeSub = -1;
    PressState m_pressed;

    int m_rowHeight = 0;
    int m_separatorHeight = 0;
    int m_panelPadX = 0;
    int m_panelPadY = 0;
    int m_rowPadLeft = 0;
    int m_rowPadRight = 0;
    int m_checkColumnWidth = 0;
    int m_arrowColumnWidth = 0;
    int m_panelRadius = 0;
    int m_rowRadius = 0;

    ~ThemedLangBarMenu() {
        Shutdown();
    }

    int px(int logical) const {
        return pinyin_ui::ScalePx(logical, m_dpi);
    }

    static RECT OffsetRectCopy(const RECT& rect, int dx, int dy) {
        return RECT{rect.left + dx, rect.top + dy, rect.right + dx, rect.bottom + dy};
    }

    bool RegisterWindowClass() {
        return RegisterModuleWindowClass(
            m_instance, kWindowClassName, WndProc, CS_DROPSHADOW,
            LoadCursorW(nullptr, IDC_ARROW), nullptr);
    }

    bool CreateFonts() {
        ReleaseFonts();
        m_fontBody = pinyin_ui::CreateUiFont(
            13, FW_NORMAL, m_dpi, L"Microsoft YaHei UI");
        m_fontBold = pinyin_ui::CreateUiFont(
            13, FW_SEMIBOLD, m_dpi, L"Microsoft YaHei UI");
        return m_fontBody && m_fontBold;
    }

    void ReleaseFonts() {
        if (m_fontBody) {
            DeleteObject(m_fontBody);
            m_fontBody = nullptr;
        }
        if (m_fontBold) {
            DeleteObject(m_fontBold);
            m_fontBold = nullptr;
        }
    }

    void ReleaseBackBuffer() {
        if (m_memDc && m_oldBitmap) {
            SelectObject(m_memDc, m_oldBitmap);
            m_oldBitmap = nullptr;
        }
        if (m_memBitmap) {
            DeleteObject(m_memBitmap);
            m_memBitmap = nullptr;
        }
        if (m_memDc) {
            DeleteDC(m_memDc);
            m_memDc = nullptr;
        }
        m_memSize = {};
    }

    void ReleaseResources() {
        ReleaseBackBuffer();
        ReleaseFonts();
    }

    UINT Execute(
        HINSTANCE instance,
        HWND owner,
        POINT anchor,
        const PinyinSettings& settings,
        bool chineseMode,
        bool capsLock) {
        m_instance = instance;
        m_owner = owner;
        m_anchor = anchor;
        m_settings = settings;
        m_chineseMode = chineseMode;
        m_capsLock = capsLock;
        m_theme = pinyin_theme::ResolveUiPalette(m_settings);
        m_dpi = DpiHelper::GetDpiForPoint(anchor);
        if (!m_dpi) m_dpi = 96;
        if (m_owner && IsWindow(m_owner)) SetForegroundWindow(m_owner);

        if (!RegisterWindowClass()) return 0;
        HWND popupOwner = nullptr;
        if (m_owner && IsWindow(m_owner)) {
            DWORD ownerProcessId = 0;
            GetWindowThreadProcessId(m_owner, &ownerProcessId);
            if (ownerProcessId == GetCurrentProcessId()) popupOwner = m_owner;
        }
        m_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            kWindowClassName, L"", WS_POPUP,
            anchor.x, anchor.y, 1, 1,
            popupOwner, nullptr, m_instance, this);
        if (!m_hwnd) return 0;

        const UINT windowDpi = DpiHelper::GetDpiForWindowCompat(m_hwnd);
        if (windowDpi) m_dpi = windowDpi;
        if (!CreateFonts()) {
            Shutdown();
            return 0;
        }
        BuildItems();
        if (!ComputeMetrics()) {
            Shutdown();
            return 0;
        }
        PositionPanels();
        ApplyGeometry(false);

        // 菜单期间让 TSF 键事件接收直接放行，由下面的无激活模态循环统一处理。
        g_langBarThemedMenuActive.store(true, std::memory_order_relaxed);
        ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);
        if (GetCapture() != m_hwnd) SetCapture(m_hwnd);
        UpdateWindow(m_hwnd);

        MessageLoop();
        Shutdown();
        return m_result;
    }

    void MessageLoop() {
        while (!m_done) {
            MSG msg{};
            const BOOL result = GetMessageW(&msg, nullptr, 0, 0);
            if (result <= 0) {
                if (result == 0) PostQuitMessage(static_cast<int>(msg.wParam));
                m_result = 0;
                m_done = true;
                break;
            }
            if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
                if (msg.wParam == VK_F4 && (GetKeyState(VK_MENU) & 0x8000)) {
                    Finish(0);
                    continue;
                }
                HandleKeyDown(msg.wParam);
                continue;
            }
            if (msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP ||
                msg.message == WM_CHAR || msg.message == WM_DEADCHAR ||
                msg.message == WM_SYSCHAR || msg.message == WM_SYSDEADCHAR) {
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    void Shutdown() {
        m_done = true;
        g_langBarThemedMenuActive.store(false, std::memory_order_relaxed);
        if (m_hwnd) {
            if (GetCapture() == m_hwnd) ReleaseCapture();
            if (IsWindow(m_hwnd)) DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
        }
        if (m_instance) {
            UnregisterModuleWindowClass(m_instance, kWindowClassName);
            m_instance = nullptr;
        }
        ReleaseResources();
    }

    void Finish(UINT result) {
        if (m_done) return;
        m_result = result;
        m_done = true;
    }

    void Refresh() {
        if (!m_hwnd) return;
        RedrawWindow(
            m_hwnd, nullptr, nullptr,
            RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
    }

    void BuildItems() {
        m_topItems.clear();
        m_subItems.clear();
        m_submenuTopIndex = 0;

        auto addTop = [&](ThemedMenuItem::Kind kind, UINT commandId,
                          const wchar_t* label, bool checked, bool disabled) {
            ThemedMenuItem item;
            item.kind = kind;
            item.commandId = commandId;
            item.label = label ? label : L"";
            item.checked = checked;
            item.disabled = disabled;
            m_topItems.push_back(item);
        };
        addTop(ThemedMenuItem::Kind::Submenu,
               kLangBarCommandInputSchemeSubmenu, L"输入方案", false, false);
        addTop(ThemedMenuItem::Kind::Separator, 0, L"", false, false);
        addTop(ThemedMenuItem::Kind::Command, kLangBarCommandChineseMode,
               L"中文模式", m_chineseMode, m_capsLock);
        addTop(ThemedMenuItem::Kind::Command, kLangBarCommandEnglishMode,
               L"英文模式", !m_chineseMode, m_capsLock);
        addTop(ThemedMenuItem::Kind::Separator, 0, L"", false, false);
        addTop(ThemedMenuItem::Kind::Command, kLangBarCommandSettings,
               L"设置", false, false);
        addTop(ThemedMenuItem::Kind::Command, kLangBarCommandFeedback,
               L"反馈", false, false);

        auto addSub = [&](UINT commandId, const wchar_t* label, bool checked) {
            ThemedMenuItem item;
            item.kind = ThemedMenuItem::Kind::Command;
            item.commandId = commandId;
            item.label = label ? label : L"";
            item.checked = checked;
            m_subItems.push_back(item);
        };
        addSub(kLangBarCommandFullPinyin, L"全拼",
               IsInputSchemeChecked(m_settings, false, 0));
        for (size_t i = 0; i < kDoublePinyinSchemeCount; ++i) {
            addSub(
                kLangBarCommandDoublePinyinFirst + static_cast<UINT>(i),
                kDoublePinyinSchemes[i].displayName,
                IsInputSchemeChecked(m_settings, true, i));
        }
    }

    int MeasureItemWidth(HDC dc, const std::wstring& text) const {
        auto measure = [&](HFONT font) -> int {
            HGDIOBJ oldFont = SelectObject(dc, font);
            SIZE size{};
            if (oldFont && oldFont != HGDI_ERROR) {
                GetTextExtentPoint32W(
                    dc, text.c_str(), static_cast<int>(text.size()), &size);
                SelectObject(dc, oldFont);
            }
            return size.cx;
        };
        return std::max(measure(m_fontBody), measure(m_fontBold));
    }

    int ComputePanelHeight(
        const std::vector<ThemedMenuItem>& items) const {
        int height = m_panelPadY * 2;
        for (const auto& item : items) {
            height += item.kind == ThemedMenuItem::Kind::Separator
                ? m_separatorHeight
                : m_rowHeight;
        }
        return height;
    }

    bool ComputeMetrics() {
        HDC dc = GetDC(nullptr);
        if (!dc) return false;

        TEXTMETRICW metrics{};
        HGDIOBJ oldFont = SelectObject(dc, m_fontBold);
        if (oldFont && oldFont != HGDI_ERROR) {
            GetTextMetricsW(dc, &metrics);
            SelectObject(dc, oldFont);
        }

        m_rowHeight = std::max(px(34), static_cast<int>(metrics.tmHeight) + px(12));
        m_separatorHeight = px(9);
        m_panelPadX = px(6);
        m_panelPadY = px(6);
        m_rowPadLeft = px(8);
        m_rowPadRight = px(8);
        m_checkColumnWidth = px(22);
        m_arrowColumnWidth = px(22);
        m_panelRadius = px(8);
        m_rowRadius = px(5);

        int maxTopText = 0;
        int maxSubText = 0;
        for (const auto& item : m_topItems) {
            if (item.kind == ThemedMenuItem::Kind::Separator) continue;
            maxTopText = std::max(maxTopText, MeasureItemWidth(dc, item.label));
        }
        for (const auto& item : m_subItems) {
            if (item.kind == ThemedMenuItem::Kind::Separator) continue;
            maxSubText = std::max(maxSubText, MeasureItemWidth(dc, item.label));
        }
        ReleaseDC(nullptr, dc);

        const int topTextGap = px(10);
        const int topContentWidth =
            m_rowPadLeft + m_checkColumnWidth + maxTopText +
            topTextGap + m_arrowColumnWidth + m_rowPadRight;
        const int subTextSlack = px(6);
        const int subContentWidth =
            m_rowPadLeft + m_checkColumnWidth + maxSubText +
            subTextSlack + m_rowPadRight;

        // 由实际文字测量宽度计算，最小宽度只保证菜单观感不过分狭窄。
        m_topPanelSize.cx = std::max(topContentWidth + m_panelPadX * 2, px(176));
        m_topPanelSize.cy = ComputePanelHeight(m_topItems);
        m_subPanelSize.cx = std::max(subContentWidth + m_panelPadX * 2, px(184));
        m_subPanelSize.cy = ComputePanelHeight(m_subItems);
        return true;
    }

    void PositionPanels() {
        RECT work{};
        const HMONITOR monitor =
            MonitorFromPoint(m_anchor, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{sizeof(info)};
        if (GetMonitorInfoW(monitor, &info)) {
            work = info.rcWork;
        } else {
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        }

        const int margin = px(6);
        const int leftLimit = work.left + margin;
        const int topLimit = work.top + margin;
        const int rightLimit = work.right - margin;
        const int bottomLimit = work.bottom - margin;

        int x = m_anchor.x;
        if (x + m_topPanelSize.cx > rightLimit) {
            x = m_anchor.x - m_topPanelSize.cx;
        }
        const int maxX = std::max(
            leftLimit, static_cast<int>(rightLimit - m_topPanelSize.cx));
        x = std::clamp(x, leftLimit, maxX);

        int y = m_anchor.y;
        if (y + m_topPanelSize.cy > bottomLimit) {
            y = m_anchor.y - m_topPanelSize.cy;
        }
        const int maxY = std::max(
            topLimit, static_cast<int>(bottomLimit - m_topPanelSize.cy));
        y = std::clamp(y, topLimit, maxY);
        m_topPanelScreen = RECT{
            x, y, x + m_topPanelSize.cx, y + m_topPanelSize.cy};

        if (!m_submenuOpen) {
            m_subPanelScreen = {};
            return;
        }

        int subX = m_topPanelScreen.right - px(1);
        if (subX + m_subPanelSize.cx > rightLimit) {
            const int leftCandidate =
                m_topPanelScreen.left - m_subPanelSize.cx + px(1);
            if (leftCandidate >= leftLimit) {
                subX = leftCandidate;
            } else {
                const int rightSpace = rightLimit - m_topPanelScreen.right;
                const int leftSpace = m_topPanelScreen.left - leftLimit;
                subX = rightSpace >= leftSpace
                    ? m_topPanelScreen.right - px(1)
                    : m_topPanelScreen.left - m_subPanelSize.cx + px(1);
            }
        }
        const int maxSubX =
            std::max(leftLimit, static_cast<int>(rightLimit - m_subPanelSize.cx));
        subX = std::clamp(subX, leftLimit, maxSubX);

        int subY = m_topPanelScreen.top;
        const int maxSubY =
            std::max(topLimit, static_cast<int>(bottomLimit - m_subPanelSize.cy));
        subY = std::clamp(subY, topLimit, maxSubY);
        m_subPanelScreen = RECT{
            subX, subY, subX + m_subPanelSize.cx, subY + m_subPanelSize.cy};
    }

    void BuildItemRects(
        const RECT& panel,
        const std::vector<ThemedMenuItem>& items,
        std::vector<RECT>& rects) const {
        rects.assign(items.size(), RECT{});
        int y = panel.top + m_panelPadY;
        const int left = panel.left + m_panelPadX;
        const int right = panel.right - m_panelPadX;
        for (size_t i = 0; i < items.size(); ++i) {
            const int height = items[i].kind == ThemedMenuItem::Kind::Separator
                ? m_separatorHeight
                : m_rowHeight;
            if (right > left && height > 0) {
                rects[i] = RECT{left, y, right, y + height};
            }
            y += height;
        }
    }

    void UpdateWindowRegion() {
        if (!m_hwnd) return;
        const int diameter = std::max(2, m_panelRadius * 2);
        HRGN region = CreateRoundRectRgn(
            m_topPanel.left, m_topPanel.top,
            m_topPanel.right, m_topPanel.bottom,
            diameter, diameter);
        if (!region) return;

        if (m_submenuOpen) {
            HRGN subRegion = CreateRoundRectRgn(
                m_subPanel.left, m_subPanel.top,
                m_subPanel.right, m_subPanel.bottom,
                diameter, diameter);
            if (subRegion) {
                HRGN combined = CreateRectRgn(0, 0, 0, 0);
                if (combined &&
                    CombineRgn(combined, region, subRegion, RGN_OR) != ERROR) {
                    DeleteObject(region);
                    region = combined;
                } else if (combined) {
                    DeleteObject(combined);
                }
                DeleteObject(subRegion);
            }
        }
        if (!SetWindowRgn(m_hwnd, region, TRUE)) DeleteObject(region);
    }

    void ApplyGeometry(bool updateNow) {
        if (!m_hwnd) return;
        RECT bounds = m_topPanelScreen;
        if (m_submenuOpen) {
            RECT united{};
            if (UnionRect(&united, &m_topPanelScreen, &m_subPanelScreen)) {
                bounds = united;
            }
        }
        m_windowOrigin = POINT{bounds.left, bounds.top};
        m_topPanel = OffsetRectCopy(
            m_topPanelScreen, -m_windowOrigin.x, -m_windowOrigin.y);
        m_subPanel = m_submenuOpen
            ? OffsetRectCopy(
                m_subPanelScreen, -m_windowOrigin.x, -m_windowOrigin.y)
            : RECT{};
        BuildItemRects(m_topPanel, m_topItems, m_topRects);
        if (m_submenuOpen) {
            BuildItemRects(m_subPanel, m_subItems, m_subRects);
        } else {
            m_subRects.clear();
        }

        SetWindowPos(
            m_hwnd, nullptr,
            bounds.left, bounds.top,
            bounds.right - bounds.left, bounds.bottom - bounds.top,
            SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        UpdateWindowRegion();
        if (updateNow) {
            InvalidateRect(m_hwnd, nullptr, FALSE);
            UpdateWindow(m_hwnd);
        }
    }

    void EnsureBackBuffer(HDC reference, int width, int height) {
        if (width <= 0 || height <= 0) return;
        if (m_memDc && m_memBitmap &&
            m_memSize.cx == width && m_memSize.cy == height) {
            return;
        }
        ReleaseBackBuffer();
        HDC dc = CreateCompatibleDC(reference);
        HBITMAP bitmap = dc ? CreateCompatibleBitmap(reference, width, height) : nullptr;
        if (!dc || !bitmap) {
            if (bitmap) DeleteObject(bitmap);
            if (dc) DeleteDC(dc);
            return;
        }
        m_memDc = dc;
        m_memBitmap = bitmap;
        m_oldBitmap = SelectObject(m_memDc, m_memBitmap);
        m_memSize = SIZE{width, height};
    }

    void OnPaint(HWND hwnd) {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd, &paint);
        RECT client{};
        GetClientRect(hwnd, &client);
        const int width = client.right - client.left;
        const int height = client.bottom - client.top;
        if (width <= 0 || height <= 0) {
            EndPaint(hwnd, &paint);
            return;
        }
        EnsureBackBuffer(dc, width, height);
        if (m_memDc && m_memBitmap) {
            DrawMenu(m_memDc);
            BitBlt(dc, 0, 0, width, height, m_memDc, 0, 0, SRCCOPY);
        } else {
            DrawMenu(dc);
        }
        EndPaint(hwnd, &paint);
    }

    RECT CheckColumnRect(const RECT& row) const {
        return RECT{
            row.left + m_rowPadLeft,
            row.top,
            row.left + m_rowPadLeft + m_checkColumnWidth,
            row.bottom};
    }

    RECT ArrowColumnRect(const RECT& row) const {
        return RECT{
            row.right - m_rowPadRight - m_arrowColumnWidth,
            row.top,
            row.right - m_rowPadRight,
            row.bottom};
    }

    RECT RowTextRect(const RECT& row, bool isSubmenu) const {
        RECT text = row;
        text.left += m_rowPadLeft + m_checkColumnWidth;
        text.right -= m_rowPadRight + (isSubmenu ? 0 : m_arrowColumnWidth);
        return text;
    }

    void DrawCheckMark(
        Gdiplus::Graphics& graphics,
        const RECT& rect,
        COLORREF color) const {
        const int cx = (rect.left + rect.right) / 2;
        const int cy = (rect.top + rect.bottom) / 2;
        Gdiplus::Pen pen(
            pinyin_ui::ToColor(color),
            static_cast<Gdiplus::REAL>(std::max(1, px(2))));
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        const Gdiplus::Point points[3] = {
            Gdiplus::Point(cx - px(5), cy),
            Gdiplus::Point(cx - px(1), cy + px(4)),
            Gdiplus::Point(cx + px(6), cy - px(4)),
        };
        graphics.DrawLines(&pen, points, 3);
    }

    void DrawSubmenuArrow(
        Gdiplus::Graphics& graphics,
        const RECT& rect,
        COLORREF color) const {
        const int cx = (rect.left + rect.right) / 2;
        const int cy = (rect.top + rect.bottom) / 2;
        Gdiplus::Pen pen(
            pinyin_ui::ToColor(color),
            static_cast<Gdiplus::REAL>(std::max(1, px(2))));
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        const Gdiplus::Point points[3] = {
            Gdiplus::Point(cx - px(3), cy - px(5)),
            Gdiplus::Point(cx + px(3), cy),
            Gdiplus::Point(cx - px(3), cy + px(5)),
        };
        graphics.DrawLines(&pen, points, 3);
    }

    void DrawPanelDecorations(
        Gdiplus::Graphics& graphics,
        const RECT& panel,
        const std::vector<ThemedMenuItem>& items,
        const std::vector<RECT>& rects,
        int activeIndex,
        bool isSubmenu) const {
        pinyin_ui::FillRoundedRect(
            graphics, panel, m_panelRadius, m_theme.control);
        RECT border = panel;
        const int borderInset = px(1);
        InflateRect(&border, -borderInset, -borderInset);
        pinyin_ui::StrokeRoundedRect(
            graphics, border,
            std::max(1, m_panelRadius - borderInset),
            m_theme.borderStrong,
            std::max(1, px(1)));

        for (size_t i = 0; i < items.size() && i < rects.size(); ++i) {
            const ThemedMenuItem& item = items[i];
            const RECT& row = rects[i];
            const int rowBottom = row.bottom - row.top;
            if (rowBottom <= 0) continue;
            if (item.kind == ThemedMenuItem::Kind::Separator) {
                const int midY = (row.top + row.bottom) / 2;
                Gdiplus::Pen pen(
                    pinyin_ui::ToColor(m_theme.border),
                    static_cast<Gdiplus::REAL>(std::max(1, px(1))));
                graphics.DrawLine(
                    &pen,
                    panel.left + px(10), midY,
                    panel.right - px(10), midY);
                continue;
            }

            const bool active =
                i == static_cast<size_t>(activeIndex) && !item.disabled;
            if (item.disabled) {
                RECT fill = row;
                const int inset = px(1);
                InflateRect(&fill, -inset, -inset);
                pinyin_ui::FillRoundedRect(
                    graphics, fill, m_rowRadius, m_theme.disabled);
            } else if (active) {
                RECT fill = row;
                const int inset = px(1);
                InflateRect(&fill, -inset, -inset);
                pinyin_ui::FillRoundedRect(
                    graphics, fill, m_rowRadius, m_theme.accentSoft);
            }
            if (item.checked) {
                const RECT checkColumn = CheckColumnRect(row);
                if (item.disabled) {
                    DrawCheckMark(graphics, checkColumn, m_theme.muted);
                } else {
                    const int cx = (checkColumn.left + checkColumn.right) / 2;
                    const int cy = (checkColumn.top + checkColumn.bottom) / 2;
                    const int badgeSize = px(16);
                    const RECT badge{
                        cx - badgeSize / 2,
                        cy - badgeSize / 2,
                        cx + (badgeSize + 1) / 2,
                        cy + (badgeSize + 1) / 2};
                    pinyin_ui::FillRoundedRect(
                        graphics, badge, px(4), m_theme.accent);
                    DrawCheckMark(graphics, badge, m_theme.onAccent);
                }
            }
            if (!isSubmenu && item.kind == ThemedMenuItem::Kind::Submenu) {
                const COLORREF arrowColor = item.disabled
                    ? m_theme.muted
                    : ((active || m_submenuOpen) ? m_theme.accent : m_theme.muted);
                DrawSubmenuArrow(graphics, ArrowColumnRect(row), arrowColor);
            }
        }
    }

    void DrawPanelText(
        HDC dc,
        const std::vector<ThemedMenuItem>& items,
        const std::vector<RECT>& rects,
        int activeIndex,
        bool isSubmenu) const {
        for (size_t i = 0; i < items.size() && i < rects.size(); ++i) {
            const ThemedMenuItem& item = items[i];
            if (item.kind == ThemedMenuItem::Kind::Separator) continue;
            const bool active =
                i == static_cast<size_t>(activeIndex) && !item.disabled;
            const bool emphasized = !item.disabled && (active || item.checked);
            const COLORREF color = item.disabled
                ? m_theme.muted
                : (emphasized ? m_theme.accent : m_theme.text);
            pinyin_ui::DrawTextLine(
                dc, item.label, RowTextRect(rects[i], isSubmenu),
                emphasized ? m_fontBold : m_fontBody,
                color,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }

    void DrawMenu(HDC dc) {
        {
            Gdiplus::Graphics graphics(dc);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            graphics.Clear(pinyin_ui::ToColor(m_theme.control));
            DrawPanelDecorations(
                graphics, m_topPanel, m_topItems, m_topRects,
                m_activeTop, false);
            if (m_submenuOpen) {
                DrawPanelDecorations(
                    graphics, m_subPanel, m_subItems, m_subRects,
                    m_activeSub, true);
            }
        }
        DrawPanelText(dc, m_topItems, m_topRects, m_activeTop, false);
        if (m_submenuOpen) {
            DrawPanelText(dc, m_subItems, m_subRects, m_activeSub, true);
        }
    }

    int HitTestItems(
        const std::vector<ThemedMenuItem>& items,
        const std::vector<RECT>& rects,
        POINT pt) const {
        for (size_t i = 0; i < items.size() && i < rects.size(); ++i) {
            if (items[i].kind == ThemedMenuItem::Kind::Separator) continue;
            if (PtInRect(&rects[i], pt)) return static_cast<int>(i);
        }
        return -1;
    }

    int FindFirstSelectable(
        const std::vector<ThemedMenuItem>& items) const {
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].kind != ThemedMenuItem::Kind::Separator &&
                !items[i].disabled) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    int FindLastSelectable(
        const std::vector<ThemedMenuItem>& items) const {
        for (int i = static_cast<int>(items.size()) - 1; i >= 0; --i) {
            if (items[static_cast<size_t>(i)].kind !=
                    ThemedMenuItem::Kind::Separator &&
                !items[static_cast<size_t>(i)].disabled) {
                return i;
            }
        }
        return -1;
    }

    int FindNextSelectable(
        const std::vector<ThemedMenuItem>& items,
        int from,
        int delta) const {
        const int count = static_cast<int>(items.size());
        if (count <= 0) return -1;
        if (from < 0) {
            return delta > 0 ? FindFirstSelectable(items) : FindLastSelectable(items);
        }
        int index = from;
        for (int step = 0; step < count; ++step) {
            index = (index + delta + count) % count;
            const ThemedMenuItem& item = items[static_cast<size_t>(index)];
            if (item.kind != ThemedMenuItem::Kind::Separator && !item.disabled) {
                return index;
            }
        }
        return -1;
    }

    int FindCheckedSubmenuIndex() const {
        for (size_t i = 0; i < m_subItems.size(); ++i) {
            if (m_subItems[i].checked) return static_cast<int>(i);
        }
        return -1;
    }

    void OpenSubmenu(bool viaKeyboard) {
        if (m_submenuOpen) {
            if (viaKeyboard && m_activeSub < 0) {
                const int checked = FindCheckedSubmenuIndex();
                m_activeSub = checked >= 0 ? checked : FindFirstSelectable(m_subItems);
            }
            Refresh();
            return;
        }
        m_activeTop = m_submenuTopIndex;
        m_submenuOpen = true;
        if (viaKeyboard) {
            const int checked = FindCheckedSubmenuIndex();
            m_activeSub = checked >= 0 ? checked : FindFirstSelectable(m_subItems);
        } else {
            m_activeSub = -1;
        }
        PositionPanels();
        ApplyGeometry(true);
    }

    void CloseSubmenu() {
        if (!m_submenuOpen) return;
        m_submenuOpen = false;
        m_activeSub = -1;
        m_subPanel = {};
        m_subRects.clear();
        ApplyGeometry(true);
    }

    void OnMouseMove(POINT pt) {
        KillTimer(m_hwnd, kSubmenuCloseTimerId);

        if (m_submenuOpen) {
            const int subHit = HitTestItems(m_subItems, m_subRects, pt);
            if (subHit >= 0) {
                if (m_activeTop != m_submenuTopIndex || m_activeSub != subHit) {
                    m_activeTop = m_submenuTopIndex;
                    m_activeSub = subHit;
                    Refresh();
                }
                return;
            }
        }

        const int topHit = HitTestItems(m_topItems, m_topRects, pt);
        if (topHit >= 0) {
            const ThemedMenuItem& item = m_topItems[static_cast<size_t>(topHit)];
            if (item.disabled) {
                const bool changed = m_activeTop != -1 || m_activeSub != -1 ||
                    m_submenuOpen;
                m_activeTop = -1;
                m_activeSub = -1;
                if (m_submenuOpen) {
                    CloseSubmenu();
                } else if (changed) {
                    Refresh();
                }
                return;
            }
            if (item.kind == ThemedMenuItem::Kind::Submenu) {
                if (!m_submenuOpen) {
                    m_activeTop = topHit;
                    m_activeSub = -1;
                    OpenSubmenu(false);
                } else if (m_activeTop != topHit || m_activeSub != -1) {
                    m_activeTop = topHit;
                    m_activeSub = -1;
                    Refresh();
                }
                return;
            }

            const bool changed =
                m_activeTop != topHit || m_activeSub != -1 || m_submenuOpen;
            m_activeTop = topHit;
            m_activeSub = -1;
            if (m_submenuOpen) {
                CloseSubmenu();
            } else if (changed) {
                Refresh();
            }
            return;
        }

        if (m_activeTop != -1 || m_activeSub != -1) {
            m_activeTop = -1;
            m_activeSub = -1;
            Refresh();
        }
        if (m_submenuOpen && !PtInRect(&m_topPanel, pt) &&
            !PtInRect(&m_subPanel, pt)) {
            SetTimer(m_hwnd, kSubmenuCloseTimerId, kSubmenuCloseDelayMs, nullptr);
        }
    }

    void OnLButtonDown(POINT pt) {
        if (m_submenuOpen) {
            const int subHit = HitTestItems(m_subItems, m_subRects, pt);
            if (subHit >= 0) {
                m_activeTop = m_submenuTopIndex;
                m_activeSub = subHit;
                m_pressed = PressState{PressRegion::Submenu, subHit};
                Refresh();
                return;
            }
        }

        const int topHit = HitTestItems(m_topItems, m_topRects, pt);
        if (topHit >= 0) {
            const ThemedMenuItem& item = m_topItems[static_cast<size_t>(topHit)];
            if (item.disabled) {
                m_pressed = PressState{};
                m_activeTop = -1;
                m_activeSub = -1;
                if (m_submenuOpen) {
                    CloseSubmenu();
                } else {
                    Refresh();
                }
                return;
            }

            if (m_submenuOpen && item.kind != ThemedMenuItem::Kind::Submenu) {
                m_activeTop = topHit;
                m_activeSub = -1;
                CloseSubmenu();
            } else {
                m_activeTop = topHit;
                m_activeSub = -1;
            }
            m_pressed = PressState{PressRegion::Top, topHit};
            if (item.kind == ThemedMenuItem::Kind::Submenu && !m_submenuOpen) {
                OpenSubmenu(false);
            } else {
                Refresh();
            }
            return;
        }

        if (PtInRect(&m_topPanel, pt) ||
            (m_submenuOpen && PtInRect(&m_subPanel, pt))) {
            m_pressed = PressState{};
            m_activeTop = -1;
            m_activeSub = -1;
            Refresh();
            return;
        }
        Finish(0);
    }

    void OnLButtonUp(POINT pt) {
        const PressState pressed = m_pressed;
        m_pressed = PressState{};
        if (pressed.region == PressRegion::None) return;

        if (pressed.region == PressRegion::Top) {
            const int hit = HitTestItems(m_topItems, m_topRects, pt);
            if (hit == pressed.index && hit >= 0) {
                const ThemedMenuItem& item =
                    m_topItems[static_cast<size_t>(hit)];
                if (!item.disabled) {
                    if (item.kind == ThemedMenuItem::Kind::Submenu) {
                        if (!m_submenuOpen) {
                            OpenSubmenu(false);
                        } else {
                            Refresh();
                        }
                        return;
                    }
                    Finish(item.commandId);
                    return;
                }
            }
        } else if (pressed.region == PressRegion::Submenu) {
            const int hit = HitTestItems(m_subItems, m_subRects, pt);
            if (hit == pressed.index && hit >= 0) {
                const ThemedMenuItem& item =
                    m_subItems[static_cast<size_t>(hit)];
                if (!item.disabled) {
                    Finish(item.commandId);
                    return;
                }
            }
        }
        Refresh();
    }

    void OnTimer(UINT_PTR timerId) {
        if (timerId != kSubmenuCloseTimerId) return;
        KillTimer(m_hwnd, kSubmenuCloseTimerId);
        if (!m_submenuOpen) return;

        POINT screenPt{};
        if (!GetCursorPos(&screenPt)) {
            CloseSubmenu();
            return;
        }
        POINT clientPt = screenPt;
        ScreenToClient(m_hwnd, &clientPt);
        const bool insideSubmenu = PtInRect(&m_subPanel, clientPt) != 0;
        const bool onParent =
            HitTestItems(m_topItems, m_topRects, clientPt) == m_submenuTopIndex;
        if (!insideSubmenu && !onParent) {
            m_activeTop = -1;
            m_activeSub = -1;
            CloseSubmenu();
        }
    }

    void ActivateItem(
        const std::vector<ThemedMenuItem>& items,
        int index) {
        if (index < 0 || index >= static_cast<int>(items.size())) return;
        const ThemedMenuItem& item = items[static_cast<size_t>(index)];
        if (item.kind == ThemedMenuItem::Kind::Separator || item.disabled) return;
        Finish(item.commandId);
    }

    bool HandleKeyDown(WPARAM key) {
        switch (key) {
        case VK_ESCAPE:
            if (m_submenuOpen) {
                m_activeTop = m_submenuTopIndex;
                CloseSubmenu();
            } else {
                Finish(0);
            }
            return true;
        case VK_LEFT:
            if (m_submenuOpen) {
                m_activeTop = m_submenuTopIndex;
                CloseSubmenu();
            }
            return true;
        case VK_RIGHT:
            if (!m_submenuOpen) {
                if (m_activeTop < 0) {
                    m_activeTop = FindFirstSelectable(m_topItems);
                }
                if (m_activeTop >= 0 &&
                    m_topItems[static_cast<size_t>(m_activeTop)].kind ==
                        ThemedMenuItem::Kind::Submenu) {
                    OpenSubmenu(true);
                } else {
                    Refresh();
                }
            }
            return true;
        case VK_UP:
        case VK_DOWN: {
            const int delta = key == VK_DOWN ? 1 : -1;
            if (m_submenuOpen) {
                if (m_activeSub < 0) {
                    m_activeSub = delta > 0
                        ? FindFirstSelectable(m_subItems)
                        : FindLastSelectable(m_subItems);
                } else {
                    m_activeSub = FindNextSelectable(m_subItems, m_activeSub, delta);
                }
            } else {
                m_activeTop = FindNextSelectable(m_topItems, m_activeTop, delta);
            }
            Refresh();
            return true;
        }
        case VK_HOME:
        case VK_END: {
            const bool first = key == VK_HOME;
            if (m_submenuOpen) {
                m_activeSub = first
                    ? FindFirstSelectable(m_subItems)
                    : FindLastSelectable(m_subItems);
            } else {
                m_activeTop = first
                    ? FindFirstSelectable(m_topItems)
                    : FindLastSelectable(m_topItems);
            }
            Refresh();
            return true;
        }
        case VK_RETURN:
        case VK_SPACE: {
            if (m_submenuOpen) {
                if (m_activeSub < 0) {
                    const int checked = FindCheckedSubmenuIndex();
                    m_activeSub = checked >= 0
                        ? checked
                        : FindFirstSelectable(m_subItems);
                }
                ActivateItem(m_subItems, m_activeSub);
            } else {
                if (m_activeTop < 0) {
                    m_activeTop = FindFirstSelectable(m_topItems);
                }
                if (m_activeTop >= 0) {
                    const ThemedMenuItem& item =
                        m_topItems[static_cast<size_t>(m_activeTop)];
                    if (item.kind == ThemedMenuItem::Kind::Submenu) {
                        OpenSubmenu(true);
                    } else {
                        ActivateItem(m_topItems, m_activeTop);
                    }
                }
            }
            return true;
        }
        case VK_TAB:
            Finish(0);
            return true;
        default:
            return false;
        }
    }

    void OnDpiChanged(UINT newDpi) {
        if (!newDpi || newDpi == m_dpi) return;
        m_dpi = newDpi;
        if (!CreateFonts() || !ComputeMetrics()) return;
        PositionPanels();
        ApplyGeometry(true);
    }

    void OnThemeChanged() {
        m_theme = pinyin_theme::ResolveUiPalette(m_settings);
        Refresh();
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        auto* self = reinterpret_cast<ThemedLangBarMenu*>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            self = static_cast<ThemedLangBarMenu*>(create->lpCreateParams);
            if (self) self->m_hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd, message, wParam, lParam);

        switch (message) {
        case WM_NCCREATE:
        case WM_CREATE:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        case WM_ERASEBKGND:
            return TRUE;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_PAINT:
            self->OnPaint(hwnd);
            return 0;
        case WM_MOUSEMOVE:
            self->OnMouseMove(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_LBUTTONDOWN:
            self->OnLButtonDown(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_LBUTTONUP:
            self->OnLButtonUp(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_RBUTTONDOWN:
            self->Finish(0);
            return 0;
        case WM_MOUSEWHEEL:
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (wParam == VK_F4 && (GetKeyState(VK_MENU) & 0x8000)) {
                self->Finish(0);
            } else {
                self->HandleKeyDown(wParam);
            }
            return 0;
        case WM_KEYUP:
        case WM_SYSKEYUP:
        case WM_CHAR:
        case WM_DEADCHAR:
        case WM_SYSCHAR:
        case WM_SYSDEADCHAR:
            return 0;
        case WM_TIMER:
            self->OnTimer(wParam);
            return 0;
        case WM_CAPTURECHANGED:
            if (!self->m_done) self->Finish(0);
            return 0;
        case WM_CANCELMODE:
        case WM_CLOSE:
            self->Finish(0);
            return 0;
        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wParam);
            if (newDpi) self->OnDpiChanged(newDpi);
            return 0;
        }
        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE:
            self->OnThemeChanged();
            return 0;
        case WM_DESTROY:
            if (GetCapture() == hwnd) ReleaseCapture();
            return 0;
        case WM_NCDESTROY:
            if (self->m_hwnd == hwnd) self->m_hwnd = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return DefWindowProcW(hwnd, message, wParam, lParam);
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }
};

} // namespace

HICON CPinyinTextService::createModeIcon() {
    syncChineseModeFromCompartment(false);
    const bool capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    const wchar_t* glyph = capsLock ? L"A" : (m_chineseModeCache ? L"中" : L"英");

    const bool darkTaskbar = TaskbarBackgroundIsDark();

    constexpr int kSize = 32;
    Gdiplus::Bitmap bitmap(kSize, kSize, PixelFormat32bppARGB);
    if (bitmap.GetLastStatus() != Gdiplus::Ok) return nullptr;
    Gdiplus::Graphics graphics(&bitmap);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    graphics.Clear(Gdiplus::Color(0, 0, 0, 0));

    const Gdiplus::REAL emSize = 28.0f;
    const Gdiplus::RectF glyphBounds = GetModeIconGlyphBounds(glyph, emSize);
    if (glyphBounds.Width <= 0.0f || glyphBounds.Height <= 0.0f) return nullptr;
    const Gdiplus::REAL targetHeight = 26.0f;
    const Gdiplus::REAL scale = targetHeight / glyphBounds.Height;
    // 以真实字形轮廓居中，中、英、A 共用同一套坐标变换。
    const Gdiplus::REAL offsetX = kSize / 2.0f - (glyphBounds.X + glyphBounds.Width / 2.0f) * scale;
    const Gdiplus::REAL offsetY = kSize / 2.0f - (glyphBounds.Y + glyphBounds.Height / 2.0f) * scale;
    const Gdiplus::Matrix transform(scale, 0.0f, 0.0f, scale, offsetX, offsetY);

    Gdiplus::GraphicsPath path;
    Gdiplus::FontFamily family(L"Microsoft YaHei UI");
    Gdiplus::StringFormat format;
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    if (path.AddString(glyph, -1, &family, Gdiplus::FontStyleRegular, emSize,
                       Gdiplus::RectF(0.0f, 0.0f, kModeIconLayoutSize, kModeIconLayoutSize), &format) != Gdiplus::Ok) {
        return nullptr;
    }
    if (path.Transform(&transform) != Gdiplus::Ok) return nullptr;
    Gdiplus::SolidBrush brush(ModeIconTextColor(darkTaskbar));
    graphics.FillPath(&brush, &path);
    graphics.Flush();

    HICON icon = nullptr;
    return bitmap.GetHICON(&icon) == Gdiplus::Ok ? icon : nullptr;
}

STDMETHODIMP CPinyinTextService::GetInfo(TF_LANGBARITEMINFO* pInfo) {
    if (!pInfo) return E_POINTER;
    *pInfo = {};
    pInfo->clsidService = CLSID_PinyinIME;
    pInfo->guidItem = GUID_LBI_INPUTMODE;
    pInfo->dwStyle = TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY;
    pInfo->ulSort = 0;
    wcscpy_s(pInfo->szDescription, L"极简拼音输入法");
    return S_OK;
}

STDMETHODIMP CPinyinTextService::GetStatus(DWORD* pdwStatus) {
    if (!pdwStatus) return E_POINTER;
    *pdwStatus = 0;
    return S_OK;
}

STDMETHODIMP CPinyinTextService::Show(BOOL) {
    return S_OK;
}

STDMETHODIMP CPinyinTextService::GetTooltipString(BSTR* pbstrToolTip) {
    if (!pbstrToolTip) return E_POINTER;
    *pbstrToolTip = nullptr;
    const wchar_t* text = m_chineseModeCache
        ? L"极简拼音输入法：中文模式"
        : L"极简拼音输入法：英文模式";
    if ((GetKeyState(VK_CAPITAL) & 1) != 0) {
        text = L"极简拼音输入法：Caps Lock 开启";
    }
    *pbstrToolTip = SysAllocString(text);
    return *pbstrToolTip ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP CPinyinTextService::OnClick(TfLBIClick click, POINT pt, const RECT*) {
    if (click == TF_LBI_CLK_LEFT) {
        if ((GetKeyState(VK_CAPITAL) & 1) != 0) return S_OK;
        if (!commitRawInputBuffer()) return S_OK;
        setChineseMode(!isChineseMode());
        updateLangBarIcon();
        return S_OK;
    }

    if (click != TF_LBI_CLK_RIGHT) return S_OK;
    syncChineseModeFromCompartment(false);
    const bool capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    const bool chinese = m_chineseModeCache;
    HWND owner = (m_candidateWin.m_hwnd && IsWindow(m_candidateWin.m_hwnd))
        ? m_candidateWin.m_hwnd
        : GetForegroundWindow();
    const UINT command = ThemedLangBarMenu::Show(
        g_hDllInst, owner, pt, m_settings, chinese, capsLock);
    if (owner) PostMessageW(owner, WM_NULL, 0, 0);

    handleLangBarMenuCommand(command);
    return S_OK;
}

void CPinyinTextService::handleLangBarMenuCommand(UINT command) {
    const bool capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    InputMode selectedMode = InputMode::FullPinyin;
    DoublePinyinScheme selectedScheme = m_settings.doublePinyinScheme;
    if (DecodeInputSchemeCommand(command, &selectedMode, &selectedScheme)) {
        const bool modeChanged = m_settings.inputMode != selectedMode;
        const bool schemeChanged =
            selectedMode == InputMode::DoublePinyin &&
            m_settings.doublePinyinScheme != selectedScheme;
        if (!modeChanged && !schemeChanged) return;

        m_settings.inputMode = selectedMode;
        if (selectedMode == InputMode::DoublePinyin) {
            m_settings.doublePinyinScheme = selectedScheme;
        }
        persistSettings();
        handleSettingsChanged();
        return;
    }

    if (command == kLangBarCommandChineseMode ||
        command == kLangBarCommandEnglishMode) {
        if (!capsLock && commitRawInputBuffer()) {
            setChineseMode(command == kLangBarCommandChineseMode);
            updateLangBarIcon();
        }
    } else if (command == kLangBarCommandSettings) {
        openHelper(false);
    } else if (command == kLangBarCommandFeedback) {
        openHelper(true);
    }
}

STDMETHODIMP CPinyinTextService::InitMenu(ITfMenu* pMenu) {
    if (!pMenu) return E_INVALIDARG;
    syncChineseModeFromCompartment(false);
    const bool capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    const bool chinese = m_chineseModeCache;
    DWORD modeFlags = capsLock ? TF_LBMENUF_GRAYED : 0;

    ITfMenu* inputSchemeMenu = nullptr;
    HRESULT hr = pMenu->AddMenuItem(
        kLangBarCommandInputSchemeSubmenu, TF_LBMENUF_SUBMENU, nullptr, nullptr,
        L"输入方案", static_cast<ULONG>(wcslen(L"输入方案")), &inputSchemeMenu);
    if (FAILED(hr)) return hr;
    if (!inputSchemeMenu) return E_FAIL;
    hr = AddInputSchemeItemsToTfMenu(inputSchemeMenu, m_settings);
    inputSchemeMenu->Release();
    if (FAILED(hr)) return hr;

    hr = pMenu->AddMenuItem(0, TF_LBMENUF_SEPARATOR, nullptr, nullptr,
                            nullptr, 0, nullptr);
    if (FAILED(hr)) return hr;
    hr = pMenu->AddMenuItem(
        kLangBarCommandChineseMode,
        modeFlags | (chinese ? TF_LBMENUF_RADIOCHECKED : 0),
        nullptr, nullptr,
        L"中文模式", static_cast<ULONG>(wcslen(L"中文模式")), nullptr);
    if (FAILED(hr)) return hr;
    hr = pMenu->AddMenuItem(
        kLangBarCommandEnglishMode,
        modeFlags | (!chinese ? TF_LBMENUF_RADIOCHECKED : 0),
        nullptr, nullptr,
        L"英文模式", static_cast<ULONG>(wcslen(L"英文模式")), nullptr);
    if (FAILED(hr)) return hr;
    hr = pMenu->AddMenuItem(0, TF_LBMENUF_SEPARATOR, nullptr, nullptr,
                            nullptr, 0, nullptr);
    if (FAILED(hr)) return hr;
    hr = pMenu->AddMenuItem(kLangBarCommandSettings, 0, nullptr, nullptr,
                            L"设置", static_cast<ULONG>(wcslen(L"设置")), nullptr);
    if (FAILED(hr)) return hr;
    return pMenu->AddMenuItem(kLangBarCommandFeedback, 0, nullptr, nullptr,
                              L"反馈", static_cast<ULONG>(wcslen(L"反馈")), nullptr);
}

STDMETHODIMP CPinyinTextService::OnMenuSelect(UINT wID) {
    handleLangBarMenuCommand(wID);
    return S_OK;
}

STDMETHODIMP CPinyinTextService::GetIcon(HICON* phIcon) {
    if (!phIcon) return E_POINTER;
    *phIcon = createModeIcon();
    return *phIcon ? S_OK : E_FAIL;
}

STDMETHODIMP CPinyinTextService::GetText(BSTR* pbstrText) {
    if (!pbstrText) return E_POINTER;
    *pbstrText = SysAllocString(L"");
    return *pbstrText ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP CPinyinTextService::AdviseSink(REFIID riid, IUnknown* punk, DWORD* pdwCookie) {
    if (riid != IID_ITfLangBarItemSink) return E_NOINTERFACE;
    if (!punk || !pdwCookie) return E_INVALIDARG;
    if (m_pLangBarItemSink) return E_UNEXPECTED;
    if (FAILED(punk->QueryInterface(IID_ITfLangBarItemSink,
            (void**)&m_pLangBarItemSink)) || !m_pLangBarItemSink) {
        return E_NOINTERFACE;
    }
    m_dwLangBarSinkCookie = 1;
    *pdwCookie = m_dwLangBarSinkCookie;
    return S_OK;
}

STDMETHODIMP CPinyinTextService::UnadviseSink(DWORD dwCookie) {
    if (!m_pLangBarItemSink || dwCookie != m_dwLangBarSinkCookie) return E_INVALIDARG;
    m_pLangBarItemSink->Release();
    m_pLangBarItemSink = nullptr;
    m_dwLangBarSinkCookie = 0;
    return S_OK;
}

// ==================== IUnknown ====================
STDMETHODIMP CPinyinTextService::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;

    if (riid == IID_IUnknown || riid == IID_ITfTextInputProcessorEx) {
        *ppv = static_cast<ITfTextInputProcessorEx*>(this);
    } else if (riid == IID_ITfTextInputProcessor) {
        *ppv = static_cast<ITfTextInputProcessor*>(this);
    } else if (riid == IID_ITfKeyEventSink) {
        *ppv = static_cast<ITfKeyEventSink*>(this);
    } else if (riid == IID_ITfCompositionSink) {
        *ppv = static_cast<ITfCompositionSink*>(this);
    } else if (riid == IID_ITfThreadMgrEventSink) {
        *ppv = static_cast<ITfThreadMgrEventSink*>(this);
    } else if (riid == IID_ITfThreadFocusSink) {
        *ppv = static_cast<ITfThreadFocusSink*>(this);
    } else if (riid == IID_ITfDisplayAttributeProvider) {
        *ppv = static_cast<ITfDisplayAttributeProvider*>(this);
    } else if (riid == IID_ITfCompartmentEventSink) {
        *ppv = static_cast<ITfCompartmentEventSink*>(this);
    } else if (riid == IID_ITfLangBarItemButton) {
        *ppv = static_cast<ITfLangBarItemButton*>(this);
    } else if (riid == IID_ITfLangBarItem) {
        *ppv = static_cast<ITfLangBarItem*>(static_cast<ITfLangBarItemButton*>(this));
    } else if (riid == IID_ITfSource) {
        *ppv = static_cast<ITfSource*>(this);
    } else {
        return E_NOINTERFACE;
    }

    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) CPinyinTextService::AddRef() {
    return InterlockedIncrement(&m_cRef);
}

STDMETHODIMP_(ULONG) CPinyinTextService::Release() {
    LONG c = InterlockedDecrement(&m_cRef);
    if (c == 0) {
        delete this;
        InterlockedDecrement(&g_cDllRef);
    }
    return c;
}

// ==================== ITfTextInputProcessorEx ====================
STDMETHODIMP CPinyinTextService::ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD dwFlags) {
    if (!ptim) return E_INVALIDARG;
    if (m_pThreadMgr) {
        PINYIN_TSF_TRACE("ActivateEx ignored: already active (tid=%u)", static_cast<unsigned>(m_clientId));
        return S_OK;
    }

    m_pThreadMgr = ptim;
    m_pThreadMgr->AddRef();
    m_clientId = tid;
    m_activateFlags = dwFlags;

    // A host can activate the thread manager with ITfThreadMgrEx::ActivateEx and
    // then install a profile through ActivateProfile. In that path the TIP's
    // dwFlags can be zero even though the thread is UI-less, so query the
    // thread manager as well. The two results are OR'ed.
    DWORD activeFlags = dwFlags;
    ITfThreadMgrEx* threadMgrEx = nullptr;
    if (SUCCEEDED(m_pThreadMgr->QueryInterface(
            IID_ITfThreadMgrEx, reinterpret_cast<void**>(&threadMgrEx))) &&
        threadMgrEx) {
        DWORD managerFlags = 0;
        if (SUCCEEDED(threadMgrEx->GetActiveFlags(&managerFlags))) {
            activeFlags |= managerFlags;
        }
        threadMgrEx->Release();
    }
    m_activateFlags = activeFlags;
    m_uiLessMode = (activeFlags & TF_TMAE_UIELEMENTENABLEDONLY) != 0;
    m_comLessMode = (activeFlags & TF_TMAE_COMLESS) != 0;
    m_secureMode = (activeFlags & TF_TMAE_SECUREMODE) != 0;
    m_consoleMode = (activeFlags & TF_TMAE_CONSOLE) != 0;
    // Only the Windows 10/11 search hosts use CreateWindowInBand. Generic
    // TF_TMF_IMMERSIVEMODE apps keep the normal candidate path; the flag is
    // still logged for diagnostics.
    m_hostBandMode = IsSearchBoxHostProcess();
    PINYIN_TSF_TRACE("ActivateEx tid=%u flags=0x%lX activeFlags=0x%lX uiLess=%d comLess=%d secure=%d console=%d immersive=%d hostBand=%d",
                     static_cast<unsigned>(m_clientId), static_cast<unsigned long>(dwFlags),
                     static_cast<unsigned long>(activeFlags), m_uiLessMode ? 1 : 0,
                     m_comLessMode ? 1 : 0, m_secureMode ? 1 : 0, m_consoleMode ? 1 : 0,
                     (activeFlags & TF_TMF_IMMERSIVEMODE) != 0 ? 1 : 0,
                     m_hostBandMode ? 1 : 0);

    // 加载设置并初始化长期复用的 OpenCC 服务。
    loadSettings();
    const std::wstring installDirectory =
        pinyin_paths::ModuleDirectoryW(g_hDllInst);
    const std::wstring openccDirectory =
        pinyin_paths::JoinPath(installDirectory, L"opencc");
    const std::wstring cnDictDirectory =
        pinyin_paths::JoinPath(installDirectory, L"cn_dicts");
    m_opencc.initialize(openccDirectory);
    m_smartCandidates.initialize(cnDictDirectory);
    m_symbolsV.initialize(cnDictDirectory);
    std::string typoError;
    if (!m_typoMap.loadFromFile(pinyin_paths::Utf8FromWide(
            pinyin_paths::JoinPath(cnDictDirectory, L"pinyin_typo.tsv")),
            &typoError)) {
        OutputDebugStringA(("[PinyinIME] pinyin_typo.tsv unavailable: " +
                            typoError + "\n").c_str());
    }
    pinyin_emoji::initialize(
        pinyin_paths::JoinPath(cnDictDirectory, L"Twemoji.Mozilla.ttf"));

    // 初始化拼音引擎
    m_engine.init();
    m_engine.setSymbolsV(&m_symbolsV);
    m_engine.setSmartCandidates(&m_smartCandidates);
    m_engine.setPinyinTypoMap(&m_typoMap);
    g_pSharedEngine = &m_engine;  // 候选窗口需要通过全局指针访问引擎

    // UI-less / candidate-list data channel. BeginUIElement tells us whether
    // the host wants to draw candidates itself (games/fullscreen apps) or lets
    // this TIP draw its own window (ordinary desktop applications).
    if (!m_pCandidateUI) {
        m_pCandidateUI = new (std::nothrow) CandidateUIElement();
    }
    if (m_pCandidateUI) {
        m_pCandidateUI->SetShowCallback([this](bool show) {
            if (m_syncingCandidateUIShownState) return;
            if (m_hostDrawsCandidates) return;
            if (show) {
                ensureCandidateWindow();
                if (m_candidateWin.m_hwnd && m_engine.hasInput() &&
                    !m_engine.m_candidates.empty()) {
                    m_candidateWin.show(m_engine.getPageCandidates());
                }
            } else if (m_candidateWin.m_hwnd) {
                m_candidateWin.hide();
            }
        });
    }

    m_pUIElementMgr = nullptr;
    if (SUCCEEDED(m_pThreadMgr->QueryInterface(
            IID_ITfUIElementMgr, reinterpret_cast<void**>(&m_pUIElementMgr)))) {
        // Keep the pointer for BeginUIElement/UpdateUIElement/EndUIElement.
    } else {
        m_pUIElementMgr = nullptr;
    }
    PINYIN_TSF_TRACE("UIElementMgr=%p uilessMode=%d", m_pUIElementMgr, m_uiLessMode ? 1 : 0);

    // ── 1. 注册 KeyEventSink ──
    ITfKeystrokeMgr* pKeystrokeMgr = nullptr;
    if (SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfKeystrokeMgr, (void**)&pKeystrokeMgr))) {
        pKeystrokeMgr->AdviseKeyEventSink(m_clientId,
            static_cast<ITfKeyEventSink*>(this), TRUE);
        pKeystrokeMgr->Release();
    }

    // ── 1b. 注册文档/上下文焦点与线程焦点 sink ──
    // ITfKeyEventSink::OnSetFocus 只覆盖键盘焦点的一部分路径；
    // 切到别的应用窗口时，TSF 可能只通知 ITfThreadFocusSink。两路都接上，
    // 才能避免全屏游戏/Alt+Tab 后残留 composition 或候选窗状态。
    ITfSource* pThreadMgrSource = nullptr;
    if (SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfSource, (void**)&pThreadMgrSource)) && pThreadMgrSource) {
        pThreadMgrSource->AdviseSink(IID_ITfThreadMgrEventSink,
            static_cast<ITfThreadMgrEventSink*>(this), &m_dwThreadMgrEventCookie);
        pThreadMgrSource->AdviseSink(IID_ITfThreadFocusSink,
            static_cast<ITfThreadFocusSink*>(this), &m_dwThreadFocusCookie);
        pThreadMgrSource->Release();
    }

    // ── 2. 注册 CompartmentEventSink (监听键盘开关/转换模式) ──
    // 键盘开关状态舱室 (IME 打开/关闭)
    ITfCompartmentMgr* pCompMgr = nullptr;
    if (SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfCompartmentMgr, (void**)&pCompMgr))) {
        ITfCompartment* pComp = nullptr;
        // 键盘开关
        if (SUCCEEDED(pCompMgr->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &pComp))) {
            ITfSource* pCompSource = nullptr;
            if (SUCCEEDED(pComp->QueryInterface(IID_ITfSource, (void**)&pCompSource))) {
                pCompSource->AdviseSink(IID_ITfCompartmentEventSink,
                    static_cast<ITfCompartmentEventSink*>(this),
                    &m_dwCompartmentKeyboardCookie);
                pCompSource->Release();
            }
            pComp->Release();
        }
        // 输入模式转换
        if (SUCCEEDED(pCompMgr->GetCompartment(GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION, &pComp))) {
            ITfSource* pCompSource = nullptr;
            if (SUCCEEDED(pComp->QueryInterface(IID_ITfSource, (void**)&pCompSource))) {
                pCompSource->AdviseSink(IID_ITfCompartmentEventSink,
                    static_cast<ITfCompartmentEventSink*>(this),
                    &m_dwCompartmentConversionCookie);
                pCompSource->Release();
            }
            pComp->Release();
        }
        pCompMgr->Release();
    }

    // 以 TSF Compartment 为唯一真实状态源，初始化本地缓存。
    initializeConversionCompartment();
    m_nextDoubleQuoteOpen = true;
    m_nextSingleQuoteOpen = true;

    // 向 Windows 8+ Input Indicator 注册 GUID_LBI_INPUTMODE 模式按钮。
    // A UI-less/console host owns the UI, so do not create an unrelated
    // language-bar item there. The normal desktop path keeps the existing
    // indicator behaviour.
    if (!m_uiLessMode && !m_comLessMode && !m_consoleMode) {
        addLangBarItem();
        updateLangBarIcon();
    }

    // ── 3. 注册 DisplayAttributeProvider (组合文本显示属性) ──
    ITfSourceSingle* pSourceSingle = nullptr;
    if (SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfSourceSingle, (void**)&pSourceSingle))) {
        pSourceSingle->AdviseSingleSink(m_clientId, IID_ITfDisplayAttributeProvider,
            static_cast<ITfDisplayAttributeProvider*>(this));
        m_dwDisplayAttrCookie = 1;  // ITfSourceSingle 不使用 cookie, 标记已安装
        pSourceSingle->Release();
    }

    // Normal desktop hosts create the window eagerly. UI-less hosts and the
    // search hosts defer creation until the first candidate display, when the
    // SearchHost window and its band are available.
    if (!m_uiLessMode && !m_consoleMode && !m_hostBandMode) {
        ensureCandidateWindow();
    }

    PINYIN_TSF_TRACE("ActivateEx complete uiLess=%d hostBand=%d candidateWindow=%p",
                     m_uiLessMode ? 1 : 0, m_hostBandMode ? 1 : 0,
                     m_candidateWin.m_hwnd);
    return S_OK;
}

STDMETHODIMP CPinyinTextService::Deactivate() {
    PINYIN_TSF_TRACE("Deactivate start composing=%d pending=%d",
                     m_bComposing ? 1 : 0, static_cast<int>(m_pendingAction));

    // Queue (and, when possible, synchronously finish) the cancellation on the
    // context that owns the composition before the thread manager is released.
    // If the host rejects a synchronous edit session, the async edit session
    // keeps its own target-context reference and can still end the composition.
    if (m_bComposing) {
        cancelComposition(true);
    }

    // Windows 在 profile 失活后自动隐藏 GUID_LBI_INPUTMODE 项。
    removeLangBarItem();

    // ── 1. 注销 KeyEventSink ──
    ITfKeystrokeMgr* pKeystrokeMgr = nullptr;
    if (m_pThreadMgr && SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfKeystrokeMgr, (void**)&pKeystrokeMgr))) {
        pKeystrokeMgr->UnadviseKeyEventSink(m_clientId);
        pKeystrokeMgr->Release();
    }

    // ── 1b. 注销 ThreadMgr/ThreadFocus sinks ──
    if (m_pThreadMgr && (m_dwThreadMgrEventCookie || m_dwThreadFocusCookie)) {
        ITfSource* pThreadMgrSource = nullptr;
        if (SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfSource, (void**)&pThreadMgrSource)) && pThreadMgrSource) {
            if (m_dwThreadMgrEventCookie) {
                pThreadMgrSource->UnadviseSink(m_dwThreadMgrEventCookie);
            }
            if (m_dwThreadFocusCookie) {
                pThreadMgrSource->UnadviseSink(m_dwThreadFocusCookie);
            }
            pThreadMgrSource->Release();
        }
        m_dwThreadMgrEventCookie = 0;
        m_dwThreadFocusCookie = 0;
    }

    // ── 2. 注销 CompartmentEventSinks ──
    ITfCompartmentMgr* pCompMgr = nullptr;
    if (m_pThreadMgr && SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfCompartmentMgr, (void**)&pCompMgr))) {
        ITfCompartment* pComp = nullptr;
        // 键盘开关
        if (m_dwCompartmentKeyboardCookie &&
            SUCCEEDED(pCompMgr->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &pComp))) {
            ITfSource* pCompSource = nullptr;
            if (SUCCEEDED(pComp->QueryInterface(IID_ITfSource, (void**)&pCompSource))) {
                pCompSource->UnadviseSink(m_dwCompartmentKeyboardCookie);
                pCompSource->Release();
            }
            pComp->Release();
        }
        // 输入模式转换
        if (m_dwCompartmentConversionCookie &&
            SUCCEEDED(pCompMgr->GetCompartment(GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION, &pComp))) {
            ITfSource* pCompSource = nullptr;
            if (SUCCEEDED(pComp->QueryInterface(IID_ITfSource, (void**)&pCompSource))) {
                pCompSource->UnadviseSink(m_dwCompartmentConversionCookie);
                pCompSource->Release();
            }
            pComp->Release();
        }
        pCompMgr->Release();
    }
    m_dwCompartmentKeyboardCookie = 0;
    m_dwCompartmentConversionCookie = 0;
    m_shiftToggle = ShiftToggleState{};
    m_ctrlToggle = ShiftToggleState{};

    // ── 3. 注销 DisplayAttributeProvider ──
    if (m_pThreadMgr && m_dwDisplayAttrCookie) {
        ITfSourceSingle* pSourceSingle = nullptr;
        if (SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfSourceSingle, (void**)&pSourceSingle))) {
            pSourceSingle->UnadviseSingleSink(m_clientId, IID_ITfDisplayAttributeProvider);
            pSourceSingle->Release();
        }
        m_dwDisplayAttrCookie = 0;
    }


    // 销毁候选窗口
    m_candidateWin.m_onCandidateClick = nullptr;
    m_candidateWin.m_onThemeChanged = nullptr;
    m_candidateWin.m_onSettingsChanged = nullptr;
    hideCandidateWindow();
    m_candidateWin.destroy();
    m_candidateWin.m_pEngine = nullptr;
    releaseCompositionContext();
    releaseFocusDocumentManager();
    if (m_pCandidateUI) {
        m_pCandidateUI->SetShowCallback(nullptr);
        m_pCandidateUI->Shutdown();
        m_pCandidateUI->Release();
        m_pCandidateUI = nullptr;
    }
    if (m_pUIElementMgr) {
        m_pUIElementMgr->Release();
        m_pUIElementMgr = nullptr;
    }
    if (g_pSharedEngine == &m_engine) g_pSharedEngine = nullptr;
    OutputDebugStringA("[PinyinIME] Deactivate complete\n");

    // 保存用户词典
    m_engine.saveUserDict();

    // 关闭后台词库加载线程
    m_engine.shutdown();

    // 关闭 GDI+
    if (m_gdiplusToken) {
        Gdiplus::GdiplusShutdown(m_gdiplusToken);
        m_gdiplusToken = 0;
    }

    // ITfTextInputProcessor::Deactivate must release every reference to the
    // thread manager before returning. A pending ACT_COMMIT/ACT_CANCEL edit
    // session holds its own service and target-context references and may
    // still finish Ending the composition after this point; START/UPDATE
    // sessions observe m_pThreadMgr == nullptr and become no-ops.
    if (m_pThreadMgr) {
        m_pThreadMgr->Release();
        m_pThreadMgr = nullptr;
    }

    PINYIN_TSF_TRACE("Deactivate complete");
    return S_OK;
}

// ==================== ITfKeyEventSink (从 keyboardProc 移植) ====================
void CPinyinTextService::handleShiftKeyDown(DWORD vk, LPARAM /*lParam*/) {
    if (!m_shiftToggle.shiftDown) {
        m_shiftToggle.shiftDown = true;
        m_shiftToggle.modifierUsed =
            (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_MENU) & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;
        m_shiftToggle.shiftDownTick = GetTickCount();
        m_shiftToggle.firstModifiedKey = 0;
        m_shiftToggle.shiftKey = vk;
    } else if (m_shiftToggle.shiftKey == 0) {
        m_shiftToggle.shiftKey = vk;
    } else if (m_shiftToggle.shiftKey != vk &&
               m_shiftToggle.shiftKey != VK_SHIFT && vk != VK_SHIFT) {
        // 双 Shift 组成组合键，不允许 Shift Up 时误切换模式。
        m_shiftToggle.modifierUsed = true;
    }
}

void CPinyinTextService::handleShiftKeyUp() {
    if (!m_shiftToggle.shiftDown) return;

    const bool shouldToggle = !m_shiftToggle.modifierUsed;
    m_shiftToggle = ShiftToggleState{};
    if (!shouldToggle || !m_settings.chineseEnglishShiftHotkey) return;

    toggleChineseEnglishMode();
}

void CPinyinTextService::handleCtrlKeyDown(DWORD vk, LPARAM /*lParam*/) {
    if (!m_ctrlToggle.shiftDown) {
        m_ctrlToggle.shiftDown = true;
        m_ctrlToggle.modifierUsed =
            (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_MENU) & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;
        m_ctrlToggle.shiftDownTick = GetTickCount();
        m_ctrlToggle.firstModifiedKey = 0;
        m_ctrlToggle.shiftKey = vk;
    } else if (m_ctrlToggle.shiftKey == 0) {
        m_ctrlToggle.shiftKey = vk;
    } else if (m_ctrlToggle.shiftKey != vk &&
               m_ctrlToggle.shiftKey != VK_CONTROL && vk != VK_CONTROL) {
        m_ctrlToggle.modifierUsed = true;
    }
}

void CPinyinTextService::handleCtrlKeyUp() {
    if (!m_ctrlToggle.shiftDown) return;

    const bool shouldToggle = !m_ctrlToggle.modifierUsed;
    m_ctrlToggle = ShiftToggleState{};
    if (!shouldToggle || !m_settings.chineseEnglishCtrlHotkey) return;

    toggleChineseEnglishMode();
}

void CPinyinTextService::toggleChineseEnglishMode() {

    // Caps Lock 优先级高于 Shift 中英文切换；此时 Input Indicator 显示 A。
    if ((GetKeyState(VK_CAPITAL) & 1) != 0) {
        updateLangBarIcon();
        return;
    }

    const bool chineseMode = isChineseMode();
    if (commitRawInputBuffer()) {
        setChineseMode(!chineseMode);
    }
    updateLangBarIcon();
}

void CPinyinTextService::toggleTraditionalConversion() {
    if (!m_settings.enableTraditionalHotkey) return;

    if (m_settings.conversion == ChineseConversion::None) {
        m_settings.conversion = m_settings.conversionHotkeyTarget;
    } else {
        m_settings.conversionHotkeyTarget = m_settings.conversion;
        m_settings.conversion = ChineseConversion::None;
    }
    persistSettings();
    if (m_engine.hasInput()) {
        showCandidateWindow();
    }
}

void CPinyinTextService::persistSettings() {
    pinyin_paths::EnsurePinyinDataDirectoriesW();
    const std::string path = pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinSettingsPathW());
    if (!m_settings.saveToFile(path)) {
        OutputDebugStringA("[PinyinIME] Failed to persist shortcut setting\n");
        return;
    }
    const UINT message = RegisterWindowMessageW(PinyinIME_MSG_SETTINGS_CHANGED);
    if (message) PostMessageW(HWND_BROADCAST, message, 0, 0);
}

STDMETHODIMP CPinyinTextService::OnTestKeyDown(ITfContext* pContext, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    *pfEaten = FALSE;
    if (g_langBarThemedMenuActive.load(std::memory_order_relaxed)) return S_OK;

    DWORD vk = (DWORD)wParam;
    PINYIN_TSF_TRACE("OnTestKeyDown vk=0x%lX ctx=%p input=%zu",
                     static_cast<unsigned long>(vk), pContext, m_engine.rawInput().size());
    const bool isShiftKey = vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT;
    if (isShiftKey) {
        handleShiftKeyDown(vk, lParam);
        return S_OK;
    }
    const bool isCtrlKey = vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL;
    if (isCtrlKey) {
        handleCtrlKeyDown(vk, lParam);
        return S_OK;
    }
    const bool asyncShiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (!m_shiftToggle.shiftDown && asyncShiftDown) {
        m_shiftToggle.shiftDown = true;
        m_shiftToggle.modifierUsed = false;
        m_shiftToggle.shiftDownTick = GetTickCount();
        m_shiftToggle.firstModifiedKey = 0;
        m_shiftToggle.shiftKey = 0;
    }
    const bool shiftDown = asyncShiftDown || m_shiftToggle.shiftDown;

    const bool asyncCtrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    if (!m_ctrlToggle.shiftDown && asyncCtrlDown) {
        m_ctrlToggle.shiftDown = true;
        m_ctrlToggle.modifierUsed = false;
        m_ctrlToggle.shiftDownTick = GetTickCount();
        m_ctrlToggle.firstModifiedKey = 0;
        m_ctrlToggle.shiftKey = 0;
    }
    const bool ctrlDown = asyncCtrlDown || m_ctrlToggle.shiftDown;
    bool altDown  = (GetAsyncKeyState(VK_MENU)    & 0x8000) != 0;
    bool winDown  = (GetAsyncKeyState(VK_LWIN)    & 0x8000) != 0
                 || (GetAsyncKeyState(VK_RWIN)    & 0x8000) != 0;

    const bool chineseMode = isChineseMode();
    const bool capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    const bool useChinesePunctuation = ShouldUseChinesePunctuation(
        chineseMode, capsLock, m_settings.chinesePunctuation);

    if (ctrlDown) m_ctrlToggle.modifierUsed = true;
    const bool ctrlSpaceToggle = ctrlDown && !shiftDown && !altDown && !winDown &&
        vk == VK_SPACE;
    const bool traditionalToggle = ctrlDown && shiftDown && !altDown && !winDown &&
        m_settings.enableTraditionalHotkey && vk == m_settings.traditionalHotkeyLetter;
    const bool fullWidthToggle = shiftDown && !ctrlDown && !altDown && !winDown &&
        m_settings.enableFullWidthHotkey && vk == VK_SPACE;
    if (ctrlSpaceToggle || traditionalToggle || fullWidthToggle) {
        m_shiftToggle.modifierUsed = true;
        m_ctrlToggle.modifierUsed = true;
        *pfEaten = TRUE;
        return S_OK;
    }

    wchar_t translatedFullWidth = 0;
    if (!chineseMode && m_fullShapeModeCache && !ctrlDown && !altDown && !winDown &&
        isPrintableKeyboardKey(vk) && !(shiftDown && vk == VK_SPACE) &&
        translateFullWidthCharacter(vk, &translatedFullWidth)) {
        if (shiftDown) m_shiftToggle.modifierUsed = true;
        *pfEaten = TRUE;
        return S_OK;
    }

    if (shiftDown && !ctrlDown && !altDown && !winDown &&
        m_settings.enableTabPage && vk == VK_TAB && !m_engine.m_candidates.empty()) {
        m_shiftToggle.modifierUsed = true;
        *pfEaten = TRUE;
        return S_OK;
    }

    const bool vModeInputActive =
        chineseMode && !capsLock && m_engine.isVModeInputActive();
    if (vModeInputActive && shiftDown && !ctrlDown && !altDown && !winDown &&
        vk >= 'A' && vk <= 'Z') {
        m_shiftToggle.modifierUsed = true;
        *pfEaten = TRUE;
        return S_OK;
    }
    if (canStartDoublePinyinVMode(
            vk, shiftDown, ctrlDown, altDown, winDown, chineseMode, capsLock)) {
        m_shiftToggle.modifierUsed = true;
        *pfEaten = TRUE;
        return S_OK;
    }
    if (vModeInputActive && !shiftDown && !ctrlDown && !altDown && !winDown &&
        vk >= '0' && vk <= '9' &&
        (vk == '0' || m_engine.m_candidates.empty() ||
         m_engine.isVModeTriggerOnly())) {
        *pfEaten = TRUE;
        return S_OK;
    }

    const bool vModeOwnsFailOpenKey =
        m_engine.isVModeInputActive() ||
        canStartDoublePinyinVMode(vk, shiftDown, ctrlDown, altDown, winDown,
                                  chineseMode, capsLock) ||
        (m_settings.enableVMode && m_settings.inputMode == InputMode::FullPinyin &&
         !shiftDown && !m_engine.hasInput() && vk == 'V');
    if (chineseMode && !ctrlDown && !altDown && !winDown &&
        !vModeOwnsFailOpenKey &&
        isFailOpenTextKey(vk, shiftDown, capsLock, useChinesePunctuation) &&
        !m_engine.tryConnectDictionary()) {
        return S_OK;
    }

    if (shiftDown) {
        m_shiftToggle.modifierUsed = true;

        // Shift 标点必须在这里吃掉，不能先走“Shift+任意键”的透传分支。
        if (!ctrlDown && !altDown && !winDown &&
            useChinesePunctuation && HasChinesePunctuation(vk, true)) {
            *pfEaten = TRUE;
            return S_OK;
        }

        if (m_shiftToggle.firstModifiedKey == 0) {
            if (commitRawInputBuffer(pContext)) {
                m_shiftToggle.firstModifiedKey = vk;
            } else {
                // 同步提交失败时禁止该键先落屏，避免产生 A + nihao 的错误顺序。
                *pfEaten = TRUE;
            }
        }
        // 非标点的 Shift 组合继续交给系统。
        return S_OK;
    }

    // 中文模式下, 以下按键需要 IME 处理:
    if (chineseMode && !ctrlDown && !altDown && !winDown) {
        // 字母键 A-Z (拼音输入)
        if (vk >= 'A' && vk <= 'Z') {
            if (!capsLock && !shiftDown) {
                *pfEaten = TRUE;
                return S_OK;
            }
        }
        // 数字键 1-9 (候选选择, 仅当有候选时)
        if (vk >= '1' && vk <= '9' && !m_engine.m_candidates.empty()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // 空格 (确认候选)
        if (vk == VK_SPACE && !m_engine.m_candidates.empty()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // 退格 (拼音回退)
        if (vk == VK_BACK && m_engine.hasInput()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // Delete (清除光标右侧字符)
        if (vk == VK_DELETE && m_engine.hasInput()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // Enter (提交拼音)
        if (vk == VK_RETURN && m_engine.hasInput()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // Escape (取消)
        if (vk == VK_ESCAPE && m_engine.hasInput()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // PageUp / PageDown: 始终有效翻页
        if ((vk == VK_PRIOR || vk == VK_NEXT) &&
            m_settings.enablePageUpDown && !m_engine.m_candidates.empty()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // - (上一页) — 受 enableMinusEqualsPage 控制
        if (!capsLock && m_settings.enableMinusEqualsPage && vk == VK_OEM_MINUS && !m_engine.m_candidates.empty()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // = (下一页) — 受 enableMinusEqualsPage 控制
        if (!capsLock && m_settings.enableMinusEqualsPage && vk == VK_OEM_PLUS && !m_engine.m_candidates.empty()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // , (上一页) — 受 enableCommaPeriodPage 控制
        if (!capsLock && m_settings.enableCommaPeriodPage && vk == VK_OEM_COMMA && !m_engine.m_candidates.empty()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // . (下一页) — 受 enableCommaPeriodPage 控制
        if (!capsLock && m_settings.enableCommaPeriodPage && vk == VK_OEM_PERIOD && !m_engine.m_candidates.empty()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // Tab (翻页) — 受 enableTabPage 控制
        if (m_settings.enableTabPage && vk == VK_TAB && !m_engine.m_candidates.empty()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // [ (上一页) — 受 enableBracketPage 控制
        if (!capsLock && m_settings.enableBracketPage && vk == VK_OEM_4 && !m_engine.m_candidates.empty()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // ] (下一页) — 受 enableBracketPage 控制
        if (!capsLock && m_settings.enableBracketPage && vk == VK_OEM_6 && !m_engine.m_candidates.empty()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // Left/Right: composition cursor or candidate navigation.
        if ((vk == VK_LEFT || vk == VK_RIGHT) &&
            (m_engine.hasInput() || !m_engine.m_candidates.empty())) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // 撇号 (分词符, 优先于中文标点: 缓冲非空时用于分词, 否则转全角)
        if (!capsLock && vk == VK_OEM_7 && m_engine.hasInput()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // 微软/搜狗/紫光双拼: 分号可作为 ing 韵母继续输入
        if (vk == VK_OEM_1 && shouldHandleDoublePinyinSemicolon()) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // ── 中文标点符号: 吃掉所有标点键 ──
        if (useChinesePunctuation) {
            // OEM 标点键 (VK_OEM_1~7, COMMA, PERIOD, MINUS, PLUS)
            if (isChinesePunctVK(vk)) {
                *pfEaten = TRUE;
                return S_OK;
            }
            // Shift+数字键 → 全角标点 )!@#$%^&*(
            if (shiftDown && vk >= '0' && vk <= '9') {
                *pfEaten = TRUE;
                return S_OK;
            }
        }
    }

    return S_OK;
}
STDMETHODIMP CPinyinTextService::OnTestKeyUp(ITfContext*, WPARAM wParam, LPARAM, BOOL* pfEaten) {
    *pfEaten = FALSE;
    if (g_langBarThemedMenuActive.load(std::memory_order_relaxed)) return S_OK;
    const DWORD vk = (DWORD)wParam;
    if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT) {
        handleShiftKeyUp();
    } else if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL) {
        handleCtrlKeyUp();
    }
    return S_OK;
}
STDMETHODIMP CPinyinTextService::OnKeyUp(ITfContext*, WPARAM wParam, LPARAM, BOOL* pfEaten) {
    *pfEaten = FALSE;
    if (g_langBarThemedMenuActive.load(std::memory_order_relaxed)) return S_OK;
    const DWORD vk = (DWORD)wParam;
    if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT) {
        handleShiftKeyUp();
    } else if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL) {
        handleCtrlKeyUp();
    } else if (vk == VK_CAPITAL) {
        updateLangBarIcon();
    }
    return S_OK;
}

STDMETHODIMP CPinyinTextService::OnKeyDown(ITfContext* pContext, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    DWORD vk = (DWORD)wParam;
    *pfEaten = FALSE;
    if (g_langBarThemedMenuActive.load(std::memory_order_relaxed)) return S_OK;
    PINYIN_TSF_TRACE("OnKeyDown vk=0x%lX ctx=%p composing=%d input=%zu candidates=%zu",
                     static_cast<unsigned long>(vk), pContext, m_bComposing ? 1 : 0,
                     m_engine.rawInput().size(), m_engine.m_candidates.size());

    const bool isShiftKey = vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT;
    if (isShiftKey) {
        handleShiftKeyDown(vk, lParam);
        return S_OK;
    }
    const bool isCtrlKey = vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL;
    if (isCtrlKey) {
        handleCtrlKeyDown(vk, lParam);
        return S_OK;
    }

    const bool asyncShiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (!m_shiftToggle.shiftDown && asyncShiftDown) {
        m_shiftToggle.shiftDown = true;
        m_shiftToggle.modifierUsed = false;
        m_shiftToggle.shiftDownTick = GetTickCount();
        m_shiftToggle.firstModifiedKey = 0;
        m_shiftToggle.shiftKey = 0;
    }
    const bool shiftDown = asyncShiftDown || m_shiftToggle.shiftDown;

    // 读取修饰键状态
    const bool asyncCtrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    if (!m_ctrlToggle.shiftDown && asyncCtrlDown) {
        m_ctrlToggle.shiftDown = true;
        m_ctrlToggle.modifierUsed = false;
        m_ctrlToggle.shiftDownTick = GetTickCount();
        m_ctrlToggle.firstModifiedKey = 0;
        m_ctrlToggle.shiftKey = 0;
    }
    const bool ctrlDown = asyncCtrlDown || m_ctrlToggle.shiftDown;
    bool altDown  = (GetAsyncKeyState(VK_MENU)    & 0x8000) != 0;
    bool winDown  = (GetAsyncKeyState(VK_LWIN)    & 0x8000) != 0
                 || (GetAsyncKeyState(VK_RWIN)    & 0x8000) != 0;

    const bool chineseMode = isChineseMode();
    const bool capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    PINYIN_TSF_TRACE("OnKeyDown state chinese=%d caps=%d shift=%d ctrl=%d alt=%d",
                     chineseMode ? 1 : 0, capsLock ? 1 : 0, shiftDown ? 1 : 0,
                     ctrlDown ? 1 : 0, altDown ? 1 : 0);
    const bool useChinesePunctuation = ShouldUseChinesePunctuation(
        chineseMode, capsLock, m_settings.chinesePunctuation);

    if (ctrlDown) m_ctrlToggle.modifierUsed = true;
    const bool repeatedKey = (lParam & (1u << 30)) != 0;
    const bool ctrlSpaceToggle = ctrlDown && !shiftDown && !altDown && !winDown &&
        vk == VK_SPACE;
    const bool traditionalToggle = ctrlDown && shiftDown && !altDown && !winDown &&
        m_settings.enableTraditionalHotkey && vk == m_settings.traditionalHotkeyLetter;
    const bool fullWidthShortcut = shiftDown && !ctrlDown && !altDown && !winDown &&
        m_settings.enableFullWidthHotkey && vk == VK_SPACE;
    if (ctrlSpaceToggle || traditionalToggle || fullWidthShortcut) {
        m_shiftToggle.modifierUsed = true;
        m_ctrlToggle.modifierUsed = true;
        if (!repeatedKey) {
            if (ctrlSpaceToggle) {
                toggleChineseEnglishMode();
            } else if (traditionalToggle) {
                toggleTraditionalConversion();
            } else {
                setFullShapeMode(!m_fullShapeModeCache);
            }
        }
        *pfEaten = TRUE;
        return S_OK;
    }

    if (!chineseMode && m_fullShapeModeCache && !ctrlDown && !altDown && !winDown &&
        isPrintableKeyboardKey(vk) && !(shiftDown && vk == VK_SPACE)) {
        wchar_t fullWidth = 0;
        if (shiftDown) m_shiftToggle.modifierUsed = true;
        if (translateFullWidthCharacter(vk, &fullWidth)) {
            commitComposition(std::wstring(1, fullWidth), false, pContext);
            *pfEaten = TRUE;
        }
        return S_OK;
    }

    if (shiftDown && !ctrlDown && !altDown && !winDown &&
        m_settings.enableTabPage && vk == VK_TAB && !m_engine.m_candidates.empty()) {
        m_shiftToggle.modifierUsed = true;
        m_engine.prevPage();
        m_candidateWin.m_selectedIndex = 0;
        showCandidateWindow();
        *pfEaten = TRUE;
        return S_OK;
    }

    const bool vModeOwnsFailOpenKey =
        m_engine.isVModeInputActive() ||
        canStartDoublePinyinVMode(vk, shiftDown, ctrlDown, altDown, winDown,
                                  chineseMode, capsLock) ||
        (m_settings.enableVMode && m_settings.inputMode == InputMode::FullPinyin &&
         !shiftDown && !m_engine.hasInput() && vk == 'V');
    if (chineseMode && !ctrlDown && !altDown && !winDown &&
        !vModeOwnsFailOpenKey &&
        isFailOpenTextKey(vk, shiftDown, capsLock, useChinesePunctuation) &&
        !m_engine.tryConnectDictionary()) {
        // The dictionary service is unavailable. Finish any existing raw
        // composition so it is not stranded, then let the host receive the
        // current key exactly like an English keyboard.
        if (m_engine.hasInput() && !commitRawInputBuffer(pContext)) {
            cancelComposition();
            m_engine.clear();
        }
        m_candidateNavigationActive = false;
        hideCandidateWindow();
        *pfEaten = FALSE;
        return S_OK;
    }

    // Shift 标点优先于“提交原始输入后透传”的通用 Shift 分支。
    // OnTestKeyDown 已吃掉该键，因此这里只提交一次中文标点。
    if (shiftDown && !ctrlDown && !altDown && !winDown &&
        useChinesePunctuation && HasChinesePunctuation(vk, true)) {
        m_shiftToggle.modifierUsed = true;
        commitChinesePunctuation(vk, true, pContext);
        *pfEaten = TRUE;
        return S_OK;
    }

    const bool vModeInputActive =
        chineseMode && !capsLock && m_engine.isVModeInputActive();
    if (vModeInputActive && shiftDown && !ctrlDown && !altDown && !winDown &&
        vk >= 'A' && vk <= 'Z') {
        m_shiftToggle.modifierUsed = true;
        appendInputCharacter(static_cast<char>(vk), true, pContext);
        *pfEaten = TRUE;
        return S_OK;
    }
    if (canStartDoublePinyinVMode(
            vk, shiftDown, ctrlDown, altDown, winDown, chineseMode, capsLock)) {
        m_shiftToggle.modifierUsed = true;
        appendInputCharacter('V', true, pContext);
        *pfEaten = TRUE;
        return S_OK;
    }

    // Shift+其他非 Shift 键：先提交原始输入，再把该键完整交给系统。
    if (shiftDown) {
        m_shiftToggle.modifierUsed = true;
        if (m_shiftToggle.firstModifiedKey == 0) {
            if (commitRawInputBuffer(pContext)) {
                m_shiftToggle.firstModifiedKey = vk;
            } else {
                *pfEaten = TRUE;
                return S_OK;
            }
        }
        return S_OK;
    }

    // 透传含 Ctrl/Win/Alt 的组合键
    if (ctrlDown || winDown || altDown) {
        return S_OK;
    }

    if (!chineseMode) {
        return S_OK;  // 英文模式: 全部放行
    }
    // ── Enter: 剥离 ' 后提交拼音 ──
    if (vk == VK_RETURN && m_engine.hasInput()) {
        std::string rawText = m_engine.rawInput();
        rawText.erase(std::remove(rawText.begin(), rawText.end(), '\''), rawText.end());
        m_engine.clear();
        m_candidateNavigationActive = false;
        hideCandidateWindow();
        commitComposition(utf8ToWide(rawText), false, pContext);
        *pfEaten = TRUE;
        return S_OK;
    }

    // ── Escape: 取消组合 ──
    if (vk == VK_ESCAPE) {
        if (m_engine.hasInput()) {
            cancelComposition();
            m_engine.clear();
            m_candidateNavigationActive = false;
            hideCandidateWindow();
            *pfEaten = TRUE;
        }
        return S_OK;
    }

    // ── Backspace ──
    if (vk == VK_BACK) {
        if (m_engine.hasInput()) {
            m_candidateNavigationActive = false;
            m_engine.backspace();
            if (!m_engine.hasInput()) {
                // 缓冲区删空: 结束组合, 隐藏候选窗
                cancelComposition();
                hideCandidateWindow();
            } else {
                // 组合文本与候选窗在 edit session 完成坐标更新后统一显示，
                // 避免先按旧坐标画一帧再跳到新坐标。
                requestCompositionUpdate(pContext);
            }
            *pfEaten = TRUE;
        } else {
            // 缓冲区为空: 放行退格键到应用程序, 让应用自己处理删除
            *pfEaten = FALSE;
        }
        return S_OK;
    }

    // ── Delete ──
    if (vk == VK_DELETE) {
        if (m_engine.hasInput()) {
            m_candidateNavigationActive = false;
            m_engine.deleteForward();
            if (!m_engine.hasInput()) {
                cancelComposition();
                hideCandidateWindow();
            } else {
                requestCompositionUpdate(pContext);
            }
            *pfEaten = TRUE;
        }
        return S_OK;
    }

    // V 模式中的数字属于 key；0 始终追加，1-9 仅在已有候选时用于选词。
    // 仅输入触发键 v/V 时仍优先保留数字 key，便于继续输入 v0-v10。
    if (m_engine.isVModeInputActive() && vk >= '0' && vk <= '9' &&
        (vk == '0' || m_engine.m_candidates.empty() ||
         m_engine.isVModeTriggerOnly())) {
        appendInputCharacter(static_cast<char>(vk), true, pContext);
        *pfEaten = TRUE;
        return S_OK;
    }

    // ── 数字键 1-9: 选择候选 ──
    if (vk >= '1' && vk <= '9' && !m_engine.m_candidates.empty()) {
        int idx = (int)(vk - '1');
        handleKeyCommit(idx);
        *pfEaten = TRUE;
        return S_OK;
    }

    // ── 空格: 确认当前选中的候选 ──
    if (vk == VK_SPACE && !m_engine.m_candidates.empty()) {
        int selIdx = m_candidateWin.m_selectedIndex;
        // 确保选中索引在有效范围内
        int pageCount = (int)m_engine.getPageCandidates().size();
        if (selIdx < 0 || selIdx >= pageCount) selIdx = 0;
        handleKeyCommit(selIdx);
        *pfEaten = TRUE;
        return S_OK;
    }

    // 空格无候选且 buffer 空: 放行
    if (vk == VK_SPACE && !m_engine.hasInput()) {
        return S_OK;
    }

    // ── 撇号: 分词符 ──
    if (vk == VK_OEM_7 && m_engine.hasInput()) {
        m_candidateNavigationActive = false;
        m_engine.insertBoundary();
        requestCompositionUpdate(pContext);
        *pfEaten = TRUE;
        return S_OK;
    }

    // ── Left/Right: 组合串内部光标，末尾 Right 进入候选导航 ──
    if (vk == VK_LEFT || vk == VK_RIGHT) {
        if (m_candidateNavigationActive && !m_engine.m_candidates.empty()) {
            int pageCount = (int)m_engine.getPageCandidates().size();
            if (pageCount > 0) {
                if (vk == VK_LEFT) {
                    if (m_candidateWin.m_selectedIndex <= 0) {
                        m_candidateNavigationActive = false;
                        if (m_engine.moveLeft()) {
                            requestCompositionUpdate(pContext);
                        }
                        *pfEaten = TRUE;
                        return S_OK;
                    }
                    m_candidateWin.m_selectedIndex--;
                } else {
                    m_candidateWin.m_selectedIndex++;
                    if (m_candidateWin.m_selectedIndex >= pageCount)
                        m_candidateWin.m_selectedIndex = 0;
                }
                m_candidateWin.refresh();
                refreshCandidateUIElement(TF_CLUIE_SELECTION | TF_CLUIE_CURRENTPAGE);
            }
            *pfEaten = TRUE;
            return S_OK;
        }

        if (m_engine.hasInput()) {
            bool moved = false;
            if (vk == VK_LEFT) {
                moved = m_engine.moveLeft();
            } else if (m_engine.rawCursor() < m_engine.rawInput().size()) {
                moved = m_engine.moveRight();
            } else {
                if (!m_engine.m_candidates.empty()) {
                    m_candidateNavigationActive = true;
                    m_candidateWin.m_selectedIndex = 0;
                    m_candidateWin.refresh();
                    refreshCandidateUIElement(TF_CLUIE_SELECTION | TF_CLUIE_CURRENTPAGE);
                }
            }
            if (moved) {
                requestCompositionUpdate(pContext);
            }
            *pfEaten = TRUE;
            return S_OK;
        }
    }

    // ── PageUp / PageDown: 始终有效翻页 ──
    if (vk == VK_PRIOR || vk == VK_NEXT) {
        if (m_settings.enablePageUpDown && !m_engine.m_candidates.empty()) {
            if (vk == VK_PRIOR) m_engine.prevPage();
            else m_engine.nextPage();
            m_candidateWin.m_selectedIndex = 0;
            showCandidateWindow();
            *pfEaten = TRUE;
        }
        return S_OK;
    }

    // ── -: 上一页 (受 enableMinusEqualsPage 控制) ──
    if (vk == VK_OEM_MINUS) {
        if (!capsLock && m_settings.enableMinusEqualsPage && !m_engine.m_candidates.empty()) {
            m_engine.prevPage();
            m_candidateWin.m_selectedIndex = 0;
            showCandidateWindow();
            *pfEaten = TRUE;
        }
        if (*pfEaten) return S_OK;  // 被翻页吃掉, 否则 fallthrough
    }

    // ── =: 下一页 (受 enableMinusEqualsPage 控制) ──
    if (vk == VK_OEM_PLUS) {
        if (!capsLock && m_settings.enableMinusEqualsPage && !m_engine.m_candidates.empty()) {
            m_engine.nextPage();
            m_candidateWin.m_selectedIndex = 0;
            showCandidateWindow();
            *pfEaten = TRUE;
        }
        if (*pfEaten) return S_OK;
    }

    // ── ,: 上一页 (受 enableCommaPeriodPage 控制) ──
    if (vk == VK_OEM_COMMA) {
        if (!capsLock && m_settings.enableCommaPeriodPage && !m_engine.m_candidates.empty()) {
            m_engine.prevPage();
            m_candidateWin.m_selectedIndex = 0;
            showCandidateWindow();
            *pfEaten = TRUE;
        }
        if (*pfEaten) return S_OK;
    }

    // ── .: 下一页 (受 enableCommaPeriodPage 控制) ──
    if (vk == VK_OEM_PERIOD) {
        if (!capsLock && m_settings.enableCommaPeriodPage && !m_engine.m_candidates.empty()) {
            m_engine.nextPage();
            m_candidateWin.m_selectedIndex = 0;
            showCandidateWindow();
            *pfEaten = TRUE;
        }
        if (*pfEaten) return S_OK;
    }

    // ── Tab / Shift+Tab: 翻页 (受 enableTabPage 控制) ──
    if (vk == VK_TAB) {
        if (m_settings.enableTabPage && !m_engine.m_candidates.empty()) {
            bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            if (shiftDown) m_engine.prevPage();
            else m_engine.nextPage();
            m_candidateWin.m_selectedIndex = 0;
            showCandidateWindow();
            *pfEaten = TRUE;
        }
        if (*pfEaten) return S_OK;
    }

    // ── [: 上一页 (受 enableBracketPage 控制) ──
    if (vk == VK_OEM_4) {
        if (!capsLock && m_settings.enableBracketPage && !m_engine.m_candidates.empty()) {
            m_engine.prevPage();
            m_candidateWin.m_selectedIndex = 0;
            showCandidateWindow();
            *pfEaten = TRUE;
        }
        if (*pfEaten) return S_OK;
    }

    // ── ]: 下一页 (受 enableBracketPage 控制) ──
    if (vk == VK_OEM_6) {
        if (!capsLock && m_settings.enableBracketPage && !m_engine.m_candidates.empty()) {
            m_engine.nextPage();
            m_candidateWin.m_selectedIndex = 0;
            showCandidateWindow();
            *pfEaten = TRUE;
        }
        if (*pfEaten) return S_OK;
    }

    // ── 双拼分号韵母: 在标点/候选提交之前优先作为输入 ──
    if (vk == VK_OEM_1 && shouldHandleDoublePinyinSemicolon()) {
        m_candidateNavigationActive = false;
        m_engine.addChar(';');
        requestCompositionUpdate(pContext, true);

        *pfEaten = TRUE;
        return S_OK;
    }

    // ── 中文标点符号: 仅中文字符模式且非 Caps Lock/A 模式生效 ──
    // If the candidate window is open, commit the selected candidate first,
    // then append the punctuation (e.g. "nihao" + ";" → "你好；").
    if (useChinesePunctuation) {
        bool shiftDown2 = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0 ||
                          m_shiftToggle.shiftDown;
        if (commitChinesePunctuation(vk, shiftDown2, pContext)) {
            *pfEaten = TRUE;
            return S_OK;
        }
    }

    // ── 字母键 A-Z: 加入拼音缓冲 ──
    if (vk >= 'A' && vk <= 'Z') {
        bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;

        if (capsLock) return S_OK;  // Caps Lock: 放行英文
        if (shiftDown) return S_OK;  // Shift+字母是组合键，交给应用输出大写字母

        char c = (char)(vk + 32);
        m_candidateNavigationActive = false;
        m_engine.addChar(c);
        requestCompositionUpdate(pContext, true);

        *pfEaten = TRUE;   // 吃掉字母键, 仅通过 TSF composition 显示内联拼音
        return S_OK;
    }

    // ── 其他键: 自动提交当前选中的候选 ──
    if (m_engine.hasInput() && !m_engine.m_candidates.empty()) {
        int selIdx = m_candidateWin.m_selectedIndex;
        int pageCount = (int)m_engine.getPageCandidates().size();
        if (selIdx < 0 || selIdx >= pageCount) selIdx = 0;
        handleKeyCommit(selIdx);
        return S_OK;
    }

    // ── 其他键: 无候选则取消 ──
    if (m_engine.hasInput()) {
        cancelComposition();
        m_engine.clear();
        m_candidateNavigationActive = false;
        hideCandidateWindow();
        return S_OK;
    }

    return S_OK;
}

void CPinyinTextService::setCompositionContext(ITfContext* pContext) {
    if (m_pCompositionContext == pContext) return;
    releaseCompositionContext();
    if (pContext) {
        pContext->AddRef();
        m_pCompositionContext = pContext;
    }
}

void CPinyinTextService::releaseCompositionContext() {
    if (m_pCompositionContext) {
        m_pCompositionContext->Release();
        m_pCompositionContext = nullptr;
    }
}

void CPinyinTextService::setFocusDocumentManager(ITfDocumentMgr* pDocumentMgr) {
    if (pDocumentMgr) pDocumentMgr->AddRef();
    if (m_focusDocumentMgr) m_focusDocumentMgr->Release();
    m_focusDocumentMgr = pDocumentMgr;
}

void CPinyinTextService::releaseFocusDocumentManager() {
    if (m_focusDocumentMgr) {
        m_focusDocumentMgr->Release();
        m_focusDocumentMgr = nullptr;
    }
}

ITfContext* CPinyinTextService::resolveEditContext(ITfContext* preferredContext) const {
    ITfContext* context = nullptr;
    if (preferredContext) {
        preferredContext->AddRef();
        return preferredContext;
    }

    if (m_pThreadMgr) {
        ITfDocumentMgr* focusDoc = nullptr;
        if (SUCCEEDED(m_pThreadMgr->GetFocus(&focusDoc)) && focusDoc) {
            if (FAILED(focusDoc->GetTop(&context))) context = nullptr;
            focusDoc->Release();
            if (context) return context;
        }
    }

    if (m_focusDocumentMgr) {
        if (SUCCEEDED(m_focusDocumentMgr->GetTop(&context)) && context) {
            return context;
        }
    }

    if (m_pCompositionContext) {
        m_pCompositionContext->AddRef();
        return m_pCompositionContext;
    }
    return nullptr;
}

void CPinyinTextService::clearTransientInputState(bool requestCancel) {
    m_shiftToggle = ShiftToggleState{};
    m_ctrlToggle = ShiftToggleState{};
    m_candidateNavigationActive = false;
    m_pendingStripQuote = false;
    m_pendingPartialCommit = CommitPlan{};
    if (m_engine.hasInput()) {
        m_engine.clear();
    }

    bool queuedCancel = false;
    if (requestCancel && m_bComposing && m_pThreadMgr) {
        if (m_pendingAction == ACT_CANCEL || m_pendingAction == ACT_COMMIT) {
            // A cancellation/commit edit session is already in flight. Keep
            // its composition alive until that session completes.
            queuedCancel = true;
        } else {
            // Queue the normal edit-session cancellation. Its action cookie
            // also invalidates any older queued START/UPDATE session.
            cancelComposition();
            queuedCancel = true;
        }
    }
    if (!queuedCancel) {
        m_pendingAction = ACT_NONE;
        m_pendingCommit.clear();
        if (m_pComposition) {
            m_pComposition->Release();
            m_pComposition = nullptr;
        }
        m_bComposing = false;
        releaseCompositionContext();
    }

    m_candidateWin.clearCaretAnchors();
    hideCandidateWindow();
}

void CPinyinTextService::handleServiceFocusLost() {
    clearTransientInputState(true);
}

void CPinyinTextService::handleServiceFocusGained() {
    // A previous focus-loss cancellation may have been queued against a
    // context that is no longer focused. First try a synchronous cancellation
    // on the owning context; if the host refuses it, drop the local stale
    // composition so it can never block the first key in the new window.
    if (m_bComposing && m_pendingAction == ACT_CANCEL) {
        if (m_pThreadMgr && m_pCompositionContext) {
            cancelComposition(true);
        }
        if (m_bComposing && m_pendingAction == ACT_CANCEL) {
            PINYIN_TSF_TRACE("FocusGained: dropping stale pending composition");
            if (m_pComposition) {
                m_pComposition->Release();
                m_pComposition = nullptr;
            }
            m_bComposing = false;
            m_pendingAction = ACT_NONE;
            m_pendingCommit.clear();
            m_pendingPartialCommit = CommitPlan{};
            releaseCompositionContext();
            m_candidateWin.clearCaretAnchors();
            hideCandidateWindow();
        }
    }
    // 焦点恢复时从 TSF 重新同步，避免使用陈旧的本地缓存。
    loadSettings();
    syncChineseModeFromCompartment(true);
    updateLangBarIcon();
}

// ITfKeyEventSink::OnSetFocus — 焦点丢失时清理候选窗口
STDMETHODIMP CPinyinTextService::OnSetFocus(BOOL fForeground) {
    PINYIN_TSF_TRACE("KeySink::OnSetFocus fForeground=%d composing=%d",
                     fForeground ? 1 : 0, m_bComposing ? 1 : 0);
    if (fForeground) {
        handleServiceFocusGained();
    } else {
        handleServiceFocusLost();
    }
    return S_OK;
}

// ITfThreadMgrEventSink — document focus / context stack notifications.
STDMETHODIMP CPinyinTextService::OnInitDocumentMgr(ITfDocumentMgr*) {
    return S_OK;
}

STDMETHODIMP CPinyinTextService::OnUninitDocumentMgr(ITfDocumentMgr* pdim) {
    PINYIN_TSF_TRACE("OnUninitDocumentMgr pdim=%p cached=%p composing=%d",
                     pdim, m_focusDocumentMgr, m_bComposing ? 1 : 0);
    if (pdim && pdim == m_focusDocumentMgr) {
        // The document is going away; do not queue an edit session against it.
        // Release local composition state first, then drop the cached focus.
        clearTransientInputState(false);
        releaseFocusDocumentManager();
    }
    return S_OK;
}

STDMETHODIMP CPinyinTextService::OnSetFocus(
        ITfDocumentMgr* pdimFocus, ITfDocumentMgr* pdimPrevFocus) {
    PINYIN_TSF_TRACE("OnSetFocus focus=%p prev=%p composing=%d",
                     pdimFocus, pdimPrevFocus, m_bComposing ? 1 : 0);
    if (pdimFocus != pdimPrevFocus) {
        // The old document may still be alive and own a composition. Queue a
        // cancellation against m_pCompositionContext before changing our
        // cached focus, so a focus transition cannot leave a dangling
        // composition that later "infects" another application/context.
        if (m_bComposing) handleServiceFocusLost();
        setFocusDocumentManager(pdimFocus);
        if (pdimFocus) handleServiceFocusGained();
    } else {
        setFocusDocumentManager(pdimFocus);
    }
    return S_OK;
}

STDMETHODIMP CPinyinTextService::OnPushContext(ITfContext* pic) {
    PINYIN_TSF_TRACE("OnPushContext ctx=%p compositionCtx=%p composing=%d",
                     pic, m_pCompositionContext, m_bComposing ? 1 : 0);
    if (m_pCompositionContext && pic && pic != m_pCompositionContext) {
        // A popup/menu/other context was pushed above the composition owner.
        // Cancel the old composition through its owning context; never let a
        // stale composition survive into the new context stack.
        handleServiceFocusLost();
    }
    return S_OK;
}

STDMETHODIMP CPinyinTextService::OnPopContext(ITfContext* pic) {
    PINYIN_TSF_TRACE("OnPopContext ctx=%p compositionCtx=%p composing=%d",
                     pic, m_pCompositionContext, m_bComposing ? 1 : 0);
    if (pic && pic == m_pCompositionContext) {
        // The context that owns the composition is leaving the stack. Try to
        // cancel through its owning context first; the edit session carries
        // its own context reference. Always clear local state afterwards so a
        // popped context can never leak into the next focused application.
        if (m_bComposing) {
            cancelComposition(true);
        }
        clearTransientInputState(false);
    }
    return S_OK;
}

// ITfThreadFocusSink — application-window focus notifications. Some hosts
// only deliver this path, not ITfKeyEventSink::OnSetFocus.
STDMETHODIMP CPinyinTextService::OnSetThreadFocus() {
    PINYIN_TSF_TRACE("OnSetThreadFocus composing=%d", m_bComposing ? 1 : 0);
    handleServiceFocusGained();
    return S_OK;
}

STDMETHODIMP CPinyinTextService::OnKillThreadFocus() {
    PINYIN_TSF_TRACE("OnKillThreadFocus composing=%d", m_bComposing ? 1 : 0);
    handleServiceFocusLost();
    return S_OK;
}

// ==================== ITfCompositionSink ====================
STDMETHODIMP CPinyinTextService::OnCompositionTerminated(TfEditCookie, ITfComposition* pComposition) {
    if (m_internalCompositionTransition) {
        return S_OK;
    }
    if (m_pComposition == pComposition) {
        PINYIN_TSF_TRACE("OnCompositionTerminated external pending=%d",
                         static_cast<int>(m_pendingAction));
        m_pComposition->Release();
        m_pComposition = nullptr;
        m_bComposing = false;
        // Invalidate any older queued START/UPDATE/PARTIAL session so it cannot
        // resurrect a composition that the host has already terminated.
        m_pendingAction = ACT_NONE;
        m_pendingCommit.clear();
        m_pendingPartialCommit = CommitPlan{};
        releaseCompositionContext();
        m_candidateWin.clearCaretAnchors();
        m_engine.clear();
        m_candidateNavigationActive = false;
        hideCandidateWindow();
    }
    return S_OK;
}

// ==================== ITfDisplayAttributeProvider ====================
STDMETHODIMP CPinyinTextService::EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** ppEnum) {
    if (!ppEnum) return E_POINTER;
    auto* pInfo = new (std::nothrow) CPinyinDisplayAttributeInfo(m_settings);
    if (!pInfo) return E_OUTOFMEMORY;
    *ppEnum = new (std::nothrow) CPinyinDisplayAttributeEnum(pInfo);
    pInfo->Release();
    return (*ppEnum) ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP CPinyinTextService::GetDisplayAttributeInfo(REFGUID guidInfo,
        ITfDisplayAttributeInfo** ppInfo) {
    if (!ppInfo) return E_POINTER;
    *ppInfo = nullptr;

    if (guidInfo == GUID_PinyinDisplayAttribute) {
        *ppInfo = new (std::nothrow) CPinyinDisplayAttributeInfo(m_settings);
        return (*ppInfo) ? S_OK : E_OUTOFMEMORY;
    }
    return E_FAIL;
}

// ==================== TSF Conversion Compartment ====================
bool CPinyinTextService::readChineseModeFromCompartment(bool* chineseMode) const {
    if (!chineseMode) return false;
    DWORD flags = 0;
    if (!readConversionFlags(&flags)) return false;
    *chineseMode = (flags & TF_CONVERSIONMODE_NATIVE) != 0;
    return true;
}

bool CPinyinTextService::readConversionFlags(DWORD* flags) const {
    if (!flags || !m_pThreadMgr) return false;
    *flags = 0;

    ITfCompartmentMgr* pCompMgr = nullptr;
    if (FAILED(m_pThreadMgr->QueryInterface(IID_ITfCompartmentMgr, (void**)&pCompMgr)) || !pCompMgr) {
        return false;
    }

    ITfCompartment* pComp = nullptr;
    HRESULT hr = pCompMgr->GetCompartment(
        GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION, &pComp);
    pCompMgr->Release();
    if (FAILED(hr) || !pComp) {
        return false;
    }

    VARIANT value;
    VariantInit(&value);
    hr = pComp->GetValue(&value);
    if (SUCCEEDED(hr) && value.vt == VT_I4) {
        *flags = static_cast<DWORD>(value.lVal);
    } else {
        hr = E_FAIL;
    }
    VariantClear(&value);
    pComp->Release();
    return SUCCEEDED(hr);
}

HRESULT CPinyinTextService::writeChineseModeToCompartment(bool chineseMode) {
    DWORD flags = 0;
    if (!readConversionFlags(&flags)) flags = 0;
    flags = chineseMode
        ? (flags | TF_CONVERSIONMODE_NATIVE)
        : (flags & ~TF_CONVERSIONMODE_NATIVE);
    return writeConversionFlags(flags);
}

HRESULT CPinyinTextService::writeConversionFlags(DWORD flags) {
    if (!m_pThreadMgr) return E_UNEXPECTED;

    ITfCompartmentMgr* pCompMgr = nullptr;
    HRESULT hr = m_pThreadMgr->QueryInterface(
        IID_ITfCompartmentMgr, (void**)&pCompMgr);
    if (FAILED(hr) || !pCompMgr) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    ITfCompartment* pComp = nullptr;
    hr = pCompMgr->GetCompartment(
        GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION, &pComp);
    pCompMgr->Release();
    if (FAILED(hr) || !pComp) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    VARIANT value;
    VariantInit(&value);
    value.vt = VT_I4;
    value.lVal = static_cast<LONG>(flags);
    hr = pComp->SetValue(m_clientId, &value);
    VariantClear(&value);
    pComp->Release();
    return hr;
}

HRESULT CPinyinTextService::setFullShapeMode(bool fullShape) {
    DWORD flags = 0;
    if (!readConversionFlags(&flags)) return E_FAIL;
    flags = fullShape
        ? (flags | TF_CONVERSIONMODE_FULLSHAPE)
        : (flags & ~TF_CONVERSIONMODE_FULLSHAPE);
    const HRESULT hr = writeConversionFlags(flags);
    if (SUCCEEDED(hr)) {
        m_fullShapeModeCache = fullShape;
    }
    return hr;
}

bool CPinyinTextService::syncChineseModeFromCompartment(bool applyTransition) {
    bool chineseMode = false;
    if (!readChineseModeFromCompartment(&chineseMode)) {
        return false;
    }

    const bool changed = chineseMode != m_chineseModeCache;
    m_chineseModeCache = chineseMode;
    if (changed && applyTransition) {
        applyChineseModeTransition(chineseMode);
    }
    return true;
}

bool CPinyinTextService::isChineseMode() {
    // 查询路径只刷新缓存；切换副作用统一由 OnChange/SetValue 路径执行。
    syncChineseModeFromCompartment(false);
    return m_chineseModeCache;
}

HRESULT CPinyinTextService::setChineseMode(bool chineseMode) {
    bool currentMode = false;
    if (!readChineseModeFromCompartment(&currentMode)) {
        currentMode = m_chineseModeCache;
    }
    if (currentMode == chineseMode) {
        m_chineseModeCache = currentMode;
        return S_OK;
    }

    // 先更新缓存以吞掉 SetValue 可能同步触发的 OnChange 重入。
    m_chineseModeCache = chineseMode;
    HRESULT hr = writeChineseModeToCompartment(chineseMode);
    if (FAILED(hr)) {
        bool actualMode = false;
        m_chineseModeCache = readChineseModeFromCompartment(&actualMode)
            ? actualMode : currentMode;
        return hr;
    }

    applyChineseModeTransition(chineseMode);
    return S_OK;
}

void CPinyinTextService::applyChineseModeTransition(bool chineseMode) {
    if (!chineseMode) {
        // 切英文：结束当前组合，丢弃未提交拼音，隐藏候选窗。
        if ((m_bComposing && m_pendingAction != ACT_COMMIT) ||
            m_pendingAction == ACT_START ||
            m_pendingAction == ACT_UPDATE) {
            cancelComposition();
        }
        m_engine.clear();
        m_pendingStripQuote = false;
        m_candidateWin.clearCaretAnchors();
        hideCandidateWindow();
        return;
    }

    // 切中文：只进入中文输入状态，不创建/显示候选窗。
    m_engine.clear();
    m_pendingStripQuote = false;
    m_candidateWin.clearCaretAnchors();
    hideCandidateWindow();
}

void CPinyinTextService::initializeConversionCompartment() {
    DWORD flags = 0;
    const bool hasFlags = readConversionFlags(&flags);

    // A newly selected Chinese TIP must start in native/Chinese mode. The
    // conversion compartment is thread-global and can still hold English
    // state left by another TIP (or by the game/CUAS before this profile was
    // activated). Inheriting that bit made the first keys pass straight
    // through as WM_CHAR in legacy IMM32/CUAS hosts such as game
    // Preserve the full-shape/sentence bits, but force NATIVE on activation.
    const DWORD desiredFlags = flags | TF_CONVERSIONMODE_NATIVE;
    m_chineseModeCache = true;
    m_fullShapeModeCache = (desiredFlags & TF_CONVERSIONMODE_FULLSHAPE) != 0;

    if (hasFlags && desiredFlags == flags) {
        return;
    }

    const HRESULT hr = writeConversionFlags(desiredFlags);
    PINYIN_TSF_TRACE("initializeConversionCompartment hasFlags=%d old=0x%lX desired=0x%lX hr=0x%08lX",
                     hasFlags ? 1 : 0, static_cast<unsigned long>(flags),
                     static_cast<unsigned long>(desiredFlags), static_cast<unsigned long>(hr));
    if (FAILED(hr)) {
        OutputDebugStringA("[PinyinIME] Failed to initialize conversion compartment\n");
    }
}

// ==================== ITfCompartmentEventSink ====================
STDMETHODIMP CPinyinTextService::OnChange(REFGUID rguid) {
    if (!m_pThreadMgr) return S_OK;

    // 键盘开关状态变化 (系统级 IME 开关)
    if (rguid == GUID_COMPARTMENT_KEYBOARD_OPENCLOSE) {
        ITfCompartmentMgr* pCompMgr = nullptr;
        if (SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfCompartmentMgr, (void**)&pCompMgr))) {
            ITfCompartment* pComp = nullptr;
            if (SUCCEEDED(pCompMgr->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &pComp))) {
                VARIANT var;
                VariantInit(&var);
                if (SUCCEEDED(pComp->GetValue(&var)) && var.vt == VT_I4) {
                    // 如果系统关闭了 IME 而我们正在组合中, 提交残留文本
                    if (!var.lVal && m_bComposing) {
                        if (m_engine.hasInput()) {
                            std::string rawText = m_engine.rawInput();
                            rawText.erase(std::remove(rawText.begin(), rawText.end(), '\''), rawText.end());
                            m_engine.clear();
                            m_candidateNavigationActive = false;
                            hideCandidateWindow();
                            // 延迟提交 (Async)
                            m_pendingCommit = utf8ToWide(rawText);
                            m_pendingAction = ACT_COMMIT;
                            ITfContext* pCtx = resolveEditContext(nullptr);
                            if (pCtx) {
                                HRESULT hrSession = S_OK;
                                pCtx->RequestEditSession(m_clientId,
                                    new CPinyinEditSession(this, pCtx),
                                    TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hrSession);
                                pCtx->Release();
                            } else {
                                m_pendingCommit.clear();
                                m_pendingAction = ACT_NONE;
                            }
                        }
                    }
                }
                VariantClear(&var);
                pComp->Release();
            }
            pCompMgr->Release();
        }
    }

    // TSF -> 输入法：以 Compartment 当前值为准，并执行切换后的清理。
    if (rguid == GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION) {
        syncChineseModeFromCompartment(true);
        DWORD flags = 0;
        if (readConversionFlags(&flags)) {
            m_fullShapeModeCache = (flags & TF_CONVERSIONMODE_FULLSHAPE) != 0;
        }
        updateLangBarIcon();
    }

    return S_OK;
}

// ==================== 组合管理 ====================
bool CPinyinTextService::startComposition(ITfContext* pContext, TfEditCookie ec) {
    if (m_bComposing) return m_pComposition != nullptr;
    if (!pContext) return false;

    // 获取当前选区；无显式选区时退回 ITfInsertAtSelection(TF_IAS_QUERYONLY)。
    ITfRange* pInsertionRange = acquireInsertionRange(pContext, ec);
    if (!pInsertionRange) {
        PINYIN_TSF_TRACE("startComposition: no insertion range ctx=%p", pContext);
        OutputDebugStringA("[PinyinIME] No insertion range for composition\n");
        return false;
    }
    m_candidateWin.clearCaretAnchors();

    // ── 预组合光标捕获: 在组合文本插入前获取原始光标位置 ──
    // 此时应用程序的原生选区仍然有效, GetTextExt 返回的坐标通常更可靠。
    // 这份锚点只作为组合期间最后一次有效测量失败时的后备，不会被当前
    // 组合测量覆盖。
    {
        ITfRange* pPreCompRange = nullptr;
        if (SUCCEEDED(pInsertionRange->Clone(&pPreCompRange)) && pPreCompRange) {
            if (SUCCEEDED(pPreCompRange->Collapse(ec, TF_ANCHOR_END))) {
                captureTsfCaretRect(
                    pContext, ec, pPreCompRange, m_candidateWin, true);
            }
            pPreCompRange->Release();
        }
    }

    // StartComposition 在 ITfContextComposition 接口上
    ITfContextComposition* pCompCtx = nullptr;
    HRESULT hrStart = E_FAIL;
    ITfComposition* pComp = nullptr;
    if (SUCCEEDED(pContext->QueryInterface(
            IID_ITfContextComposition, reinterpret_cast<void**>(&pCompCtx))) &&
        pCompCtx) {
        hrStart = pCompCtx->StartComposition(ec, pInsertionRange,
            static_cast<ITfCompositionSink*>(this), &pComp);
    }

    if (pCompCtx) pCompCtx->Release();
    if (FAILED(hrStart) || !pComp) {
        pInsertionRange->Release();
        PINYIN_TSF_TRACE("startComposition failed ctx=%p hr=0x%08lX",
                         pContext, static_cast<unsigned long>(hrStart));
        return false;
    }

    m_pComposition = pComp;
    setCompositionContext(pContext);
    m_bComposing = true;

    // 将拼音缓冲区写入组合范围
    std::wstring wBuf = utf8ToWide(m_engine.displayBuffer());
    pInsertionRange->SetText(ec, 0, wBuf.c_str(), static_cast<LONG>(wBuf.size()));

    // 将 TSF 空选区放到 InputSession 的显示光标位置。
    const LONG cursorOffset = static_cast<LONG>(std::min<size_t>(
        m_engine.displayCursorOffset(), wBuf.size()));
    setCollapsedCaretSelection(
        pContext, ec, pInsertionRange, cursorOffset, &m_candidateWin);
    pInsertionRange->Release();

    PINYIN_TSF_TRACE("startComposition ok ctx=%p comp=%p len=%u",
                     pContext, m_pComposition, static_cast<unsigned>(wBuf.size()));
    return true;
}

bool CPinyinTextService::updateComposition(ITfContext* pContext, TfEditCookie ec) {
    if (!m_bComposing || !m_pComposition) {
        // 可能组合被意外终止, 重新开始
        return startComposition(pContext, ec);
    }

    ITfRange* pRange = nullptr;
    if (FAILED(m_pComposition->GetRange(&pRange)) || !pRange) {
        PINYIN_TSF_TRACE("updateComposition: GetRange failed ctx=%p", pContext);
        return false;
    }

    // Do not clear the last valid anchors before measuring the new caret.
    // GetTextExt can transiently return TS_E_NOLAYOUT or {0,0,0,0} while
    // the host relayouts the composition; retaining the previous anchor
    // prevents the candidate window from jumping to a screen corner.
    std::wstring wBuf = utf8ToWide(m_engine.displayBuffer());
    pRange->SetText(ec, 0, wBuf.c_str(), static_cast<LONG>(wBuf.size()));

    // 将 TSF 空选区放到 InputSession 的显示光标位置。
    const LONG cursorOffset = static_cast<LONG>(std::min<size_t>(
        m_engine.displayCursorOffset(), wBuf.size()));
    setCollapsedCaretSelection(
        pContext, ec, pRange, cursorOffset, &m_candidateWin);
    pRange->Release();
    return true;
}

bool CPinyinTextService::performPartialCommit(
    ITfContext* pContext,
    TfEditCookie ec,
    const CommitPlan& plan) {
    if (!pContext || !m_bComposing || !m_pComposition) return false;

    if (!plan.partial) return false;
    if (m_engine.generation() != plan.expected_generation ||
        m_engine.commitGeneration() != plan.expected_commit_generation) {
        m_pendingPartialCommit = CommitPlan{};
        return false;
    }
    if (plan.remaining_raw.size() + plan.candidate.consumed_raw.end !=
        m_engine.rawInput().size()) {
        m_pendingPartialCommit = CommitPlan{};
        return false;
    }

    ITfContextComposition* pCompCtx = nullptr;
    if (FAILED(pContext->QueryInterface(
            IID_ITfContextComposition, reinterpret_cast<void**>(&pCompCtx))) ||
        !pCompCtx) {
        return false;
    }

    ITfRange* pOldRange = nullptr;
    ITfRange* pRollbackRange = nullptr;
    ITfRange* pSuffixRange = nullptr;
    ITfRange* pCompositionRange = nullptr;
    ITfComposition* pNewComposition = nullptr;
    bool succeeded = false;
    bool oldEnded = false;
    bool rollbackSucceeded = false;

    const std::wstring originalDisplay = utf8ToWide(m_engine.displayBuffer());
    const std::wstring committedWide = formatCandidateForCommit(
        utf8ToWide(plan.confirmed_text), false);
    std::string committedText = wideToUtf8(committedWide);
    const std::wstring confirmed = utf8ToWide(committedText);
    const std::wstring remaining = utf8ToWide(plan.remaining_display);
    const std::wstring fullText = confirmed + remaining;

    if (FAILED(m_pComposition->GetRange(&pOldRange)) || !pOldRange ||
        FAILED(pOldRange->SetText(ec, 0, fullText.c_str(), (LONG)fullText.size())) ||
        FAILED(pOldRange->Clone(&pRollbackRange)) || !pRollbackRange ||
        FAILED(pOldRange->Clone(&pSuffixRange)) || !pSuffixRange) {
        goto cleanup;
    }

    {
        LONG shifted = 0;
        if (FAILED(pSuffixRange->ShiftStart(
                ec, static_cast<LONG>(confirmed.size()), &shifted, nullptr))) {
            goto cleanup;
        }
        if (shifted != static_cast<LONG>(confirmed.size())) {
            goto cleanup;
        }
        if (FAILED(pSuffixRange->SetText(
                ec, 0, remaining.c_str(), (LONG)remaining.size()))) {
            goto cleanup;
        }
    }

    m_internalCompositionTransition = true;
    if (FAILED(m_pComposition->EndComposition(ec))) {
        m_internalCompositionTransition = false;
        goto cleanup;
    }
    m_pComposition->Release();
    m_pComposition = nullptr;
    m_bComposing = false;
    oldEnded = true;

    if (SUCCEEDED(pCompCtx->StartComposition(
            ec, pSuffixRange, static_cast<ITfCompositionSink*>(this),
            &pNewComposition)) &&
        pNewComposition) {
        m_pComposition = pNewComposition;
        pNewComposition = nullptr;
        m_bComposing = true;

        if (SUCCEEDED(m_pComposition->GetRange(&pCompositionRange)) &&
            pCompositionRange) {
            const LONG cursor = static_cast<LONG>(std::min<size_t>(
                plan.remaining_cursor, remaining.size()));
            if (!setCollapsedCaretSelection(
                    pContext, ec, pCompositionRange, cursor, nullptr)) {
                succeeded = false;
            } else {
                succeeded = m_engine.applyCandidateCommit(plan);
            }
        }
    }

    if (!succeeded && m_pComposition) {
        m_pComposition->EndComposition(ec);
        m_pComposition->Release();
        m_pComposition = nullptr;
        m_bComposing = false;
    }
    if (!succeeded && pRollbackRange) {
        pRollbackRange->SetText(
            ec, 0, originalDisplay.c_str(), (LONG)originalDisplay.size());
        ITfComposition* pRollbackComposition = nullptr;
        if (SUCCEEDED(pCompCtx->StartComposition(
                ec, pRollbackRange, static_cast<ITfCompositionSink*>(this),
                &pRollbackComposition)) &&
            pRollbackComposition) {
            m_pComposition = pRollbackComposition;
            m_bComposing = true;
            rollbackSucceeded = true;
        }
    }
    m_internalCompositionTransition = false;
    if (m_bComposing) {
        setCompositionContext(pContext);
    } else {
        releaseCompositionContext();
    }

    if (!succeeded && oldEnded && !rollbackSucceeded) {
        // The document now contains ordinary text while the model still holds
        // the old composition. Drop the stale model so the next key cannot
        // mutate text that TSF no longer owns as a composition.
        m_engine.clear();
        m_candidateNavigationActive = false;
        m_pendingPartialCommit = CommitPlan{};
        hideCandidateWindow();
    }

cleanup:
    if (!succeeded && !oldEnded && pOldRange) {
        pOldRange->SetText(
            ec, 0, originalDisplay.c_str(), (LONG)originalDisplay.size());
    }
    if (pCompositionRange) pCompositionRange->Release();
    if (pNewComposition) pNewComposition->Release();
    if (pSuffixRange) pSuffixRange->Release();
    if (pRollbackRange) pRollbackRange->Release();
    if (pOldRange) pOldRange->Release();
    pCompCtx->Release();

    if (!succeeded) m_internalCompositionTransition = false;
    return succeeded;
}

bool CPinyinTextService::commitChinesePunctuation(
        DWORD vk, bool shift, ITfContext* preferredContext) {
    const ChinesePunctuationChoice choice = ResolveChinesePunctuation(
        vk, shift, m_nextDoubleQuoteOpen, m_nextSingleQuoteOpen);
    if (!choice) return false;

    std::wstring punctuation(choice.text);

    bool committed = false;
    if (m_engine.hasInput()) {
        if (!m_engine.m_candidates.empty()) {
            int selIdx = m_candidateWin.m_selectedIndex;
            const int pageCount = (int)m_engine.getPageCandidates().size();
            if (selIdx < 0 || selIdx >= pageCount) selIdx = 0;
            const bool vModeCandidate = m_engine.isVModeCandidatesActive();
            const std::string word = m_engine.selectCandidate(selIdx);
            hideCandidateWindow();
            const std::wstring committedWord = formatCandidateForCommit(
                utf8ToWide(word), vModeCandidate);
            committed = commitComposition(committedWord + punctuation, false, preferredContext);
        } else {
            // Invalid/partial pinyin can have a buffer without candidates. Commit the
            // raw buffer together with the punctuation and clear it so the next key
            // cannot mutate an already-ended composition.
            const std::wstring raw = utf8ToWide(m_engine.rawInput());
            m_engine.clear();
            m_candidateNavigationActive = false;
            m_pendingStripQuote = false;
            hideCandidateWindow();
            committed = commitComposition(raw + punctuation, false, preferredContext);
        }
    } else {
        committed = commitComposition(punctuation, false, preferredContext);
    }

    if (committed) {
        if (choice.toggleDoubleQuote) m_nextDoubleQuoteOpen = !m_nextDoubleQuoteOpen;
        if (choice.toggleSingleQuote) m_nextSingleQuoteOpen = !m_nextSingleQuoteOpen;
    }
    return true;
}

bool CPinyinTextService::commitRawInputBuffer(ITfContext* preferredContext) {
    if (!m_engine.hasInput()) return true;

    // 原样提交输入缓冲，不做拼音候选、繁简转换或标点转换。
    const std::wstring rawText = utf8ToWide(m_engine.rawInput());
    // Shift 处理发生在 keystroke 阶段，允许同步 edit session，确保原始文本先于后续按键上屏。
    const bool committed = commitComposition(rawText, true, preferredContext);
    if (!committed) {
        OutputDebugStringA("[PinyinIME] Raw input commit failed; buffer retained\n");
        return false;
    }

    m_engine.clear();
    m_candidateNavigationActive = false;
    m_pendingStripQuote = false;
    m_candidateWin.clearCaretAnchors();
    hideCandidateWindow();
    return true;
}

bool CPinyinTextService::commitComposition(
        const std::wstring& text, bool synchronous, ITfContext* preferredContext) {
    m_pendingCommit = text;
    m_pendingAction = ACT_COMMIT;
    // 清除 TSF 光标位置缓存
    m_candidateWin.clearCaretAnchors();

    // Prefer the context that owns the composition. The game/CUAS context is a
    // valid edit target even when GetFocus() is temporarily NULL or points at
    // another document during a focus transition.
    ITfContext* pContext = nullptr;
    if (m_pCompositionContext) {
        m_pCompositionContext->AddRef();
        pContext = m_pCompositionContext;
    } else {
        pContext = resolveEditContext(preferredContext);
    }
    PINYIN_TSF_TRACE("commitComposition ctx=%p textLen=%u sync=%d",
                     pContext, static_cast<unsigned>(text.size()), synchronous ? 1 : 0);

    bool completed = false;
    if (pContext) {
        HRESULT hrSession = S_OK;
        const DWORD flags = synchronous
            ? (TF_ES_SYNC | TF_ES_READWRITE)
            : (TF_ES_ASYNCDONTCARE | TF_ES_READWRITE);
        const HRESULT hrRequest = pContext->RequestEditSession(
            m_clientId, new CPinyinEditSession(this, pContext), flags, &hrSession);

        // TF_S_ASYNC is a positive success code: the edit session is queued
        // and still carries its own target context. Treating it as "not
        // completed" made the synchronous Shift-commit path clear the engine
        // buffer while the queued session later became a no-op, or worse left
        // the raw buffer retained for the next key. The pending commit state is
        // intentionally kept alive for that queued session.
        completed = SUCCEEDED(hrRequest) && SUCCEEDED(hrSession);
        PINYIN_TSF_TRACE("commitComposition request=0x%08lX session=0x%08lX accepted=%d",
                         static_cast<unsigned long>(hrRequest),
                         static_cast<unsigned long>(hrSession), completed ? 1 : 0);
        pContext->Release();
    }

    if (!completed && m_pendingAction == ACT_COMMIT) {
        m_pendingAction = ACT_NONE;
        m_pendingCommit.clear();
    }
    return completed;
}

void CPinyinTextService::cancelComposition(bool synchronous) {
    m_pendingCommit = L"";
    m_pendingAction = ACT_CANCEL;
    // 清除 TSF 光标位置缓存
    m_candidateWin.clearCaretAnchors();

    // Prefer the context that actually owns the composition. On a focus-loss
    // notification the thread focus may already point at another document or
    // be NULL; using the owner context avoids queueing the cancel on the wrong
    // edit target.
    ITfContext* pContext2 = nullptr;
    if (m_pCompositionContext) {
        m_pCompositionContext->AddRef();
        pContext2 = m_pCompositionContext;
    } else {
        pContext2 = resolveEditContext(nullptr);
    }

    if (pContext2) {
        HRESULT hrSession2 = S_OK;
        const DWORD flags = synchronous
            ? (TF_ES_SYNC | TF_ES_READWRITE)
            : (TF_ES_ASYNCDONTCARE | TF_ES_READWRITE);
        const HRESULT hrRequest = pContext2->RequestEditSession(
            m_clientId, new CPinyinEditSession(this, pContext2), flags, &hrSession2);
        PINYIN_TSF_TRACE("cancelComposition ctx=%p sync=%d request=0x%08lX session=0x%08lX",
                         pContext2, synchronous ? 1 : 0,
                         static_cast<unsigned long>(hrRequest),
                         static_cast<unsigned long>(hrSession2));
        if (synchronous && m_bComposing && hrSession2 != TF_S_ASYNC &&
            (FAILED(hrRequest) || FAILED(hrSession2))) {
            // A synchronous edit session can be rejected while the host is
            // inside another TSF callback. Fall back to a queued session on
            // the same owning context; the edit session carries its own
            // context reference and remains valid after Deactivate.
            HRESULT retrySession = S_OK;
            const HRESULT retryRequest = pContext2->RequestEditSession(
                m_clientId, new CPinyinEditSession(this, pContext2),
                TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &retrySession);
            PINYIN_TSF_TRACE("cancelComposition async fallback request=0x%08lX session=0x%08lX",
                             static_cast<unsigned long>(retryRequest),
                             static_cast<unsigned long>(retrySession));
        }
        pContext2->Release();
    } else {
        PINYIN_TSF_TRACE("cancelComposition: no context");
    }
}

// ==================== ITfEditSession (在 text_service.h 中声明) ====================
CPinyinEditSession::CPinyinEditSession(
        CPinyinTextService* pService, ITfContext* targetContext)
    : m_cRef(1), m_pService(pService), m_targetContext(targetContext),
      m_requestedAction(0), m_partialPlan() {
    InterlockedIncrement(&g_cDllRef);
    if (m_targetContext) {
        m_targetContext->AddRef();
    }
    if (m_pService) {
        m_pService->AddRef();
        m_requestedAction = static_cast<int>(m_pService->m_pendingAction);
        m_partialPlan = m_pService->m_pendingPartialCommit;
    }
}

CPinyinEditSession::~CPinyinEditSession() {
    if (m_targetContext) {
        m_targetContext->Release();
        m_targetContext = nullptr;
    }
    if (m_pService) {
        m_pService->Release();
        m_pService = nullptr;
    }
}

STDMETHODIMP CPinyinEditSession::DoEditSession(TfEditCookie ec) {
    if (!m_pService) return E_FAIL;

    CPinyinTextService* svc = m_pService;
    const auto requested =
        static_cast<CPinyinTextService::PendingAction>(m_requestedAction);

    // Use the exact context on which RequestEditSession() was called. In
    // legacy IMM32/CUAS hosts (old QQ), GetFocus() can be NULL or can
    // already point at a different document when the queued session runs. The
    // old code re-queried GetFocus() here and silently dropped the session.
    ITfContext* pContext = nullptr;
    if (m_targetContext) {
        m_targetContext->AddRef();
        pContext = m_targetContext;
    } else if (svc->m_pThreadMgr) {
        ITfDocumentMgr* pDocMgr = nullptr;
        if (SUCCEEDED(svc->m_pThreadMgr->GetFocus(&pDocMgr)) && pDocMgr) {
            pDocMgr->GetTop(&pContext);
            pDocMgr->Release();
        }
    }
    if (!pContext &&
        (requested == CPinyinTextService::ACT_COMMIT ||
         requested == CPinyinTextService::ACT_CANCEL)) {
        pContext = svc->resolveEditContext(nullptr);
    }

    PINYIN_TSF_TRACE("DoEditSession action=%d ctx=%p composing=%d pending=%d threadMgr=%p",
                     static_cast<int>(requested), pContext, svc->m_bComposing ? 1 : 0,
                     static_cast<int>(svc->m_pendingAction), svc->m_pThreadMgr);

    // A START/UPDATE/PARTIAL edit session created before Deactivate must become
    // a no-op. COMMIT/CANCEL carries its own target context and is allowed to
    // finish ending the composition after Deactivate released the thread mgr.
    if (!svc->m_pThreadMgr &&
        requested != CPinyinTextService::ACT_COMMIT &&
        requested != CPinyinTextService::ACT_CANCEL) {
        if (pContext) pContext->Release();
        return S_OK;
    }

    // 只按创建 edit session 时捕获的动作分派。旧版本读取实时
    // m_pendingAction，导致排队的 UPDATE 在用户提交/取消后还会继续
    // 落入 START/UPDATE 分支并重新显示候选窗。
    if (requested == CPinyinTextService::ACT_COMMIT ||
        requested == CPinyinTextService::ACT_CANCEL) {
        if (svc->m_pendingAction != requested) {
            if (pContext) pContext->Release();
            return S_OK;
        }
        if (svc->m_bComposing && svc->m_pComposition) {
            ITfRange* pRange = nullptr;
            if (SUCCEEDED(svc->m_pComposition->GetRange(&pRange)) && pRange) {
                if (!svc->m_pendingCommit.empty()) {
                    pRange->SetText(ec, 0,
                        svc->m_pendingCommit.c_str(),
                        static_cast<LONG>(svc->m_pendingCommit.size()));
                    pRange->Collapse(ec, TF_ANCHOR_END);
                    TF_SELECTION tfSel{};
                    tfSel.range = pRange;
                    tfSel.style.ase = TF_AE_END;
                    tfSel.style.fInterimChar = FALSE;
                    if (pContext) {
                        pContext->SetSelection(ec, 1, &tfSel);
                    }
                } else {
                    pRange->SetText(ec, 0, L"", 0);
                }
                pRange->Release();
            }
            svc->m_pComposition->EndComposition(ec);
            svc->m_pComposition->Release();
            svc->m_pComposition = nullptr;
            svc->m_bComposing = false;
        } else if (!svc->m_pendingCommit.empty() && pContext) {
            // 无活动组合时直接插入文本 (中文标点、全角符号等)
            ITfRange* pInsertionRange = acquireInsertionRange(pContext, ec);
            if (pInsertionRange) {
                pInsertionRange->SetText(ec, 0,
                    svc->m_pendingCommit.c_str(),
                    static_cast<LONG>(svc->m_pendingCommit.size()));
                pInsertionRange->Collapse(ec, TF_ANCHOR_END);
                TF_SELECTION tfSel{};
                tfSel.range = pInsertionRange;
                tfSel.style.ase = TF_AE_END;
                tfSel.style.fInterimChar = FALSE;
                pContext->SetSelection(ec, 1, &tfSel);
                pInsertionRange->Release();
            }
        }
        svc->m_pendingCommit.clear();
        svc->m_pendingAction = CPinyinTextService::ACT_NONE;
        svc->releaseCompositionContext();
        svc->hideCandidateWindow();
        if (pContext) pContext->Release();
        return S_OK;
    }

    // A newer commit/cancel was queued after this edit session. Let that
    // action's own session run instead of mutating the composition first.
    if (svc->m_pendingAction == CPinyinTextService::ACT_COMMIT ||
        svc->m_pendingAction == CPinyinTextService::ACT_CANCEL) {
        if (pContext) pContext->Release();
        return S_OK;
    }

    // Focus loss/document change invalidates queued START/UPDATE/PARTIAL
    // sessions. Never let an old async edit session resurrect a composition
    // after the host has already moved elsewhere.
    if (svc->m_pendingAction != requested) {
        if (pContext) pContext->Release();
        return S_OK;
    }

    // 处理 PARTIAL_COMMIT 必须保持单个 read-write edit session。
    bool partialCommitHandled = false;
    if (requested == CPinyinTextService::ACT_PARTIAL_COMMIT) {
        if (pContext) {
            partialCommitHandled = svc->performPartialCommit(pContext, ec, m_partialPlan);
            if (partialCommitHandled) {
                if (svc->updateComposition(pContext, ec)) {
                    svc->showCandidateWindow();
                } else {
                    svc->hideCandidateWindow();
                }
            }
        }
    }

    // 处理 START / UPDATE composition (使用 edit session 捕获的 context)
    if (!partialCommitHandled && requested == CPinyinTextService::ACT_START) {
        if (pContext) {
            if (svc->startComposition(pContext, ec)) {
                // startComposition 捕获了准确的 TSF 光标位置, 重新定位候选窗口
                svc->showCandidateWindow();
            } else {
                // Do not present a candidate list without a live composition.
                svc->hideCandidateWindow();
            }
        }
    } else if (!partialCommitHandled && requested == CPinyinTextService::ACT_UPDATE) {
        if (pContext) {
            if (svc->updateComposition(pContext, ec)) {
                // updateComposition 刷新了 TSF 光标位置缓存, 重新定位候选窗口
                svc->showCandidateWindow();
            } else {
                svc->hideCandidateWindow();
            }
        }
    }

    // 清理 context
    if (pContext) pContext->Release();

    if (svc->m_pendingAction == requested) {
        svc->m_pendingAction = CPinyinTextService::ACT_NONE;
        if (requested == CPinyinTextService::ACT_PARTIAL_COMMIT &&
            partialCommitHandled) {
            svc->m_pendingPartialCommit = CommitPlan{};
        }
    }
    return S_OK;
}

// ==================== 辅助方法 ====================
std::wstring CPinyinTextService::convertForDisplay(const std::wstring& text) {
    return m_opencc.convertWide(text, m_settings.conversion);
}

std::wstring CPinyinTextService::convertForCommit(const std::wstring& text) {
    return m_opencc.convertWide(text, m_settings.conversion);
}

std::wstring CPinyinTextService::formatCandidateForCommit(
    const std::wstring& sourceText,
    bool vModeCandidate) {
    if (vModeCandidate) return sourceText;
    return convertForCommit(sourceText);
}

void CPinyinTextService::loadSettings() {
    pinyin_paths::EnsurePinyinDataDirectoriesW();
    const std::string path = pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinSettingsPathW());
    if (m_engine.m_pSettings != &m_settings) {
        m_engine.setSettings(&m_settings);
    }
    // reloadSettings() 会同时同步 InputSession、清理派生缓存并刷新当前候选。
    // 文件不存在时保留已初始化的默认值。
    m_engine.reloadSettings(path);
}

void CPinyinTextService::handleSettingsChanged() {
    loadSettings();
    if (m_bComposing) {
        ITfDocumentMgr* pDocMgr = nullptr;
        if (m_pThreadMgr &&
            SUCCEEDED(m_pThreadMgr->GetFocus(&pDocMgr)) && pDocMgr) {
            ITfContext* pContext = nullptr;
            if (SUCCEEDED(pDocMgr->GetTop(&pContext)) && pContext) {
                requestCompositionUpdate(pContext);
                pContext->Release();
            }
            pDocMgr->Release();
        }
    } else if (m_candidateWin.m_visible) {
        m_candidateWin.refresh();
        refreshCandidateUIElement(0);
    }
    updateLangBarIcon();
}

bool CPinyinTextService::shouldHandleDoublePinyinSemicolon() {
    if (!isChineseMode() || !m_engine.m_pSettings) return false;
    if ((GetKeyState(VK_CAPITAL) & 1) != 0) return false;
    if (m_engine.m_pSettings->inputMode != InputMode::DoublePinyin) return false;
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) return false;
    return DoublePinyin::CanContinueWithSemicolon(
        m_engine.encodeWithExplicitBoundaries(), m_engine.m_pSettings->doublePinyinScheme);
}

bool CPinyinTextService::canStartDoublePinyinVMode(
    DWORD vk,
    bool shiftDown,
    bool ctrlDown,
    bool altDown,
    bool winDown,
    bool chineseMode,
    bool capsLock) const {
    return chineseMode && !capsLock && shiftDown && !ctrlDown && !altDown &&
           !winDown && vk == 'V' && m_settings.enableVMode &&
           m_engine.m_pSettings &&
           m_engine.m_pSettings->inputMode == InputMode::DoublePinyin &&
           !m_engine.hasInput();
}

void CPinyinTextService::syncCandidateUIShownState(bool shown) {
    if (!m_pCandidateUI) return;
    m_syncingCandidateUIShownState = true;
    m_pCandidateUI->Show(shown ? TRUE : FALSE);
    m_syncingCandidateUIShownState = false;
}

void CPinyinTextService::updateCandidateUIElement(DWORD updatedFlags) {
    if (!m_pCandidateUI) return;

    std::vector<std::wstring> displayCandidates;
    displayCandidates.reserve(m_engine.m_candidates.size());
    const bool vMode = m_engine.isVModeCandidatesActive();
    for (const CandidateMeta& candidate : m_engine.m_candidates) {
        std::wstring text = utf8ToWide(candidate.text);
        if (!vMode) text = convertForDisplay(text);
        displayCandidates.push_back(std::move(text));
    }

    const int pageSize = std::max(1, m_engine.getPageSize());
    std::vector<UINT> pageIndexes;
    if (!displayCandidates.empty()) {
        pageIndexes.reserve((displayCandidates.size() + pageSize - 1) / pageSize);
        for (size_t start = 0; start < displayCandidates.size(); start += pageSize) {
            pageIndexes.push_back(static_cast<UINT>(start));
        }
    }

    const int maxPage = displayCandidates.empty()
        ? 0
        : std::max(0, static_cast<int>((displayCandidates.size() + pageSize - 1) / pageSize) - 1);
    const int currentPage = std::clamp(m_engine.m_pageIndex, 0, maxPage);
    UINT selection = CandidateUIElement::kNoSelection;
    if (!displayCandidates.empty()) {
        const int pageStart = currentPage * pageSize;
        const int countOnPage = std::min(
            pageSize, static_cast<int>(displayCandidates.size()) - pageStart);
        const int localSelection = std::clamp(m_candidateWin.m_selectedIndex, 0, countOnPage - 1);
        selection = static_cast<UINT>(pageStart + localSelection);
    }

    ITfDocumentMgr* pDocMgr = nullptr;
    if (m_pThreadMgr) {
        if (FAILED(m_pThreadMgr->GetFocus(&pDocMgr))) pDocMgr = nullptr;
    }
    if (!pDocMgr && m_focusDocumentMgr) {
        m_focusDocumentMgr->AddRef();
        pDocMgr = m_focusDocumentMgr;
    }
    if (!pDocMgr && m_pCompositionContext) {
        m_pCompositionContext->GetDocumentMgr(&pDocMgr);
    }
    std::optional<DWORD> flags;
    if (updatedFlags != 0) flags = updatedFlags;
    m_pCandidateUI->UpdateSnapshot(
        std::move(displayCandidates),
        std::move(pageIndexes),
        selection,
        static_cast<UINT>(currentPage),
        pDocMgr,
        flags);
    if (pDocMgr) pDocMgr->Release();
}

void CPinyinTextService::refreshCandidateUIElement(DWORD updatedFlags) {
    if (!m_pCandidateUI) return;
    updateCandidateUIElement(updatedFlags);
    if (m_candidateUIElementActive && m_hostDrawsCandidates && m_pUIElementMgr) {
        m_pUIElementMgr->UpdateUIElement(m_candidateUIElementId);
    }
}

void CPinyinTextService::ensureCandidateWindow() {
    if (m_candidateWin.m_hwnd) return;
    if (m_consoleMode) return;

    if (!m_gdiplusToken) {
        Gdiplus::GdiplusStartupInput gdiSI;
        Gdiplus::GdiplusStartup(&m_gdiplusToken, &gdiSI, nullptr);
    }

    // The window must live on the TSF activation thread and be driven by the
    // host's message pump. Creating it lazily is important for UI-less game
    // hosts: they may never allow the TIP's own candidate window.
    m_candidateWin.m_pEngine = &m_engine;
    m_candidateWin.m_pSettings = &m_settings;
    m_candidateWin.m_convertForDisplay = [this](const std::wstring& text) {
        if (m_engine.isVModeCandidatesActive()) return text;
        return convertForDisplay(text);
    };
    m_candidateWin.create(g_hDllInst, m_hostBandMode);
    m_candidateWin.m_onCandidateClick = [this](int index) {
        handleKeyCommit(index);
    };
    m_candidateWin.m_onThemeChanged = [this]() {
        updateLangBarIcon();
        m_candidateWin.refresh();
        refreshCandidateUIElement(0);
    };
    m_candidateWin.m_onSettingsChanged = [this]() {
        handleSettingsChanged();
    };
    PINYIN_TSF_TRACE("ensureCandidateWindow hwnd=%p uiLess=%d hostBand=%d",
                     m_candidateWin.m_hwnd, m_uiLessMode ? 1 : 0,
                     m_hostBandMode ? 1 : 0);
    if (m_candidateWin.m_hwnd) {
        OutputDebugStringA("[PinyinIME] Candidate window created\n");
    }
}

void CPinyinTextService::showCandidateWindow() {
    if (!m_engine.hasInput() || m_engine.m_candidates.empty()) {
        hideCandidateWindow();
        return;
    }

    if (m_pUIElementMgr && m_pCandidateUI) {
        updateCandidateUIElement(0);
        if (!m_candidateUIElementActive) {
            BOOL allowTipUi = TRUE;
            DWORD elementId = 0;
            const HRESULT hr = m_pUIElementMgr->BeginUIElement(
                m_pCandidateUI, &allowTipUi, &elementId);
            PINYIN_TSF_TRACE("BeginUIElement hr=0x%08lX allowTipUi=%d id=%lu uiLess=%d",
                             static_cast<unsigned long>(hr), allowTipUi ? 1 : 0,
                             static_cast<unsigned long>(elementId), m_uiLessMode ? 1 : 0);
            if (SUCCEEDED(hr)) {
                m_candidateUIElementActive = true;
                m_candidateUIElementId = elementId;
                m_hostDrawsCandidates = (allowTipUi == FALSE);
                if (m_hostDrawsCandidates) {
                    // The UILess host owns drawing. Do not create/show a
                    // topmost window (which may be hidden behind or eject an
                    // exclusive-fullscreen game); publish data via UIElement.
                    syncCandidateUIShownState(false);
                    if (m_candidateWin.m_hwnd) m_candidateWin.hide();
                    m_pUIElementMgr->UpdateUIElement(m_candidateUIElementId);
                    return;
                }
            } else if (m_uiLessMode) {
                // UI-less hosts must not receive a topmost HWND fallback when
                // the candidate element cannot be registered.
                hideCandidateWindow();
                return;
            }
        } else if (m_hostDrawsCandidates) {
            syncCandidateUIShownState(false);
            if (m_candidateWin.m_hwnd) m_candidateWin.hide();
            m_pUIElementMgr->UpdateUIElement(m_candidateUIElementId);
            return;
        }
    } else if (m_uiLessMode) {
        // No ITfUIElementMgr on a UI-less thread: there is no legal way to
        // show a visible UI. Never fall back to a topmost candidate window.
        hideCandidateWindow();
        return;
    }

    ensureCandidateWindow();
    if (!m_candidateWin.m_hwnd) return;
    m_candidateWin.show(m_engine.getPageCandidates());
    if (m_candidateUIElementActive) {
        syncCandidateUIShownState(m_candidateWin.m_visible);
    }
}

void CPinyinTextService::hideCandidateWindow() {
    if (m_candidateWin.m_hwnd) {
        m_candidateWin.hide();
    }
    if (m_candidateUIElementActive && m_pUIElementMgr) {
        PINYIN_TSF_TRACE("EndUIElement id=%lu hostDraws=%d",
                         static_cast<unsigned long>(m_candidateUIElementId),
                         m_hostDrawsCandidates ? 1 : 0);
        syncCandidateUIShownState(false);
        m_pUIElementMgr->EndUIElement(m_candidateUIElementId);
    }
    m_candidateUIElementActive = false;
    m_candidateUIElementId = 0;
    m_hostDrawsCandidates = false;
}

void CPinyinTextService::requestCompositionUpdate(
    ITfContext* pContext, bool allowStart) {
    if (!m_bComposing && !allowStart) return;

    auto showFallback = [this]() {
        // A candidate window without a live composition is only a desktop
        // fallback. A UI-less host must never receive a phantom candidate UI.
        if (m_engine.hasInput() && !m_uiLessMode) showCandidateWindow();
    };

    // Prefer the exact ITfContext supplied by OnKeyDown. In legacy
    // IMM32/CUAS hosts GetFocus() may be NULL at this point even though the
    // key event carries a perfectly valid context.
    ITfContext* target = nullptr;
    if (pContext) {
        pContext->AddRef();
        target = pContext;
    } else {
        target = resolveEditContext(nullptr);
    }
    if (!target) {
        showFallback();
        return;
    }

    const PendingAction requested = m_bComposing ? ACT_UPDATE : ACT_START;
    m_pendingAction = requested;
    HRESULT hrSession = S_OK;
    const HRESULT hrRequest = target->RequestEditSession(
        m_clientId,
        new CPinyinEditSession(this, target),
        TF_ES_ASYNCDONTCARE | TF_ES_READWRITE,
        &hrSession);
    PINYIN_TSF_TRACE("requestCompositionUpdate action=%d ctx=%p request=0x%08lX session=0x%08lX",
                     static_cast<int>(requested), target,
                     static_cast<unsigned long>(hrRequest),
                     static_cast<unsigned long>(hrSession));
    target->Release();

    if (FAILED(hrRequest) || FAILED(hrSession)) {
        if (m_pendingAction == requested) m_pendingAction = ACT_NONE;
        OutputDebugStringA("[PinyinIME] Composition edit session request failed\n");
        showFallback();
    }
}

void CPinyinTextService::appendInputCharacter(
    char ch, bool preserveCase, ITfContext* pContext) {
    m_candidateNavigationActive = false;
    if (preserveCase) {
        m_engine.addVModeChar(ch);
    } else {
        m_engine.addChar(ch);
    }
    requestCompositionUpdate(pContext, true);
}

bool CPinyinTextService::requestPartialCommit(const CommitPlan& plan) {
    if (!m_bComposing || !m_pComposition) return false;

    ITfContext* pContext = nullptr;
    if (m_pCompositionContext) {
        m_pCompositionContext->AddRef();
        pContext = m_pCompositionContext;
    } else {
        pContext = resolveEditContext(nullptr);
    }
    if (!pContext) return false;

    m_pendingPartialCommit = plan;
    m_pendingAction = ACT_PARTIAL_COMMIT;
    HRESULT hrSession = S_OK;
    const HRESULT hrRequest = pContext->RequestEditSession(
        m_clientId,
        new CPinyinEditSession(this, pContext),
        TF_ES_ASYNCDONTCARE | TF_ES_READWRITE,
        &hrSession);
    PINYIN_TSF_TRACE("requestPartialCommit ctx=%p request=0x%08lX session=0x%08lX",
                     pContext, static_cast<unsigned long>(hrRequest),
                     static_cast<unsigned long>(hrSession));
    pContext->Release();
    const bool accepted = SUCCEEDED(hrRequest) && SUCCEEDED(hrSession);
    if (!accepted && m_pendingAction == ACT_PARTIAL_COMMIT) {
        m_pendingAction = ACT_NONE;
    }
    return accepted;
}

void CPinyinTextService::handleKeyCommit(int candidateIndex) {
    const bool vModeCandidate = m_engine.isVModeCandidatesActive();
    const std::optional<CommitPlan> plan =
        m_engine.prepareCandidateCommit(candidateIndex);
    if (plan && plan->partial) {
        if (requestPartialCommit(*plan)) {
            m_candidateNavigationActive = false;
        }
        return;
    }

    std::string text = m_engine.selectCandidate(candidateIndex);
    if (!text.empty()) {
        const std::wstring committed = formatCandidateForCommit(
            utf8ToWide(text), vModeCandidate);
        m_candidateNavigationActive = false;
        hideCandidateWindow();
        commitComposition(committed);
    }
}
