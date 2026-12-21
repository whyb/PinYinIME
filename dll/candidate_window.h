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
#include <functional>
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
    float m_dpiScale = 1.0f;
    PinyinEngine* m_pEngine = nullptr;
    PinyinSettings* m_pSettings = nullptr;
    PinyinSettings m_resolvedSettings;
    CandidateRenderOptions m_renderOptions;
    CandidateRenderLayout m_renderLayout;
    // TSF 标准: 在 edit session 内通过 ITfContextView::GetTextExt 拿到准确坐标,
    // 缓存后供 getCaretPosition 优先使用 (解决 Firefox 等不使用 Win32 caret 的应用)
    POINT m_tsfCaretPos = {0, 0};
    bool m_hasTsfCaretPos = false;
    // 预组合光标: 在 startComposition 插入文本前捕获的原始光标位置,
    // 此时应用程序的原生选区仍然有效, GetTextExt 返回的坐标通常更可靠
    POINT m_preCompCaretPos = {0, 0};
    bool m_hasPreCompCaretPos = false;

    COLORREF getBgColor()     { return m_resolvedSettings.bgColor; }
    COLORREF getBorderColor() { return m_resolvedSettings.borderColor; }
    COLORREF getTextColor()   { return m_resolvedSettings.textColor; }
    COLORREF getIndexColor()  { return m_resolvedSettings.indexColor; }
    COLORREF getInputColor()  { return m_resolvedSettings.inputColor; }

    PinyinEngine* activeEngine() const {
        return m_pEngine ? m_pEngine : g_pSharedEngine;
    }

    ~CandidateWindow() { destroy(); }

    void create(HINSTANCE hInst) {
        m_instance = hInst;

        // 获取主显示器 DPI 缩放比例
        HDC hdcScreen = GetDC(nullptr);
        int dpi = hdcScreen ? GetDeviceCaps(hdcScreen, LOGPIXELSY) : 96;
        if (hdcScreen) ReleaseDC(nullptr, hdcScreen);
        m_dpiScale = dpi / 96.0f;

        if (!RegisterModuleWindowClass(hInst, kWindowClassName, wndProc, 0,
                                       LoadCursorW(nullptr, IDC_ARROW), nullptr)) {
            m_instance = nullptr;
            return;
        }

        const DPI_AWARENESS_CONTEXT previousDpiContext =
            DpiHelper::SetThreadDpiAwarenessContextCompat(
                DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        m_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
            kWindowClassName, L"", WS_POPUP,
            0, 0, 400, 30, nullptr, nullptr, hInst, nullptr);
        if (previousDpiContext) {
            DpiHelper::SetThreadDpiAwarenessContextCompat(previousDpiContext);
        }
        if (!m_hwnd) {
            UnregisterModuleWindowClass(m_instance, kWindowClassName);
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
            UnregisterModuleWindowClass(m_instance, kWindowClassName);
            m_instance = nullptr;
        }
        m_onCandidateClick = nullptr;
        m_visible = false;
        m_settingsBtnRect = {};
        m_gearHovered = false;
        m_hoverIndex = -1;
        m_surfacePadding = 0;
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

    POINT getCaretPosition() {
        POINT pt = {0, 0};
        bool found = false;

        // ── 先查询 Win32 GUI 线程信息 (用于交叉验证 TSF 坐标) ──
        POINT guiCaretPt = {0, 0};
        bool hasGuiCaret = false;
        POINT guiFocusPt = {0, 0};
        bool hasGuiFocus = false;
        {
            GUITHREADINFO gti = {};
            gti.cbSize = sizeof(gti);
            if (GetGUIThreadInfo(GetCurrentThreadId(), &gti)) {
                // Win32 光标 (System Caret) — 系统管理, 在所有原生 Win32 应用中可靠
                if (gti.hwndCaret && (gti.rcCaret.right > 0 || gti.rcCaret.bottom > 0)) {
                    POINT caretPt = {gti.rcCaret.left, gti.rcCaret.bottom};
                    if (ClientToScreen(gti.hwndCaret, &caretPt)) {
                        guiCaretPt = caretPt;
                        hasGuiCaret = true;
                    }
                }
                // 焦点窗口矩形 — 较粗粒度的后备
                if (gti.hwndFocus) {
                    RECT rc;
                    if (GetWindowRect(gti.hwndFocus, &rc)) {
                        guiFocusPt.x = rc.left + 4;
                        guiFocusPt.y = rc.bottom + 4;
                        hasGuiFocus = true;
                    }
                }
            }
        }

        // 辅助: 判断两个屏幕坐标是否 "接近" (60px 阈值内认为一致)
        auto isCloseEnough = [](POINT a, POINT b) -> bool {
            return abs(a.x - b.x) < 60 && abs(a.y - b.y) < 60;
        };

        // 辅助: 判断 TSF 坐标是否看起来合理 (在屏幕范围内, 非零)
        auto isValidTsfPos = [](POINT p) -> bool {
            if (p.x == 0 && p.y == 0) return false;
            // 排除明显出界的坐标 (屏幕坐标不应为负值过大, 这里简单检查)
            if (p.x < -10000 || p.y < -10000) return false;
            if (p.x > 50000 || p.y > 50000) return false;
            return true;
        };

        // ── 方法 0: 预组合 TSF 光标 (在组合文本插入前捕获, 最接近应用原生光标) ──
        if (m_hasPreCompCaretPos && isValidTsfPos(m_preCompCaretPos)) {
            // 交叉验证: 如果 Win32 光标存在且与 TSF 坐标不一致, 优先信任 Win32 光标
            // (Firefox 等应用对 TSF GetTextExt 实现不完整, 但可能暴露了正确的 Win32 caret)
            if (hasGuiCaret && !isCloseEnough(m_preCompCaretPos, guiCaretPt)) {
                pt = guiCaretPt;
            } else {
                pt = m_preCompCaretPos;
            }
            found = true;
        }

        // ── 方法 1: TSF GetTextExt 组合时缓存 (带交叉验证) ──
        if (!found && m_hasTsfCaretPos && isValidTsfPos(m_tsfCaretPos)) {
            if (hasGuiCaret && !isCloseEnough(m_tsfCaretPos, guiCaretPt)) {
                // TSF 坐标与系统光标不一致: 优先信任系统光标
                // 典型场景: Firefox 地址栏 / Chrome 等应用 GetTextExt 返回偏移坐标
                pt = guiCaretPt;
            } else {
                pt = m_tsfCaretPos;
            }
            found = true;
        }

        // ── 方法 2: Win32 系统光标 (GetGUIThreadInfo) ──
        if (!found && hasGuiCaret) {
            pt = guiCaretPt;
            found = true;
        }

        // ── 方法 3: 焦点窗口矩形 ──
        if (!found && hasGuiFocus) {
            pt = guiFocusPt;
            found = true;
        }

        // ── 方法 4: UI Automation (现代应用: Chrome/Edge/VSCode/UWP 等) ──
        if (!found) {
            IUIAutomation* pUIA = nullptr;
            HRESULT hr = CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&pUIA));
            if (SUCCEEDED(hr) && pUIA) {
                IUIAutomationElement* pFocused = nullptr;
                hr = pUIA->GetFocusedElement(&pFocused);
                if (SUCCEEDED(hr) && pFocused) {
                    IUIAutomationTextPattern2* pText2 = nullptr;
                    hr = pFocused->GetCurrentPatternAs(UIA_TextPattern2Id, IID_PPV_ARGS(&pText2));
                    if (SUCCEEDED(hr) && pText2) {
                        BOOL isActive = FALSE;
                        IUIAutomationTextRange* pCaret = nullptr;
                        if (SUCCEEDED(pText2->GetCaretRange(&isActive, &pCaret)) && pCaret) {
                            SAFEARRAY* pRectArray = nullptr;
                            if (SUCCEEDED(pCaret->GetBoundingRectangles(&pRectArray)) && pRectArray) {
                                double* pData = nullptr;
                                if (SUCCEEDED(SafeArrayAccessData(pRectArray, (void**)&pData))) {
                                    long ub; SafeArrayGetUBound(pRectArray, 1, &ub);
                                    if (ub >= 3) {
                                        pt.x = (LONG)pData[0];
                                        pt.y = (LONG)(pData[1] + pData[3]);
                                        found = true;
                                    }
                                    SafeArrayUnaccessData(pRectArray);
                                }
                                SafeArrayDestroy(pRectArray);
                            }
                            pCaret->Release();
                        }
                        pText2->Release();
                    }
                    if (!found) {
                        RECT rc = {};
                        if (SUCCEEDED(pFocused->get_CurrentBoundingRectangle(&rc)) &&
                            (rc.right > rc.left || rc.bottom > rc.top)) {
                            pt.x = rc.left;
                            pt.y = rc.bottom + 4;
                            found = true;
                        }
                    }
                    pFocused->Release();
                }
                pUIA->Release();
            }
        }

        // ── 方法 5: 前台窗口 ──
        if (!found) {
            HWND hForeground = GetForegroundWindow();
            if (hForeground) {
                RECT fgRect;
                if (GetWindowRect(hForeground, &fgRect)) {
                    pt.x = fgRect.left + 40;
                    pt.y = fgRect.bottom - 60;
                    found = true;
                }
            }
        }

        // ── 方法 6: 屏幕保底 ──
        if (!found) {
            RECT screen;
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &screen, 0);
            pt.x = screen.left + 200;
            pt.y = screen.bottom - 120;
        }
        return pt;
    }

    // Degraded typing must not repaint the stale candidate page (that would
    // repeat OpenCC/formatting work). Still keep the old window physically
    // attached to the moving TSF caret.
    void followCaret() {
        if (!m_hwnd || !m_visible || m_surfaceWidth <= 0 || m_surfaceHeight <= 0) {
            return;
        }
        updateMonitorBounds(getCaretPosition());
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
        SetWindowPos(m_hwnd, HWND_TOPMOST,
                     destination.x, destination.y,
                     m_surfaceWidth, m_surfaceHeight,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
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

    void updateMonitorBounds(POINT pt) {
        m_anchor = pt;
        m_dpiScale = DpiHelper::GetDpiForPoint(pt) / 96.0f;
        HMONITOR monitor = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{sizeof(info)};
        if (GetMonitorInfoW(monitor, &info)) m_workArea = info.rcWork;
        else SystemParametersInfoW(SPI_GETWORKAREA, 0, &m_workArea, 0);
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

        SetWindowPos(m_hwnd, HWND_TOPMOST,
                     destination.x, destination.y, surfaceW, surfaceH,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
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
        updateMonitorBounds(getCaretPosition());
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
        m_selectedIndex = 0;
        m_gearHovered = false;
        m_hoverIndex = -1;
        updateMonitorBounds(getCaretPosition());

        m_renderOptions = makeRenderOptions(candidates);
        m_renderOptions.maxWidth =
            static_cast<int>((m_workArea.right - m_workArea.left) * 0.85f);
        m_renderOptions.maxHeight =
            static_cast<int>((m_workArea.bottom - m_workArea.top) * 0.78f);

        if (!updateLayeredWindow(true)) return;
        m_visible = true;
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
