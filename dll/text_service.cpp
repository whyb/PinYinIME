// dll/text_service.cpp — CPinyinTextService 实现
// TSF 文本服务核心: 激活/停用, 按键处理, 组合管理, 候选窗口
#include "text_service.h"
#include "class_factory.h"
#include <atomic>
#include "../shared/dpi_helper.h"
#include "../shared/system_theme.h"
#include "../shared/utf_utils.h"
#include "../shared/runtime_paths.h"
#include "../shared/chinese_punctuation.h"
#include "../shared/emoji_text_renderer.h"

// 中文标点映射与引号开闭状态由 shared/chinese_punctuation.h 统一维护。

static bool isChinesePunctVK(DWORD vk) {
    return vk == VK_OEM_1 || vk == VK_OEM_2 || vk == VK_OEM_3 ||
           vk == VK_OEM_4 || vk == VK_OEM_5 || vk == VK_OEM_6 ||
           vk == VK_OEM_7 || vk == VK_OEM_COMMA || vk == VK_OEM_PERIOD ||
           vk == VK_OEM_MINUS || vk == VK_OEM_PLUS || vk == VK_OEM_102;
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

// ==================== CPinyinTextService 构造 / 析构 ====================
CPinyinTextService::CPinyinTextService()
    : m_cRef(1), m_pThreadMgr(nullptr), m_clientId(0), m_activateFlags(0),
      m_dwKeyEventCookie(0), m_dwCompositionCookie(0), m_dwDisplayAttrCookie(0),
      m_dwCompartmentKeyboardCookie(0), m_dwCompartmentConversionCookie(0), m_gdiplusToken(0), m_pLangBarItemSink(nullptr),
      m_dwLangBarSinkCookie(0), m_langBarItemAdded(false),
      m_chineseModeCache(true), m_fullShapeModeCache(false),
      m_shiftToggle(), m_ctrlToggle(),
      m_pendingAction(ACT_NONE), m_pComposition(nullptr), m_bComposing(false),
      m_candidateNavigationActive(false), m_internalCompositionTransition(false),
      m_pendingStripQuote(false), m_nextDoubleQuoteOpen(true),
      m_nextSingleQuoteOpen(true)
{
}

CPinyinTextService::~CPinyinTextService() {
    removeLangBarItem();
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
    HMENU menu = CreatePopupMenu();
    if (!menu) return E_FAIL;
    const bool capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    const bool chinese = m_chineseModeCache;
    AppendMenuW(menu, MF_STRING | (chinese ? MF_CHECKED : MF_UNCHECKED),
                1, L"中文模式");
    AppendMenuW(menu, MF_STRING | (!chinese ? MF_CHECKED : MF_UNCHECKED),
                2, L"英文模式");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 3, L"设置");
    AppendMenuW(menu, MF_STRING, 4, L"反馈");
    if (capsLock) {
        EnableMenuItem(menu, 1, MF_BYCOMMAND | MF_GRAYED);
        EnableMenuItem(menu, 2, MF_BYCOMMAND | MF_GRAYED);
    }

    HWND owner = (m_candidateWin.m_hwnd && IsWindow(m_candidateWin.m_hwnd))
        ? m_candidateWin.m_hwnd
        : GetForegroundWindow();
    if (owner) SetForegroundWindow(owner);
    const UINT command = TrackPopupMenuEx(
        menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_LEFTALIGN,
        pt.x, pt.y, owner, nullptr);
    if (owner) PostMessageW(owner, WM_NULL, 0, 0);
    DestroyMenu(menu);

    handleLangBarMenuCommand(static_cast<UINT>(command));
    return S_OK;
}

void CPinyinTextService::handleLangBarMenuCommand(UINT command) {
    const bool capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    if (command == 1 || command == 2) {
        if (!capsLock && commitRawInputBuffer()) {
            setChineseMode(command == 1);
            updateLangBarIcon();
        }
    } else if (command == 3) {
        openHelper(false);
    } else if (command == 4) {
        openHelper(true);
    }
}

STDMETHODIMP CPinyinTextService::InitMenu(ITfMenu* pMenu) {
    if (!pMenu) return E_INVALIDARG;
    syncChineseModeFromCompartment(false);
    const bool capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    const bool chinese = m_chineseModeCache;
    DWORD modeFlags = capsLock ? TF_LBMENUF_GRAYED : 0;

    HRESULT hr = pMenu->AddMenuItem(
        1, modeFlags | (chinese ? TF_LBMENUF_RADIOCHECKED : 0),
        nullptr, nullptr,
        L"中文模式", static_cast<ULONG>(wcslen(L"中文模式")), nullptr);
    if (FAILED(hr)) return hr;
    hr = pMenu->AddMenuItem(
        2, modeFlags | (!chinese ? TF_LBMENUF_RADIOCHECKED : 0),
        nullptr, nullptr,
        L"英文模式", static_cast<ULONG>(wcslen(L"英文模式")), nullptr);
    if (FAILED(hr)) return hr;
    hr = pMenu->AddMenuItem(0, TF_LBMENUF_SEPARATOR, nullptr, nullptr,
                            nullptr, 0, nullptr);
    if (FAILED(hr)) return hr;
    hr = pMenu->AddMenuItem(3, 0, nullptr, nullptr,
                            L"设置", static_cast<ULONG>(wcslen(L"设置")), nullptr);
    if (FAILED(hr)) return hr;
    return pMenu->AddMenuItem(4, 0, nullptr, nullptr,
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
    if (c == 0) delete this;
    return c;
}

// ==================== ITfTextInputProcessorEx ====================
STDMETHODIMP CPinyinTextService::ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD dwFlags) {
    m_pThreadMgr = ptim;
    m_pThreadMgr->AddRef();
    m_clientId = tid;
    m_activateFlags = dwFlags;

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
    pinyin_emoji::initialize(
        pinyin_paths::JoinPath(cnDictDirectory, L"Twemoji.Mozilla.ttf"));

    // 初始化拼音引擎
    m_engine.init();
    m_engine.setSymbolsV(&m_symbolsV);
    m_engine.setSmartCandidates(&m_smartCandidates);
    g_pSharedEngine = &m_engine;  // 候选窗口需要通过全局指针访问引擎

    // 初始化 GDI+
    Gdiplus::GdiplusStartupInput gdiSI;
    Gdiplus::GdiplusStartup(&m_gdiplusToken, &gdiSI, nullptr);

    // 创建候选窗口 (在 TSF 激活线程上, 由应用程序消息泵驱动)
    // 设置指针以便候选窗口使用
    m_candidateWin.m_pEngine = &m_engine;
    m_candidateWin.m_pSettings = &m_settings;
    m_candidateWin.m_convertForDisplay = [this](const std::wstring& text) {
        if (m_engine.isVModeCandidatesActive()) return text;
        return convertForDisplay(text);
    };
    m_candidateWin.create(g_hDllInst);
    m_candidateWin.m_onCandidateClick = [this](int index) {
        handleKeyCommit(index);
    };
    m_candidateWin.m_onThemeChanged = [this]() {
        updateLangBarIcon();
        m_candidateWin.refresh();
    };
    m_candidateWin.m_onSettingsChanged = [this]() {
        handleSettingsChanged();
    };
    OutputDebugStringA("[PinyinIME] Candidate window created\n");

    // ── 1. 注册 KeyEventSink ──
    ITfKeystrokeMgr* pKeystrokeMgr = nullptr;
    if (SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfKeystrokeMgr, (void**)&pKeystrokeMgr))) {
        pKeystrokeMgr->AdviseKeyEventSink(m_clientId,
            static_cast<ITfKeyEventSink*>(this), TRUE);
        pKeystrokeMgr->Release();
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
    addLangBarItem();
    updateLangBarIcon();

    // ── 3. 注册 DisplayAttributeProvider (组合文本显示属性) ──
    ITfSourceSingle* pSourceSingle = nullptr;
    if (SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfSourceSingle, (void**)&pSourceSingle))) {
        pSourceSingle->AdviseSingleSink(m_clientId, IID_ITfDisplayAttributeProvider,
            static_cast<ITfDisplayAttributeProvider*>(this));
        m_dwDisplayAttrCookie = 1;  // ITfSourceSingle 不使用 cookie, 标记已安装
        pSourceSingle->Release();
    }

    return S_OK;
}

STDMETHODIMP CPinyinTextService::Deactivate() {
    // 如果正在组合, 提交残留文本
    if (m_bComposing) {
        cancelComposition();
    }

        // Windows 在 profile 失活后自动隐藏 GUID_LBI_INPUTMODE 项。
    removeLangBarItem();

    // ── 1. 注销 KeyEventSink ──
    ITfKeystrokeMgr* pKeystrokeMgr = nullptr;
    if (m_pThreadMgr && SUCCEEDED(m_pThreadMgr->QueryInterface(IID_ITfKeystrokeMgr, (void**)&pKeystrokeMgr))) {
        pKeystrokeMgr->UnadviseKeyEventSink(m_clientId);
        pKeystrokeMgr->Release();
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
    m_candidateWin.hide();
    m_candidateWin.destroy();
    m_candidateWin.m_pEngine = nullptr;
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

STDMETHODIMP CPinyinTextService::OnTestKeyDown(ITfContext*, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    *pfEaten = FALSE;

    DWORD vk = (DWORD)wParam;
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

    if (shiftDown) {
        m_shiftToggle.modifierUsed = true;

        // Shift 标点必须在这里吃掉，不能先走“Shift+任意键”的透传分支。
        if (!ctrlDown && !altDown && !winDown &&
            useChinesePunctuation && HasChinesePunctuation(vk, true)) {
            *pfEaten = TRUE;
            return S_OK;
        }

        if (m_shiftToggle.firstModifiedKey == 0) {
            if (commitRawInputBuffer()) {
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
            commitComposition(std::wstring(1, fullWidth));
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

    // Shift 标点优先于“提交原始输入后透传”的通用 Shift 分支。
    // OnTestKeyDown 已吃掉该键，因此这里只提交一次中文标点。
    if (shiftDown && !ctrlDown && !altDown && !winDown &&
        useChinesePunctuation && HasChinesePunctuation(vk, true)) {
        m_shiftToggle.modifierUsed = true;
        commitChinesePunctuation(vk, true);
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
            if (commitRawInputBuffer()) {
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
        commitComposition(utf8ToWide(rawText));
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
                // 缓冲区非空: 组合文本与候选栏通过异步编辑会话立即更新。
                showCandidateWindow();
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
                showCandidateWindow();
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
        showCandidateWindow();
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
        showCandidateWindow();

        if (pContext) {
            ITfDocumentMgr* pDocMgr = nullptr;
            if (SUCCEEDED(m_pThreadMgr->GetFocus(&pDocMgr)) && pDocMgr) {
                ITfContext* pCtx = nullptr;
                if (SUCCEEDED(pDocMgr->GetTop(&pCtx)) && pCtx) {
                    HRESULT hrSession = S_OK;
                    m_pendingAction = m_bComposing ? ACT_UPDATE : ACT_START;
                    pCtx->RequestEditSession(m_clientId,
                            new CPinyinEditSession(this),
                            TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hrSession);
                    pCtx->Release();
                }
                pDocMgr->Release();
            }
        }

        *pfEaten = TRUE;
        return S_OK;
    }

    // ── 中文标点符号: 仅中文字符模式且非 Caps Lock/A 模式生效 ──
    // If the candidate window is open, commit the selected candidate first,
    // then append the punctuation (e.g. "nihao" + ";" → "你好；").
    if (useChinesePunctuation) {
        bool shiftDown2 = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0 ||
                          m_shiftToggle.shiftDown;
        if (commitChinesePunctuation(vk, shiftDown2)) {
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
        showCandidateWindow();

        // 开始或扩展 TSF 组合 (内联显示拼音)
        if (pContext) {
            ITfDocumentMgr* pDocMgr = nullptr;
            if (SUCCEEDED(m_pThreadMgr->GetFocus(&pDocMgr)) && pDocMgr) {
                ITfContext* pCtx = nullptr;
                if (SUCCEEDED(pDocMgr->GetTop(&pCtx)) && pCtx) {
                    HRESULT hrSession = S_OK;
                    m_pendingAction = m_bComposing ? ACT_UPDATE : ACT_START;
                    pCtx->RequestEditSession(m_clientId,
                            new CPinyinEditSession(this),
                            TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hrSession);
                    pCtx->Release();
                }
                pDocMgr->Release();
            }
        }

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

// ITfKeyEventSink::OnSetFocus — 焦点丢失时清理候选窗口
STDMETHODIMP CPinyinTextService::OnSetFocus(BOOL fForeground) {
    if (fForeground) {
        // 焦点恢复时从 TSF 重新同步，避免使用陈旧的本地缓存。
        loadSettings();
        syncChineseModeFromCompartment(true);
        updateLangBarIcon();
    } else {
        // 失去焦点: 取消组合 + 隐藏候选窗口 + 清除位置缓存
        m_shiftToggle = ShiftToggleState{};
        m_ctrlToggle = ShiftToggleState{};
        if (m_engine.hasInput()) {
            m_engine.clear();
        }
        m_candidateNavigationActive = false;
        if (m_bComposing) {
            cancelComposition();
        }
        m_candidateWin.m_hasTsfCaretPos = false;
        m_candidateWin.m_hasPreCompCaretPos = false;
        hideCandidateWindow();
    }
    return S_OK;
}

// ==================== ITfCompositionSink ====================
STDMETHODIMP CPinyinTextService::OnCompositionTerminated(TfEditCookie, ITfComposition* pComposition) {
    if (m_internalCompositionTransition) {
        return S_OK;
    }
    if (m_pComposition == pComposition) {
        m_pComposition->Release();
        m_pComposition = nullptr;
        m_bComposing = false;
        m_candidateWin.m_hasTsfCaretPos = false;
        m_candidateWin.m_hasPreCompCaretPos = false;
        m_engine.clear();
        m_candidateNavigationActive = false;
        hideCandidateWindow();
    }
    return S_OK;
}

// ==================== ITfDisplayAttributeProvider ====================
STDMETHODIMP CPinyinTextService::EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** ppEnum) {
    if (!ppEnum) return E_POINTER;
    auto* pInfo = new (std::nothrow) CPinyinDisplayAttributeInfo(&m_settings);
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
        *ppInfo = new (std::nothrow) CPinyinDisplayAttributeInfo(&m_settings);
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
        m_candidateWin.m_hasTsfCaretPos = false;
        m_candidateWin.m_hasPreCompCaretPos = false;
        hideCandidateWindow();
        return;
    }

    // 切中文：只进入中文输入状态，不创建/显示候选窗。
    m_engine.clear();
    m_pendingStripQuote = false;
    m_candidateWin.m_hasTsfCaretPos = false;
    m_candidateWin.m_hasPreCompCaretPos = false;
    hideCandidateWindow();
}

void CPinyinTextService::initializeConversionCompartment() {
    DWORD flags = 0;
    if (readConversionFlags(&flags)) {
        m_chineseModeCache = (flags & TF_CONVERSIONMODE_NATIVE) != 0;
        m_fullShapeModeCache = (flags & TF_CONVERSIONMODE_FULLSHAPE) != 0;
        return;
    }

    // 舱室尚未初始化时，以中文模式建立 TSF 状态。
    m_chineseModeCache = true;
    HRESULT hr = writeChineseModeToCompartment(true);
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
                            ITfDocumentMgr* pDocMgr = nullptr;
                            if (SUCCEEDED(m_pThreadMgr->GetFocus(&pDocMgr)) && pDocMgr) {
                                ITfContext* pCtx = nullptr;
                                if (SUCCEEDED(pDocMgr->GetTop(&pCtx)) && pCtx) {
                                    HRESULT hrSession = S_OK;
                                    pCtx->RequestEditSession(m_clientId,
                                        new CPinyinEditSession(this),
                                        TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hrSession);
                                    pCtx->Release();
                                }
                                pDocMgr->Release();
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
void CPinyinTextService::startComposition(ITfContext* pContext, TfEditCookie ec) {
    if (m_bComposing) return;

    // 获取当前选区
    TF_SELECTION tfSel;
    ULONG cFetched = 0;
    if (FAILED(pContext->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &tfSel, &cFetched)) || cFetched == 0) {
        return;
    }

    // ── 预组合光标捕获: 在组合文本插入前获取原始光标位置 ──
    // 此时应用程序的原生选区仍然有效, GetTextExt 返回的坐标通常更可靠。
    // Firefox 等应用在组合开始后 GetTextExt 可能返回偏移或错误的坐标,
    // 因此在文本替换前先捕获一份"干净"的位置作为高优先级候选。
    {
        ITfRange* pPreCompRange = nullptr;
        if (SUCCEEDED(tfSel.range->Clone(&pPreCompRange)) && pPreCompRange) {
            pPreCompRange->Collapse(ec, TF_ANCHOR_END);
            ITfContextView* pView = nullptr;
            if (SUCCEEDED(pContext->GetActiveView(&pView)) && pView) {
                RECT rc = {};
                BOOL fClipped = FALSE;
                if (SUCCEEDED(pView->GetTextExt(ec, pPreCompRange, &rc, &fClipped))) {
                    // 验证坐标合理性: 排除全零或明显越界的脏数据
                    if ((rc.left != 0 || rc.top != 0 || rc.right != 0 || rc.bottom != 0) &&
                        rc.left > -10000 && rc.top > -10000 &&
                        rc.left < 50000 && rc.top < 50000) {
                        m_candidateWin.m_preCompCaretPos.x = rc.left;
                        m_candidateWin.m_preCompCaretPos.y = rc.bottom;
                        m_candidateWin.m_hasPreCompCaretPos = true;
                    }
                }
                pView->Release();
            }
            pPreCompRange->Release();
        }
    }

    // StartComposition 在 ITfContextComposition 接口上
    ITfContextComposition* pCompCtx = nullptr;
    if (SUCCEEDED(pContext->QueryInterface(IID_ITfContextComposition, (void**)&pCompCtx)) && pCompCtx) {
        ITfComposition* pComp = nullptr;
        if (SUCCEEDED(pCompCtx->StartComposition(ec, tfSel.range,
                static_cast<ITfCompositionSink*>(this), &pComp)) && pComp) {
            m_pComposition = pComp;
            m_bComposing = true;

            // 将拼音缓冲区写入组合范围
            std::wstring wBuf = utf8ToWide(m_engine.displayBuffer());
            tfSel.range->SetText(ec, 0, wBuf.c_str(), (LONG)wBuf.size());

            // 将 TSF 空选区放到 InputSession 的显示光标位置。
            const LONG cursorOffset = static_cast<LONG>(std::min<size_t>(
                m_engine.displayCursorOffset(), wBuf.size()));
            ITfRange* pCaretRange = nullptr;
            if (SUCCEEDED(tfSel.range->Clone(&pCaretRange)) && pCaretRange) {
                pCaretRange->Collapse(ec, TF_ANCHOR_START);
                LONG shifted = 0;
                pCaretRange->ShiftEnd(ec, cursorOffset, &shifted, nullptr);
                TF_SELECTION caretSel;
                caretSel.range = pCaretRange;
                caretSel.style.ase = TF_AE_END;
                caretSel.style.fInterimChar = FALSE;
                pContext->SetSelection(ec, 1, &caretSel);
            }

            // TSF 标准: 用 GetTextExt 获取组合时屏幕坐标,
            // 供候选窗口定位 (解决 Firefox 等非 Win32 caret 应用的定位问题)
            // 注意: 此坐标可能不准确, getCaretPosition() 会交叉验证 Win32 光标
            ITfContextView* pView = nullptr;
            if (SUCCEEDED(pContext->GetActiveView(&pView)) && pView) {
                RECT rc = {};
                BOOL fClipped = FALSE;
                if (pCaretRange &&
                    SUCCEEDED(pView->GetTextExt(ec, pCaretRange, &rc, &fClipped))) {
                    // 验证坐标合理性
                    if ((rc.left != 0 || rc.top != 0 || rc.right != 0 || rc.bottom != 0) &&
                        rc.left > -10000 && rc.top > -10000 &&
                        rc.left < 50000 && rc.top < 50000) {
                        m_candidateWin.m_tsfCaretPos.x = rc.left;
                        m_candidateWin.m_tsfCaretPos.y = rc.bottom;
                        m_candidateWin.m_hasTsfCaretPos = true;
                    }
                }
                pView->Release();
            }
            if (pCaretRange) pCaretRange->Release();
        }
        pCompCtx->Release();
    }

    if (tfSel.range) tfSel.range->Release();
}

void CPinyinTextService::updateComposition(ITfContext* pContext, TfEditCookie ec) {
    if (!m_bComposing || !m_pComposition) {
        // 可能组合被意外终止, 重新开始
        startComposition(pContext, ec);
        return;
    }

    ITfRange* pRange = nullptr;
    if (SUCCEEDED(m_pComposition->GetRange(&pRange)) && pRange) {
        // Internal cursor movement can invalidate the pre-composition caret
        // cache. Recompute both anchor sources from the current caret range.
        m_candidateWin.m_hasTsfCaretPos = false;
        m_candidateWin.m_hasPreCompCaretPos = false;
        std::wstring wBuf = utf8ToWide(m_engine.displayBuffer());
        pRange->SetText(ec, 0, wBuf.c_str(), (LONG)wBuf.size());

        // 将 TSF 空选区放到 InputSession 的显示光标位置。
        const LONG cursorOffset = static_cast<LONG>(std::min<size_t>(
            m_engine.displayCursorOffset(), wBuf.size()));
        ITfRange* pCaretRange = nullptr;
        if (SUCCEEDED(pRange->Clone(&pCaretRange)) && pCaretRange) {
            pCaretRange->Collapse(ec, TF_ANCHOR_START);
            LONG shifted = 0;
            pCaretRange->ShiftEnd(ec, cursorOffset, &shifted, nullptr);
            TF_SELECTION tfSel;
            tfSel.range = pCaretRange;
            tfSel.style.ase = TF_AE_END;
            tfSel.style.fInterimChar = FALSE;
            pContext->SetSelection(ec, 1, &tfSel);
        }

        // TSF 标准: 用 GetTextExt 获取组合时屏幕坐标, 缓存供候选窗口定位
        // 注意: 此坐标可能不准确, getCaretPosition() 会交叉验证 Win32 光标
        ITfContextView* pView = nullptr;
        if (SUCCEEDED(pContext->GetActiveView(&pView)) && pView) {
            RECT rc = {};
            BOOL fClipped = FALSE;
            if (pCaretRange &&
                SUCCEEDED(pView->GetTextExt(ec, pCaretRange, &rc, &fClipped))) {
                // 验证坐标合理性: 排除全零或明显越界的脏数据
                if ((rc.left != 0 || rc.top != 0 || rc.right != 0 || rc.bottom != 0) &&
                    rc.left > -10000 && rc.top > -10000 &&
                    rc.left < 50000 && rc.top < 50000) {
                    m_candidateWin.m_tsfCaretPos.x = rc.left;
                    m_candidateWin.m_tsfCaretPos.y = rc.bottom;
                    m_candidateWin.m_hasTsfCaretPos = true;
                    m_candidateWin.m_preCompCaretPos = m_candidateWin.m_tsfCaretPos;
                    m_candidateWin.m_hasPreCompCaretPos = true;
                }
            }
            pView->Release();
        }

        if (pCaretRange) pCaretRange->Release();
        pRange->Release();
    }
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
    ITfRange* pCaretRange = nullptr;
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
            pCompositionRange &&
            SUCCEEDED(pCompositionRange->Clone(&pCaretRange)) && pCaretRange) {
            pCaretRange->Collapse(ec, TF_ANCHOR_START);
            LONG shifted = 0;
            const LONG cursor = static_cast<LONG>(std::min<size_t>(
                plan.remaining_cursor, remaining.size()));
            pCaretRange->ShiftEnd(ec, cursor, &shifted, nullptr);
            TF_SELECTION selection;
            selection.range = pCaretRange;
            selection.style.ase = TF_AE_END;
            selection.style.fInterimChar = FALSE;
            if (FAILED(pContext->SetSelection(ec, 1, &selection))) {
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
    if (pCaretRange) pCaretRange->Release();
    if (pCompositionRange) pCompositionRange->Release();
    if (pNewComposition) pNewComposition->Release();
    if (pSuffixRange) pSuffixRange->Release();
    if (pRollbackRange) pRollbackRange->Release();
    if (pOldRange) pOldRange->Release();
    pCompCtx->Release();

    if (succeeded) {
        m_candidateWin.m_hasTsfCaretPos = false;
        m_candidateWin.m_hasPreCompCaretPos = false;
    } else {
        m_internalCompositionTransition = false;
    }
    return succeeded;
}

bool CPinyinTextService::commitChinesePunctuation(DWORD vk, bool shift) {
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
            committed = commitComposition(committedWord + punctuation);
        } else {
            // Invalid/partial pinyin can have a buffer without candidates. Commit the
            // raw buffer together with the punctuation and clear it so the next key
            // cannot mutate an already-ended composition.
            const std::wstring raw = utf8ToWide(m_engine.rawInput());
            m_engine.clear();
            m_candidateNavigationActive = false;
            m_pendingStripQuote = false;
            hideCandidateWindow();
            committed = commitComposition(raw + punctuation);
        }
    } else {
        committed = commitComposition(punctuation);
    }

    if (committed) {
        if (choice.toggleDoubleQuote) m_nextDoubleQuoteOpen = !m_nextDoubleQuoteOpen;
        if (choice.toggleSingleQuote) m_nextSingleQuoteOpen = !m_nextSingleQuoteOpen;
    }
    return true;
}

bool CPinyinTextService::commitRawInputBuffer() {
    if (!m_engine.hasInput()) return true;

    // 原样提交输入缓冲，不做拼音候选、繁简转换或标点转换。
    const std::wstring rawText = utf8ToWide(m_engine.rawInput());
    // Shift 处理发生在 keystroke 阶段，允许同步 edit session，确保原始文本先于后续按键上屏。
    const bool committed = commitComposition(rawText, true);
    if (!committed) {
        OutputDebugStringA("[PinyinIME] Raw input commit failed; buffer retained\n");
        return false;
    }

    m_engine.clear();
    m_candidateNavigationActive = false;
    m_pendingStripQuote = false;
    m_candidateWin.m_hasTsfCaretPos = false;
    m_candidateWin.m_hasPreCompCaretPos = false;
    hideCandidateWindow();
    return true;
}

bool CPinyinTextService::commitComposition(const std::wstring& text, bool synchronous) {
    m_pendingCommit = text;
    m_pendingAction = ACT_COMMIT;
    // 清除 TSF 光标位置缓存
    m_candidateWin.m_hasTsfCaretPos = false;
    m_candidateWin.m_hasPreCompCaretPos = false;

    bool completed = false;
    ITfDocumentMgr* pDocMgr = nullptr;
    if (SUCCEEDED(m_pThreadMgr->GetFocus(&pDocMgr)) && pDocMgr) {
        ITfContext* pContext = nullptr;
        if (SUCCEEDED(pDocMgr->GetTop(&pContext)) && pContext) {
            HRESULT hrSession = S_OK;
            const DWORD flags = synchronous
                ? (TF_ES_SYNC | TF_ES_READWRITE)
                : (TF_ES_ASYNCDONTCARE | TF_ES_READWRITE);
            const HRESULT hrRequest = pContext->RequestEditSession(m_clientId,
                new CPinyinEditSession(this), flags, &hrSession);

            completed = SUCCEEDED(hrRequest) && SUCCEEDED(hrSession);
            if (synchronous && hrSession == TF_S_ASYNC) {
                completed = false;
            }
            pContext->Release();
        }
        pDocMgr->Release();
    }

    if (!completed) {
        if (m_pendingAction == ACT_COMMIT) {
            m_pendingAction = ACT_NONE;
        }
        m_pendingCommit.clear();
    }
    return completed;
}

void CPinyinTextService::cancelComposition() {
    m_pendingCommit = L"";
    m_pendingAction = ACT_CANCEL;
    // 清除 TSF 光标位置缓存
    m_candidateWin.m_hasTsfCaretPos = false;
    m_candidateWin.m_hasPreCompCaretPos = false;

    ITfDocumentMgr* pDocMgr2 = nullptr;
    if (SUCCEEDED(m_pThreadMgr->GetFocus(&pDocMgr2)) && pDocMgr2) {
        ITfContext* pContext2 = nullptr;
        if (SUCCEEDED(pDocMgr2->GetTop(&pContext2)) && pContext2) {
            HRESULT hrSession2 = S_OK;
            pContext2->RequestEditSession(m_clientId,
                new CPinyinEditSession(this),
                TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hrSession2);
            pContext2->Release();
        }
        pDocMgr2->Release();
    }
}

// ==================== ITfEditSession (在 text_service.h 中声明) ====================
CPinyinEditSession::CPinyinEditSession(CPinyinTextService* pService)
    : m_cRef(1), m_pService(pService), m_requestedAction(0),
      m_partialPlan() {
    if (m_pService) {
        m_requestedAction = static_cast<int>(m_pService->m_pendingAction);
        m_partialPlan = m_pService->m_pendingPartialCommit;
    }
}

STDMETHODIMP CPinyinEditSession::DoEditSession(TfEditCookie ec) {
    if (!m_pService) return E_FAIL;

    CPinyinTextService* svc = m_pService;

    // 获取当前聚焦的上下文 (标准 TSF 模式: 在 edit session 内通过 thread manager 获取)
    ITfDocumentMgr* pDocMgr = nullptr;
    ITfContext* pContext = nullptr;
    if (SUCCEEDED(svc->m_pThreadMgr->GetFocus(&pDocMgr)) && pDocMgr) {
        pDocMgr->GetTop(&pContext);
        pDocMgr->Release();
    }

    // 处理 COMMIT / CANCEL
    if (svc->m_pendingAction == CPinyinTextService::ACT_COMMIT ||
        svc->m_pendingAction == CPinyinTextService::ACT_CANCEL) {
        if (svc->m_bComposing && svc->m_pComposition) {
            ITfRange* pRange = nullptr;
            if (SUCCEEDED(svc->m_pComposition->GetRange(&pRange)) && pRange) {
                if (!svc->m_pendingCommit.empty()) {
                    pRange->SetText(ec, 0,
                        svc->m_pendingCommit.c_str(),
                        (LONG)svc->m_pendingCommit.size());
                    pRange->Collapse(ec, TF_ANCHOR_END);
                    TF_SELECTION tfSel;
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
        } else if (!svc->m_pendingCommit.empty()) {
            // 无活动组合时直接插入文本 (中文标点、全角符号等)
            TF_SELECTION tfSel;
            ULONG cFetched = 0;
            if (pContext && SUCCEEDED(pContext->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &tfSel, &cFetched)) && cFetched > 0) {
                tfSel.range->SetText(ec, 0, svc->m_pendingCommit.c_str(), (LONG)svc->m_pendingCommit.size());
                tfSel.range->Collapse(ec, TF_ANCHOR_END);
                pContext->SetSelection(ec, 1, &tfSel);
                tfSel.range->Release();
            }
        }
        svc->m_pendingCommit.clear();
    }

    // 处理 PARTIAL_COMMIT 必须保持单个 read-write edit session。
    bool partialCommitHandled = false;
    if (m_requestedAction == CPinyinTextService::ACT_PARTIAL_COMMIT) {
        if (pContext) {
            partialCommitHandled = svc->performPartialCommit(pContext, ec, m_partialPlan);
            if (partialCommitHandled) {
                svc->updateComposition(pContext, ec);
                svc->showCandidateWindow();
            }
        }
    }

    // 处理 START / UPDATE composition (使用 edit session 内获取的 context)
    if (!partialCommitHandled && m_requestedAction == CPinyinTextService::ACT_START) {
        if (pContext) {
            svc->startComposition(pContext, ec);
            // startComposition 捕获了准确的 TSF 光标位置, 重新定位候选窗口
            svc->showCandidateWindow();
        }
    } else if (!partialCommitHandled && m_requestedAction == CPinyinTextService::ACT_UPDATE) {
        if (pContext) {
            svc->updateComposition(pContext, ec);
            // updateComposition 刷新了 TSF 光标位置缓存, 重新定位候选窗口
            svc->showCandidateWindow();
        }
    }

    // 清理 context
    if (pContext) pContext->Release();

    if (svc->m_pendingAction == static_cast<CPinyinTextService::PendingAction>(m_requestedAction)) {
        svc->m_pendingAction = CPinyinTextService::ACT_NONE;
        if (m_requestedAction == CPinyinTextService::ACT_PARTIAL_COMMIT &&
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

void CPinyinTextService::showCandidateWindow() {
    if (!m_candidateWin.m_hwnd) return;
    m_candidateWin.show(m_engine.getPageCandidates());
}

void CPinyinTextService::hideCandidateWindow() {
    if (m_candidateWin.m_hwnd) {
        m_candidateWin.hide();
    }
}

void CPinyinTextService::requestCompositionUpdate(ITfContext* pContext) {
    if (!m_bComposing || !pContext) return;
    HRESULT hrSession = S_OK;
    m_pendingAction = ACT_UPDATE;
    pContext->RequestEditSession(m_clientId,
        new CPinyinEditSession(this),
        TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hrSession);
}

void CPinyinTextService::appendInputCharacter(
    char ch, bool preserveCase, ITfContext* pContext) {
    m_candidateNavigationActive = false;
    if (preserveCase) {
        m_engine.addVModeChar(ch);
    } else {
        m_engine.addChar(ch);
    }
    showCandidateWindow();

    if (!pContext) return;
    ITfDocumentMgr* pDocMgr = nullptr;
    if (SUCCEEDED(m_pThreadMgr->GetFocus(&pDocMgr)) && pDocMgr) {
        ITfContext* pCtx = nullptr;
        if (SUCCEEDED(pDocMgr->GetTop(&pCtx)) && pCtx) {
            HRESULT hrSession = S_OK;
            m_pendingAction = m_bComposing ? ACT_UPDATE : ACT_START;
            pCtx->RequestEditSession(m_clientId,
                    new CPinyinEditSession(this),
                    TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hrSession);
            pCtx->Release();
        }
        pDocMgr->Release();
    }
}

bool CPinyinTextService::requestPartialCommit(const CommitPlan& plan) {
    if (!m_bComposing || !m_pComposition) return false;

    ITfDocumentMgr* pDocMgr = nullptr;
    if (FAILED(m_pThreadMgr->GetFocus(&pDocMgr)) || !pDocMgr) return false;
    ITfContext* pContext = nullptr;
    if (FAILED(pDocMgr->GetTop(&pContext)) || !pContext) {
        pDocMgr->Release();
        return false;
    }

    m_pendingPartialCommit = plan;
    m_pendingAction = ACT_PARTIAL_COMMIT;
    HRESULT hrSession = S_OK;
    const HRESULT hrRequest = pContext->RequestEditSession(
        m_clientId,
        new CPinyinEditSession(this),
        TF_ES_ASYNCDONTCARE | TF_ES_READWRITE,
        &hrSession);
    pContext->Release();
    pDocMgr->Release();
    return SUCCEEDED(hrRequest);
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
