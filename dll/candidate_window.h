// dll/candidate_window.h — CandidateWindow (从 main.cpp 提取, 适配 DLL)
// GDI+ 候选词弹出窗口, 放在独立线程中运行
#pragma once
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <oleacc.h>
#include <UIAutomationClient.h>
#include <cmath>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <vector>
#include <cstring>
#include "../shared/pinyin_settings.h"
#include "../shared/theme_utils.h"
#include "../shared/dpi_helper.h"
#include "../shared/candidate_renderer.h"
#include "candidate_meta.h"
#include "../shared/utf_utils.h"
#include "../shared/ime_ipc.h"
#include "pinyin_engine.h"
#include "window_class_utils.h"
#include "candidate_position.h"
#include "tsf_trace.h"

extern HINSTANCE g_hDllInst;
extern PinyinEngine* g_pSharedEngine;  // 指向 CPinyinTextService::m_engine

inline UINT candidateSettingsChangedMessageId() {
    static const UINT id = RegisterWindowMessageW(PinyinIME_MSG_SETTINGS_CHANGED);
    return id;
}

class CandidateWindow {
public:
    static constexpr wchar_t kWindowClassName[] = L"PinyinIMECandidateDLL";
    static constexpr UINT_PTR kThemeRefreshTimerId = 0x544D5246; // 'TMRF'
    HWND m_hwnd = nullptr;
    HINSTANCE m_instance = nullptr;
    bool m_visible = false;
    RECT m_settingsBtnRect = {};
    bool m_trackingMouse = false;
    bool m_gearHovered = false;
    int m_hoverIndex = -1;
    int m_surfacePadding = 0;
    std::function<void(int)> m_onCandidateClick;
    std::function<void()> m_onThemeChanged;
    std::function<void()> m_onSettingsChanged;
    std::function<std::wstring(const std::wstring&)> m_convertForDisplay;
    ULONGLONG m_themeRefreshDeadline = 0;
    int m_selectedIndex = 0;  // 当前选中的候选词索引 (相对当前页)
    int m_surfaceWidth = 0;
    int m_surfaceHeight = 0;
    HDC m_surfaceDc = nullptr;
    HBITMAP m_surfaceBitmap = nullptr;
    HGDIOBJ m_surfaceOldBitmap = nullptr;
    void* m_surfaceBits = nullptr;
    POINT m_anchor = {0, 0};
    POINT m_frameOrigin = {0, 0};
    RECT m_workArea = {};
    bool m_anchorValid = false;
    float m_dpiScale = 1.0f;
    PinyinEngine* m_pEngine = nullptr;
    PinyinSettings* m_pSettings = nullptr;
    PinyinSettings m_resolvedSettings;
    CandidateRenderOptions m_renderOptions;
    CandidateRenderLayout m_renderLayout;
    // TSF 光标锚点。组合中的最后一个有效位置和组合前位置分开保存；
    // GetTextExt 暂时返回 TS_E_NOLAYOUT / {0,0,0,0} 时保留旧值，绝不
    // 用整个窗口底部或主屏左下角冒充光标位置。
    candidate_position::AnchorCache m_tsfAnchors;
    HWND m_viewHwnd = nullptr;
    HWND m_lastForegroundWindow = nullptr;

    using CreateWindowInBandFn = HWND (WINAPI*)(
        DWORD, ATOM, LPCWSTR, DWORD, int, int, int, int,
        HWND, HMENU, HINSTANCE, LPVOID, DWORD);
    using GetWindowBandFn = BOOL (WINAPI*)(HWND, DWORD*);

    inline static std::mutex s_windowClassMutex;
    inline static ATOM s_windowClassAtom = 0;
    ATOM m_classAtom = 0;
    bool m_bandWindow = false;

    COLORREF getBgColor()     { return m_resolvedSettings.bgColor; }
    COLORREF getBorderColor() { return m_resolvedSettings.borderColor; }
    COLORREF getTextColor()   { return m_resolvedSettings.textColor; }
    COLORREF getIndexColor()  { return m_resolvedSettings.indexColor; }
    COLORREF getInputColor()  { return m_resolvedSettings.inputColor; }

    PinyinEngine* activeEngine() const {
        return m_pEngine ? m_pEngine : g_pSharedEngine;
    }

    void setViewWindow(HWND hwnd) {
        m_viewHwnd = (hwnd && IsWindow(hwnd)) ? hwnd : nullptr;
    }

    void clearCaretAnchors() {
        m_tsfAnchors.Clear();
        m_viewHwnd = nullptr;
        m_anchorValid = false;
    }

    // Used by the IMM32 compatibility front-end when the host supplied a
    // CFS_POINT/CFS_RECT composition position. This survives the foreground
    // window change check below because it is explicitly associated with the
    // current foreground window.
    void setExplicitAnchor(POINT pt) {
        if (!candidate_position::IsPointOnDisplay(pt)) return;
        m_tsfAnchors.Clear();
        m_viewHwnd = nullptr;
        m_anchor = pt;
        m_anchorValid = true;
        m_lastForegroundWindow = GetForegroundWindow();
    }

    bool recordTsfCaretRect(const RECT& rc, bool preComposition) {
        if (!candidate_position::IsUsableTextExtRect(rc)) return false;
        const POINT pt = candidate_position::AnchorPointFromRect(rc);
        if (!candidate_position::IsPointOnDisplay(pt)) return false;
        const bool recorded = preComposition
            ? m_tsfAnchors.RecordPreCompositionRect(rc)
            : m_tsfAnchors.RecordCompositionRect(rc);
        if (recorded) m_lastForegroundWindow = GetForegroundWindow();
        return recorded;
    }

    ~CandidateWindow() { destroy(); }

    static bool SameProcessWindow(HWND hwnd) {
        if (!hwnd || !IsWindow(hwnd)) return false;
        DWORD processId = 0;
        GetWindowThreadProcessId(hwnd, &processId);
        return processId == GetCurrentProcessId();
    }

    static bool ResolveBandApis(CreateWindowInBandFn* createInBand,
                                GetWindowBandFn* getWindowBand) {
        if (!createInBand || !getWindowBand) return false;
        *createInBand = nullptr;
        *getWindowBand = nullptr;
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (!user32) return false;
        *createInBand = reinterpret_cast<CreateWindowInBandFn>(
            reinterpret_cast<void*>(GetProcAddress(user32, "CreateWindowInBand")));
        *getWindowBand = reinterpret_cast<GetWindowBandFn>(
            reinterpret_cast<void*>(GetProcAddress(user32, "GetWindowBand")));
        return *createInBand != nullptr && *getWindowBand != nullptr;
    }

    static HWND FindSearchBoxHostOwner() {
        const HWND foreground = GetForegroundWindow();
        if (SameProcessWindow(foreground)) return foreground;

        GUITHREADINFO guiThreadInfo{};
        guiThreadInfo.cbSize = sizeof(guiThreadInfo);
        if (GetGUIThreadInfo(GetCurrentThreadId(), &guiThreadInfo)) {
            HWND focused = guiThreadInfo.hwndFocus ? guiThreadInfo.hwndFocus
                                                   : guiThreadInfo.hwndActive;
            HWND root = focused ? GetAncestor(focused, GA_ROOT) : nullptr;
            if (SameProcessWindow(root)) return root;
        }
        return nullptr;
    }

    HWND createNativeWindow(bool useSearchBoxBand) {
        const DWORD exStyle = WS_EX_TOPMOST | WS_EX_NOACTIVATE |
                              WS_EX_TOOLWINDOW | WS_EX_LAYERED;
        if (useSearchBoxBand && m_classAtom != 0) {
            CreateWindowInBandFn createInBand = nullptr;
            GetWindowBandFn getWindowBand = nullptr;
            if (ResolveBandApis(&createInBand, &getWindowBand)) {
                HWND owner = FindSearchBoxHostOwner();
                DWORD band = 0;
                if (owner && getWindowBand(owner, &band) && band > 1) {
                    HWND hwnd = createInBand(
                        exStyle, m_classAtom, L"", WS_POPUP,
                        0, 0, 400, 30, owner, nullptr,
                        m_instance, nullptr, band);
                    if (hwnd) {
                        m_bandWindow = true;
                        PINYIN_TSF_TRACE(
                            "CandidateWindow CreateWindowInBand band=%lu owner=%p",
                            static_cast<unsigned long>(band), owner);
                        return hwnd;
                    }
                    PINYIN_TSF_TRACE(
                        "CandidateWindow CreateWindowInBand failed band=%lu err=%lu",
                        static_cast<unsigned long>(band),
                        static_cast<unsigned long>(GetLastError()));
                }
            }
        }

        m_bandWindow = false;
        return CreateWindowExW(
            exStyle, kWindowClassName, L"", WS_POPUP,
            0, 0, 400, 30, nullptr, nullptr, m_instance, nullptr);
    }

    void create(HINSTANCE hInst, bool useSearchBoxBand = false) {
        m_instance = hInst;

        // 获取主显示器 DPI 缩放比例
        HDC hdcScreen = GetDC(nullptr);
        int dpi = hdcScreen ? GetDeviceCaps(hdcScreen, LOGPIXELSY) : 96;
        if (hdcScreen) ReleaseDC(nullptr, hdcScreen);
        m_dpiScale = dpi / 96.0f;

        {
            std::lock_guard<std::mutex> lock(s_windowClassMutex);
            ATOM atom = 0;
            if (!RegisterModuleWindowClass(
                    hInst, kWindowClassName, wndProc, 0,
                    LoadCursorW(nullptr, IDC_ARROW), nullptr, &atom)) {
                m_instance = nullptr;
                return;
            }
            if (atom != 0) s_windowClassAtom = atom;
            else atom = s_windowClassAtom;
            m_classAtom = atom;
        }

        const DPI_AWARENESS_CONTEXT previousDpiContext =
            DpiHelper::SetThreadDpiAwarenessContextCompat(
                DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        m_hwnd = createNativeWindow(useSearchBoxBand);
        if (previousDpiContext) {
            DpiHelper::SetThreadDpiAwarenessContextCompat(previousDpiContext);
        }
        if (!m_hwnd) {
            if (UnregisterModuleWindowClass(m_instance, kWindowClassName)) {
                std::lock_guard<std::mutex> lock(s_windowClassMutex);
                s_windowClassAtom = 0;
            }
            m_classAtom = 0;
            m_bandWindow = false;
            m_instance = nullptr;
            return;
        }

        const UINT windowDpi = DpiHelper::GetDpiForWindowCompat(m_hwnd);
        if (windowDpi) m_dpiScale = windowDpi / 96.0f;
        SetWindowLongPtrW(m_hwnd, GWLP_USERDATA, (LONG_PTR)this);
        const UINT settingsChangedMsg = candidateSettingsChangedMessageId();
        if (settingsChangedMsg) {
            ChangeWindowMessageFilterEx(m_hwnd, settingsChangedMsg,
                                        MSGFLT_ALLOW, nullptr);
        }
    }

    void releaseSurface() {
        if (m_surfaceDc && m_surfaceOldBitmap) {
            SelectObject(m_surfaceDc, m_surfaceOldBitmap);
        }
        if (m_surfaceBitmap) DeleteObject(m_surfaceBitmap);
        if (m_surfaceDc) DeleteDC(m_surfaceDc);
        m_surfaceDc = nullptr;
        m_surfaceBitmap = nullptr;
        m_surfaceOldBitmap = nullptr;
        m_surfaceBits = nullptr;
        m_surfaceWidth = 0;
        m_surfaceHeight = 0;
    }

    void destroy() {
        if (m_hwnd) {
            KillTimer(m_hwnd, kThemeRefreshTimerId);
        }
        m_themeRefreshDeadline = 0;
        releaseSurface();
        if (m_hwnd) {
            if (IsWindow(m_hwnd)) DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
        }
        if (m_instance) {
            if (UnregisterModuleWindowClass(m_instance, kWindowClassName)) {
                std::lock_guard<std::mutex> lock(s_windowClassMutex);
                s_windowClassAtom = 0;
            }
            m_instance = nullptr;
        }
        m_classAtom = 0;
        m_bandWindow = false;
        m_onCandidateClick = nullptr;
        m_visible = false;
        m_settingsBtnRect = {};
        m_gearHovered = false;
        m_hoverIndex = -1;
        m_surfacePadding = 0;
        m_tsfAnchors.Clear();
        m_viewHwnd = nullptr;
        m_anchorValid = false;
    }

    bool ensureSurface(int width, int height) {
        if (width <= 0 || height <= 0) return false;
        if (m_surfaceDc && width == m_surfaceWidth && height == m_surfaceHeight &&
            m_surfaceBits) return true;

        releaseSurface();
        HDC screen = GetDC(nullptr);
        if (!screen) return false;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        m_surfaceDc = CreateCompatibleDC(screen);
        m_surfaceBitmap = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS,
                                           &m_surfaceBits, nullptr, 0);
        ReleaseDC(nullptr, screen);
        if (!m_surfaceDc || !m_surfaceBitmap || !m_surfaceBits) {
            releaseSurface();
            return false;
        }
        m_surfaceOldBitmap = SelectObject(m_surfaceDc, m_surfaceBitmap);
        m_surfaceWidth = width;
        m_surfaceHeight = height;
        return true;
    }

    bool tryGetUiaCaretPosition(POINT* out) {
        if (!out) return false;
        IUIAutomation* pUIA = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr,
                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pUIA))) || !pUIA) {
            return false;
        }

        bool found = false;
        POINT caretPt{};
        IUIAutomationElement* pFocused = nullptr;
        if (SUCCEEDED(pUIA->GetFocusedElement(&pFocused)) && pFocused) {
            IUIAutomationTextPattern2* pText2 = nullptr;
            if (SUCCEEDED(pFocused->GetCurrentPatternAs(
                    UIA_TextPattern2Id, IID_PPV_ARGS(&pText2))) && pText2) {
                BOOL isActive = FALSE;
                IUIAutomationTextRange* pCaret = nullptr;
                if (SUCCEEDED(pText2->GetCaretRange(&isActive, &pCaret)) &&
                    pCaret) {
                    if (isActive) {
                        SAFEARRAY* pRectArray = nullptr;
                        if (SUCCEEDED(pCaret->GetBoundingRectangles(&pRectArray)) &&
                            pRectArray) {
                            double* pData = nullptr;
                            if (SUCCEEDED(SafeArrayAccessData(
                                    pRectArray, reinterpret_cast<void**>(&pData)))) {
                                LONG lb = 0;
                                LONG ub = -1;
                                if (SUCCEEDED(SafeArrayGetLBound(pRectArray, 1, &lb)) &&
                                    SUCCEEDED(SafeArrayGetUBound(pRectArray, 1, &ub)) &&
                                    ub >= lb + 3) {
                                    const double left = pData[0];
                                    const double top = pData[1];
                                    const double width = pData[2];
                                    const double height = pData[3];
                                    const double right = left + width;
                                    const double bottom = top + height;
                                    const double kMin =
                                        static_cast<double>(std::numeric_limits<LONG>::min());
                                    const double kMax =
                                        static_cast<double>(std::numeric_limits<LONG>::max());
                                    if (std::isfinite(left) && std::isfinite(top) &&
                                        std::isfinite(width) && std::isfinite(height) &&
                                        width >= 0.0 && height > 0.0 &&
                                        left >= kMin && left <= kMax &&
                                        top >= kMin && top <= kMax &&
                                        right >= kMin && right <= kMax &&
                                        bottom >= kMin && bottom <= kMax) {
                                        const RECT rc{
                                            static_cast<LONG>(left),
                                            static_cast<LONG>(top),
                                            static_cast<LONG>(right),
                                            static_cast<LONG>(bottom)};
                                        const POINT candidate =
                                            candidate_position::AnchorPointFromRect(rc);
                                        if (candidate_position::IsUsableTextExtRect(rc) &&
                                            candidate_position::IsPointOnDisplay(candidate)) {
                                            caretPt = candidate;
                                            found = true;
                                        }
                                    }
                                }
                                SafeArrayUnaccessData(pRectArray);
                            }
                            SafeArrayDestroy(pRectArray);
                        }
                    }
                    pCaret->Release();
                }
                pText2->Release();
            }
            pFocused->Release();
        }
        pUIA->Release();
        if (found) *out = caretPt;
        return found;
    }

    bool tryGetCaretPosition(POINT* out) {
        if (!out) return false;

        // TSF GetTextExt is the authoritative source. Prefer the latest
        // composition anchor; if the latest measurement is unavailable, the
        // pre-composition anchor is a safer fallback than a window rectangle.
        POINT pt{};
        if (m_tsfAnchors.TryComposition(&pt) &&
            candidate_position::IsPointOnDisplay(pt)) {
            *out = pt;
            return true;
        }
        if (m_tsfAnchors.TryPreComposition(&pt) &&
            candidate_position::IsPointOnDisplay(pt)) {
            *out = pt;
            return true;
        }

        const HWND expectedView =
            (m_viewHwnd && IsWindow(m_viewHwnd)) ? m_viewHwnd : nullptr;
        auto belongsToView = [expectedView](HWND hwnd) -> bool {
            if (!hwnd || !IsWindow(hwnd)) return false;
            if (!expectedView) return true;
            if (hwnd == expectedView) return true;
            HWND caretRoot = GetAncestor(hwnd, GA_ROOT);
            HWND viewRoot = GetAncestor(expectedView, GA_ROOT);
            return caretRoot && viewRoot && caretRoot == viewRoot;
        };
        auto tryGuiThread = [&](DWORD threadId, POINT* guiOut) -> bool {
            GUITHREADINFO gti{};
            gti.cbSize = sizeof(gti);
            if (!GetGUIThreadInfo(threadId, &gti)) return false;
            if (!gti.hwndCaret || !IsWindow(gti.hwndCaret) ||
                !IsWindowVisible(gti.hwndCaret) ||
                !belongsToView(gti.hwndCaret) ||
                !candidate_position::IsUsableCaretRect(gti.rcCaret)) {
                return false;
            }
            POINT caretPt{gti.rcCaret.left, gti.rcCaret.bottom};
            if (!ClientToScreen(gti.hwndCaret, &caretPt) ||
                !candidate_position::IsPointOnDisplay(caretPt)) {
                return false;
            }
            *guiOut = caretPt;
            return true;
        };

        // Win32 caret is only a lower-priority fallback. Never use it to
        // overrule a fresh TSF measurement or a maximized focus window edge.
        if (tryGuiThread(GetCurrentThreadId(), &pt)) {
            *out = pt;
            return true;
        }
        if (HWND foreground = GetForegroundWindow()) {
            const DWORD foregroundThread =
                GetWindowThreadProcessId(foreground, nullptr);
            if (foregroundThread && foregroundThread != GetCurrentThreadId() &&
                tryGuiThread(foregroundThread, &pt)) {
                *out = pt;
                return true;
            }
        }

        // UI Automation caret range for modern text controls. The focused
        // element's whole bounding rectangle is deliberately not used: for a
        // maximized window its bottom edge is the screen's bottom-left corner.
        return tryGetUiaCaretPosition(out);
    }

    // Last-resort anchor for legacy TSF/CUAS hosts whose context view has no
    // HWND, no layout, no Win32 caret and no UIA caret (for example old QQ
    // windowless chat controls). Prefer the last known caret, then the mouse
    // cursor (the user normally just clicked the input), then a safe interior
    // point of the foreground client area. Never return an invented corner.
    bool tryGetFallbackAnchor(POINT* out) {
        if (!out) return false;

        candidate_position::FallbackAnchorInput input;
        const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (vw > 0 && vh > 0) {
            input.hasDisplayBounds = true;
            input.displayBounds = RECT{vx, vy, vx + vw, vy + vh};
        }

        POINT last{};
        if (m_anchorValid && candidate_position::IsPointOnDisplay(m_anchor)) {
            last = m_anchor;
            input.hasLastValidAnchor = true;
            input.lastValidAnchor = last;
        } else if (m_tsfAnchors.TryComposition(&last) &&
                   candidate_position::IsPointOnDisplay(last)) {
            input.hasLastValidAnchor = true;
            input.lastValidAnchor = last;
        } else if (m_tsfAnchors.TryPreComposition(&last) &&
                   candidate_position::IsPointOnDisplay(last)) {
            input.hasLastValidAnchor = true;
            input.lastValidAnchor = last;
        }

        POINT cursor{};
        if (GetCursorPos(&cursor)) {
            input.hasMouseCursor = true;
            input.mouseCursor = cursor;
        }

        if (HWND foreground = GetForegroundWindow()) {
            RECT client{};
            if (GetClientRect(foreground, &client)) {
                POINT topLeft{client.left, client.top};
                POINT bottomRight{client.right, client.bottom};
                if (ClientToScreen(foreground, &topLeft) &&
                    ClientToScreen(foreground, &bottomRight)) {
                    input.hasForegroundClientRect = true;
                    input.foregroundClientRect =
                        RECT{topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
                }
            }
        }

        return candidate_position::SelectFallbackAnchor(input, out);
    }

    // Degraded typing must not repaint the stale candidate page (that would
    // repeat OpenCC/formatting work). Still keep the old window physically
    // attached to the moving TSF caret.
    void followCaret() {
        if (!m_hwnd || !m_visible || m_surfaceWidth <= 0 || m_surfaceHeight <= 0) {
            return;
        }
        POINT caretPt{};
        if (!tryGetCaretPosition(&caretPt) || !updateMonitorBounds(caretPt)) {
            return;
        }
        const int caretGap = std::max(1, DpiHelper::Scale(5, m_renderOptions.dpi));
        POINT frameOrigin{m_anchor.x, m_anchor.y + caretGap};
        if (frameOrigin.x + m_renderLayout.width > m_workArea.right) {
            frameOrigin.x = m_workArea.right - m_renderLayout.width;
        }
        if (frameOrigin.x < m_workArea.left) frameOrigin.x = m_workArea.left;
        if (frameOrigin.y + m_renderLayout.height > m_workArea.bottom) {
            frameOrigin.y = m_anchor.y - m_renderLayout.height - caretGap;
        }
        if (frameOrigin.y < m_workArea.top) frameOrigin.y = m_workArea.top;
        m_frameOrigin = frameOrigin;
        POINT destination{frameOrigin.x - m_surfacePadding,
                          frameOrigin.y - m_surfacePadding};
        SetWindowPos(m_hwnd, nullptr, destination.x, destination.y, 0, 0,
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
    }

    CandidateRenderOptions makeRenderOptions(
        const std::vector<CandidateMeta>& candidates) {
        CandidateRenderOptions options;
        if (m_pSettings) {
            m_resolvedSettings = pinyin_theme::ResolveCandidateSettings(*m_pSettings);
            options.settings = &m_resolvedSettings;
        }
        options.dpi = static_cast<UINT>(m_dpiScale * 96.0f + 0.5f);
        options.selectedIndex = m_selectedIndex;
        options.includeComposition = false;
        options.showGear = m_pSettings ? m_pSettings->showSettingsGear : true;
        options.gearHovered = m_gearHovered;
        options.hoveredIndex = m_hoverIndex;
        options.candidates.reserve(candidates.size());
        for (const auto& entry : candidates) {
            const std::wstring sourceText = utf8ToWide(entry.text);
            std::wstring text = sourceText;
            if (m_convertForDisplay) text = m_convertForDisplay(text);
            options.candidates.push_back(std::move(text));
        }
        return options;
    }

    bool updateMonitorBounds(POINT pt) {
        if (!candidate_position::IsPointOnDisplay(pt)) return false;
        HMONITOR monitor = MonitorFromPoint(pt, MONITOR_DEFAULTTONULL);
        if (!monitor) return false;
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(monitor, &info)) return false;
        m_anchor = pt;
        m_dpiScale = DpiHelper::GetDpiForPoint(pt) / 96.0f;
        m_workArea = info.rcWork;
        m_anchorValid = true;
        return true;
    }

    bool updateLayeredWindow(bool reposition) {
        if (!m_hwnd) return false;
        m_renderOptions.dpi = static_cast<UINT>(m_dpiScale * 96.0f + 0.5f);
        m_renderOptions.gearHovered = m_gearHovered;
        m_renderOptions.hoveredIndex = m_hoverIndex;

        HDC measureDc = GetDC(m_hwnd);
        if (!measureDc) return false;
        const CandidateRenderLayout layout = MeasureCandidateWindow(measureDc, m_renderOptions);
        ReleaseDC(m_hwnd, measureDc);
        if (layout.width <= 0 || layout.height <= 0) return false;

        const UINT dpi = m_renderOptions.dpi;
        const int padding = std::max(1, DpiHelper::Scale(6, dpi));
        const int surfaceW = layout.width + padding * 2;
        const int surfaceH = layout.height + padding * 2;
        if (!ensureSurface(surfaceW, surfaceH)) return false;

        std::memset(m_surfaceBits, 0,
                    static_cast<size_t>(surfaceW) * static_cast<size_t>(surfaceH) * 4);
        {
            Gdiplus::Bitmap bitmap(surfaceW, surfaceH, surfaceW * 4,
                                   PixelFormat32bppPARGB,
                                   static_cast<BYTE*>(m_surfaceBits));
            if (bitmap.GetLastStatus() != Gdiplus::Ok) return false;
            Gdiplus::Graphics graphics(&bitmap);
            graphics.Clear(Gdiplus::Color(0, 0, 0, 0));
            DrawCandidateWindow(graphics, POINT{padding, padding}, m_renderOptions,
                                layout, true);
            graphics.Flush();
        }

        POINT frameOrigin{m_frameOrigin.x, m_frameOrigin.y};
        if (reposition) {
            const int caretGap = std::max(1, DpiHelper::Scale(5, dpi));
            frameOrigin.x = m_anchor.x;
            frameOrigin.y = m_anchor.y + caretGap;
            if (frameOrigin.x + layout.width > m_workArea.right)
                frameOrigin.x = m_workArea.right - layout.width;
            if (frameOrigin.x < m_workArea.left) frameOrigin.x = m_workArea.left;
            if (frameOrigin.y + layout.height > m_workArea.bottom)
                frameOrigin.y = m_anchor.y - layout.height - caretGap;
            if (frameOrigin.y + layout.height > m_workArea.bottom)
                frameOrigin.y = m_workArea.bottom - layout.height - padding;
            if (frameOrigin.y < m_workArea.top) frameOrigin.y = m_workArea.top;
        } else {
            if (frameOrigin.x + layout.width > m_workArea.right)
                frameOrigin.x = m_workArea.right - layout.width;
            if (frameOrigin.x < m_workArea.left) frameOrigin.x = m_workArea.left;
            if (frameOrigin.y + layout.height > m_workArea.bottom)
                frameOrigin.y = m_workArea.bottom - layout.height;
            if (frameOrigin.y < m_workArea.top) frameOrigin.y = m_workArea.top;
        }

        m_frameOrigin = frameOrigin;
        m_renderLayout = layout;
        m_surfacePadding = padding;
        m_settingsBtnRect = layout.gear;
        if (m_settingsBtnRect.right || m_settingsBtnRect.bottom)
            OffsetRect(&m_settingsBtnRect, padding, padding);
        else m_settingsBtnRect = {};

        POINT destination{frameOrigin.x - padding, frameOrigin.y - padding};
        POINT source{0, 0};
        SIZE size{surfaceW, surfaceH};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        HDC screen = GetDC(nullptr);
        if (!screen) return false;
        const BOOL updated = UpdateLayeredWindow(
            m_hwnd, screen, &destination, &size, m_surfaceDc, &source, 0,
            &blend, ULW_ALPHA);
        ReleaseDC(nullptr, screen);
        if (!updated) return false;

        return true;
    }

    void refresh() {
        if (!m_hwnd || !m_visible) return;
        const int oldMaxWidth = m_renderOptions.maxWidth;
        const int oldMaxHeight = m_renderOptions.maxHeight;
        if (PinyinEngine* engine = activeEngine()) {
            m_renderOptions = makeRenderOptions(engine->getPageCandidates());
        }
        m_renderOptions.maxWidth = oldMaxWidth;
        m_renderOptions.maxHeight = oldMaxHeight;
        updateLayeredWindow(false);
    }

    void reflow() {
        if (!m_hwnd || !m_visible) return;
        POINT caretPt{};
        if (tryGetCaretPosition(&caretPt) && !updateMonitorBounds(caretPt)) return;
        if (!m_anchorValid || !candidate_position::IsPointOnDisplay(m_anchor)) return;
        PinyinEngine* engine = activeEngine();
        m_renderOptions = makeRenderOptions(
            engine ? engine->getPageCandidates() : std::vector<CandidateMeta>{});
        m_renderOptions.maxWidth =
            static_cast<int>((m_workArea.right - m_workArea.left) * 0.85f);
        m_renderOptions.maxHeight =
            static_cast<int>((m_workArea.bottom - m_workArea.top) * 0.78f);
        updateLayeredWindow(true);
    }

    void show(const std::vector<CandidateMeta>& candidates) {
        if (!m_hwnd) return;

        // A cache entry from a previous application/window is worse than no
        // anchor at all: in a fullscreen game it can place the candidate window
        // at the old desktop caret (often outside the game or behind it). Start
        // a fresh anchor pass whenever the foreground window changes.
        const HWND foreground = GetForegroundWindow();
        if (foreground != m_lastForegroundWindow) {
            m_tsfAnchors.Clear();
            m_viewHwnd = nullptr;
            m_anchorValid = false;
            m_lastForegroundWindow = foreground;
        }

        m_selectedIndex = 0;
        m_gearHovered = false;
        m_hoverIndex = -1;
        POINT caretPt{};
        if (tryGetCaretPosition(&caretPt)) {
            if (!updateMonitorBounds(caretPt)) return;
        } else if (!tryGetFallbackAnchor(&caretPt) ||
                   !updateMonitorBounds(caretPt)) {
            // No trustworthy TSF/GUI/UIA/foreground/cursor source exists.
            return;
        }

        m_renderOptions = makeRenderOptions(candidates);
        m_renderOptions.maxWidth =
            static_cast<int>((m_workArea.right - m_workArea.left) * 0.85f);
        m_renderOptions.maxHeight =
            static_cast<int>((m_workArea.bottom - m_workArea.top) * 0.78f);

        if (!updateLayeredWindow(true)) return;
        if (!m_visible) {
            m_visible = true;
            ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);
        }
        NotifyWinEvent(EVENT_OBJECT_IME_SHOW, m_hwnd, OBJID_CLIENT, CHILDID_SELF);
    }
    void hide() {
        if (m_hwnd && m_visible) {
            NotifyWinEvent(EVENT_OBJECT_IME_HIDE, m_hwnd, OBJID_CLIENT, CHILDID_SELF);
            ShowWindow(m_hwnd, SW_HIDE);
            m_visible = false;
            m_trackingMouse = false;
            m_gearHovered = false;
            m_hoverIndex = -1;
            m_settingsBtnRect = {};
        }
    }

    int candidateIndexAtPoint(POINT pt) const {
        // layout.items uses frame-relative draw coordinates. The layered window
        // client area includes shadow padding, so apply the same offset used to draw.
        for (const auto& item : m_renderLayout.items) {
            RECT hit = item.rect;
            OffsetRect(&hit, m_surfacePadding, m_surfacePadding);
            if (PtInRect(&hit, pt)) return item.index;
        }
        return -1;
    }

    RECT settingsGearRectInClient() const {
        RECT rect = m_renderLayout.gear;
        if (rect.right > rect.left && rect.bottom > rect.top) {
            OffsetRect(&rect, m_surfacePadding, m_surfacePadding);
            return rect;
        }
        return m_settingsBtnRect;
    }

    bool isCandidateOrGearHit(POINT pt) const {
        const RECT gear = settingsGearRectInClient();
        return candidateIndexAtPoint(pt) >= 0 ||
               PtInRect(&gear, pt) != FALSE;
    }

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        CandidateWindow* self = (CandidateWindow*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        const UINT settingsChangedMsg = candidateSettingsChangedMessageId();
        if (settingsChangedMsg != 0 && msg == settingsChangedMsg) {
            if (self) {
                if (self->m_onSettingsChanged) {
                    self->m_onSettingsChanged();
                } else if (self->activeEngine()) {
                    self->activeEngine()->reloadSettings();
                    self->refresh();
                }
            } else if (g_pSharedEngine) {
                g_pSharedEngine->reloadSettings();
            }
            return 0;
        }
        if (msg == WM_TIMER && self && wp == kThemeRefreshTimerId) {
            KillTimer(hwnd, kThemeRefreshTimerId);
            const ULONGLONG now = GetTickCount64();
            if (now < self->m_themeRefreshDeadline) {
                SetTimer(hwnd, kThemeRefreshTimerId,
                         static_cast<UINT>(self->m_themeRefreshDeadline - now), nullptr);
                return 0;
            }
            self->m_themeRefreshDeadline = 0;
            if (self->m_onThemeChanged) self->m_onThemeChanged();
            return 0;
        }
        if (msg == WM_ERASEBKGND) return TRUE;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            return 0;
        }
        if (msg == WM_DPICHANGED) {
            if (self) {
                self->m_dpiScale = static_cast<float>(HIWORD(wp)) / 96.0f;
                self->reflow();
            }
            return 0;
        }
        if (msg == WM_SYSCOLORCHANGE || msg == WM_THEMECHANGED ||
            msg == WM_DWMCOLORIZATIONCOLORCHANGED ||
            (msg == WM_SETTINGCHANGE && lp &&
             (wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0 ||
              wcscmp(reinterpret_cast<const wchar_t*>(lp), L"Desktop") == 0))) {
            if (self && self->m_onThemeChanged) {
                // Explorer/DWM 完成重绘后再截图，合并同一轮主题变化的多条通知。
                self->m_themeRefreshDeadline = GetTickCount64() + 400;
                KillTimer(hwnd, kThemeRefreshTimerId);
                if (SetTimer(hwnd, kThemeRefreshTimerId, 400, nullptr) == 0) {
                    self->m_onThemeChanged();
                }
            }
            return 0;
        }
        if (msg == WM_DISPLAYCHANGE) {
            if (self) self->reflow();
            return 0;
        }
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (msg == WM_NCHITTEST) {
            if (!self) return HTTRANSPARENT;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            return self->isCandidateOrGearHit(pt) ? HTCLIENT : HTTRANSPARENT;
        }
        if (msg == WM_SETCURSOR) {
            if (self) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (self->isCandidateOrGearHit(pt)) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        if (msg == WM_LBUTTONDOWN) {
            if (self) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                const RECT gear = self->settingsGearRectInClient();
                if (PtInRect(&gear, pt)) {
                    wchar_t exePath[MAX_PATH];
                    const DWORD exePathLength = GetModuleFileNameW(g_hDllInst, exePath, MAX_PATH);
                    if (exePathLength == 0 || exePathLength >= MAX_PATH) return 0;
                    std::wstring dir(exePath);
                    size_t pos = dir.find_last_of(L"\\/");
                    if (pos == std::wstring::npos) return 0;
                    dir = dir.substr(0, pos + 1);

                    // The hidden main window is the actual request target. Do not gate this on
                    // the single-instance mutex: the settings process may run elevated and the
                    // calling application may not be allowed to open its mutex.
                    HWND settingsWnd = FindWindowW(PinyinIME_MAIN_WINDOW_CLASS, nullptr);
                    if (settingsWnd) {
                        static UINT openSettingsMsg =
                            RegisterWindowMessageW(PinyinIME_MSG_OPEN_SETTINGS);
                        if (openSettingsMsg) {
                            DWORD settingsPid = 0;
                            GetWindowThreadProcessId(settingsWnd, &settingsPid);
                            if (settingsPid) AllowSetForegroundWindow(settingsPid);
                            if (PostMessageW(settingsWnd, openSettingsMsg, 0, 0)) {
                                return 0;
                            }
                            OutputDebugStringA("[PinyinIME] Failed to post open-settings message\n");
                        }
                    }

                    // Fall back to launching the settings process if there is no existing
                    // message target or the cross-integrity request was rejected.
                    std::wstring settingsExe = dir + L"PinyinIME.exe";
                    ShellExecuteW(nullptr, L"open", settingsExe.c_str(),
                                  nullptr, dir.c_str(), SW_SHOWNORMAL);
                    return 0;
                }

                const int candidateIndex = self->candidateIndexAtPoint(pt);
                if (candidateIndex >= 0 && self->m_onCandidateClick) {
                    self->m_onCandidateClick(candidateIndex);
                }
            }
            return 0;
        }
        if (msg == WM_MOUSEMOVE) {
            if (self) {
                if (!self->m_trackingMouse) {
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                    TrackMouseEvent(&tme);
                    self->m_trackingMouse = true;
                }
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                const int hoverIndex = self->candidateIndexAtPoint(pt);
                const RECT gear = self->settingsGearRectInClient();
                const bool hoveringGear = PtInRect(&gear, pt) != FALSE;
                bool changed = false;
                if (hoverIndex != self->m_hoverIndex) {
                    self->m_hoverIndex = hoverIndex;
                    changed = true;
                }
                if (hoveringGear != self->m_gearHovered) {
                    self->m_gearHovered = hoveringGear;
                    changed = true;
                }
                if (changed) self->refresh();
            }
            return 0;
        }
        if (msg == WM_MOUSELEAVE) {
            if (self) {
                self->m_trackingMouse = false;
                bool changed = false;
                if (self->m_gearHovered) {
                    self->m_gearHovered = false;
                    changed = true;
                }
                if (self->m_hoverIndex != -1) {
                    self->m_hoverIndex = -1;
                    changed = true;
                }
                if (changed) self->refresh();
            }
            return 0;
        }
        if (msg == WM_NCDESTROY) {
            if (self) {
                self->m_trackingMouse = false;
                self->m_gearHovered = false;
                self->m_hoverIndex = -1;
                if (self->m_hwnd == hwnd) self->m_hwnd = nullptr;
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

// 全局指针, 在 ActivateEx 中设置 (定义在 dll_main.cpp)
extern PinyinEngine* g_pSharedEngine;
