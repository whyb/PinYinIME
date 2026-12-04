#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>
#include <gdiplus.h>
#include "installer_resources.h"
#include <algorithm>
#include <string>

namespace installer_theme {

struct Palette {
    COLORREF window = RGB(244, 247, 243);
    COLORREF title = RGB(251, 252, 250);
    COLORREF card = RGB(255, 255, 255);
    COLORREF group = RGB(249, 251, 248);
    COLORREF border = RGB(224, 232, 223);
    COLORREF borderStrong = RGB(207, 220, 206);
    COLORREF text = RGB(35, 52, 39);
    COLORREF muted = RGB(104, 120, 106);
    COLORREF accent = RGB(45, 105, 67);
    COLORREF accentHover = RGB(36, 91, 57);
    COLORREF accentSoft = RGB(228, 241, 231);
    COLORREF danger = RGB(177, 57, 57);
    COLORREF dangerSoft = RGB(253, 237, 237);
    COLORREF success = RGB(47, 132, 78);
};

inline Palette& Colors() { static Palette value; return value; }

inline UINT Dpi(HWND hwnd) {
    HDC dc = GetDC(hwnd);
    UINT value = dc ? static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSY)) : 96;
    if (dc) ReleaseDC(hwnd, dc);
    return value ? value : 96;
}

inline int Scale(HWND hwnd, int value) {
    return std::max(1, MulDiv(value, static_cast<int>(Dpi(hwnd)), 96));
}

inline RECT DluRect(HWND hwnd, int left, int top, int right, int bottom) {
    RECT rect{left, top, right, bottom};
    MapDialogRect(hwnd, &rect);
    return rect;
}

inline Gdiplus::Color ToColor(COLORREF color, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(color), GetGValue(color), GetBValue(color));
}

inline COLORREF MixColor(COLORREF a, COLORREF b, int percentB) {
    percentB = std::clamp(percentB, 0, 100);
    const int percentA = 100 - percentB;
    return RGB((GetRValue(a) * percentA + GetRValue(b) * percentB) / 100,
               (GetGValue(a) * percentA + GetGValue(b) * percentB) / 100,
               (GetBValue(a) * percentA + GetBValue(b) * percentB) / 100);
}

inline void AddRoundRect(Gdiplus::GraphicsPath& path, const RECT& rect, int radius) {
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0) return;
    path.Reset();
    path.StartFigure();
    if (radius <= 0) {
        path.AddRectangle(Gdiplus::Rect(rect.left, rect.top, width, height));
        path.CloseFigure();
        return;
    }
    const int diameter = std::max(2, std::min({radius * 2, width, height}));
    path.AddArc(rect.left, rect.top, diameter, diameter, 180.0f, 90.0f);
    path.AddArc(rect.right - diameter, rect.top, diameter, diameter, 270.0f, 90.0f);
    path.AddArc(rect.right - diameter, rect.bottom - diameter, diameter, diameter, 0.0f, 90.0f);
    path.AddArc(rect.left, rect.bottom - diameter, diameter, diameter, 90.0f, 90.0f);
    path.CloseFigure();
}

inline void FillRoundRect(HDC dc, const RECT& rect, int radius, COLORREF color,
                          BYTE alpha = 255) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath path;
    AddRoundRect(path, rect, radius);
    Gdiplus::SolidBrush brush(ToColor(color, alpha));
    graphics.FillPath(&brush, &path);
}

inline void StrokeRoundRect(HDC dc, const RECT& rect, int radius, COLORREF color,
                            int width = 1, BYTE alpha = 255) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath path;
    AddRoundRect(path, rect, radius);
    Gdiplus::Pen pen(ToColor(color, alpha), static_cast<Gdiplus::REAL>(std::max(1, width)));
    graphics.DrawPath(&pen, &path);
}

inline void FillRectColor(HDC dc, const RECT& rect, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

inline HFONT CreateUiFont(HWND hwnd, int logicalPx, int weight) {
    return CreateFontW(-Scale(hwnd, logicalPx), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
}

struct FontSet {
    HFONT body = nullptr;
    HFONT bold = nullptr;
    HFONT smallFont = nullptr;
    HFONT title = nullptr;
};

inline FontSet* GetFonts(HWND hwnd) {
    return reinterpret_cast<FontSet*>(GetPropW(hwnd, L"PinyinInstallerThemeFonts"));
}

inline void SetChildFont(HWND child, HFONT font) {
    if (child && font) SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
}

inline void DrawTextLine(HDC dc, const std::wstring& text, RECT rect, HFONT font,
                         COLORREF color, UINT flags) {
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect, flags);
    SelectObject(dc, oldFont);
}

inline HBRUSH WindowBrush() {
    static HBRUSH brush = CreateSolidBrush(Colors().window);
    return brush;
}

inline HBRUSH TitleBrush() {
    static HBRUSH brush = CreateSolidBrush(Colors().title);
    return brush;
}

inline HBRUSH CardBrush() {
    static HBRUSH brush = CreateSolidBrush(Colors().card);
    return brush;
}

inline bool IsCheckboxControl(int id) {
    return id == IDC_CREATE_START_MENU || id == IDC_CREATE_DESKTOP ||
           id == IDC_LAUNCH_SETTINGS || id == IDC_PRESERVE_DATA;
}

inline bool IsCheckStateChecked(HWND button) {
    return GetPropW(button, L"PinyinInstallerButtonChecked") != nullptr;
}

inline bool GetCheckState(HWND dialog, int id) {
    HWND button = GetDlgItem(dialog, id);
    return button && IsCheckStateChecked(button);
}

inline void SetCheckState(HWND dialog, int id, bool checked) {
    HWND button = GetDlgItem(dialog, id);
    if (!button) return;
    if (checked) SetPropW(button, L"PinyinInstallerButtonChecked", reinterpret_cast<HANDLE>(1));
    else RemovePropW(button, L"PinyinInstallerButtonChecked");
    InvalidateRect(button, nullptr, FALSE);
}

inline void TrackOwnerButton(HWND button) {
    TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, button, 0};
    TrackMouseEvent(&tracking);
}

inline LRESULT CALLBACK HeaderHitTestSubclass(HWND hwnd, UINT message, WPARAM wParam,
                                                 LPARAM lParam, UINT_PTR, DWORD_PTR) {
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

inline LRESULT CALLBACK OwnerButtonSubclass(HWND hwnd, UINT message, WPARAM wParam,
                                             LPARAM lParam, UINT_PTR, DWORD_PTR) {
    switch (message) {
    case WM_MOUSEMOVE:
        if (!GetPropW(hwnd, L"PinyinInstallerButtonHot")) {
            SetPropW(hwnd, L"PinyinInstallerButtonHot", reinterpret_cast<HANDLE>(1));
            TrackOwnerButton(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (GetPropW(hwnd, L"PinyinInstallerButtonHot")) {
            RemovePropW(hwnd, L"PinyinInstallerButtonHot");
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_ERASEBKGND:
        // DrawOwnerButton always paints the full control into an off-screen bitmap.
        // Suppress the default button erase so no blank frame can reach the screen.
        return TRUE;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT && IsWindowEnabled(hwnd)) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_ENABLE:
    case WM_SETFOCUS:
    case WM_KILLFOCUS: {
        LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);
        InvalidateRect(hwnd, nullptr, FALSE);
        return result;
    }
    default:
        break;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

inline void DestroyFonts(HWND hwnd) {
    FontSet* fonts = GetFonts(hwnd);
    if (!fonts) return;
    DeleteObject(fonts->body);
    DeleteObject(fonts->bold);
    DeleteObject(fonts->smallFont);
    DeleteObject(fonts->title);
    delete fonts;
    RemovePropW(hwnd, L"PinyinInstallerThemeFonts");
}

inline void MakeFrameless(HWND hwnd) {
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    style &= ~(WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    exStyle &= ~WS_EX_DLGMODALFRAME;
    exStyle |= WS_EX_APPWINDOW | WS_EX_TOPMOST;
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exStyle);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

inline void UpdateWindowRegion(HWND hwnd) {
    RECT window{};
    GetWindowRect(hwnd, &window);
    const int width = window.right - window.left;
    const int height = window.bottom - window.top;
    HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1,
                                     Scale(hwnd, 14), Scale(hwnd, 14));
    if (region) SetWindowRgn(hwnd, region, TRUE);
}

inline void Apply(HWND hwnd) {
    DestroyFonts(hwnd);
    FontSet* fonts = new FontSet();
    fonts->body = CreateUiFont(hwnd, 13, FW_NORMAL);
    fonts->bold = CreateUiFont(hwnd, 13, FW_SEMIBOLD);
    fonts->smallFont = CreateUiFont(hwnd, 11, FW_NORMAL);
    fonts->title = CreateUiFont(hwnd, 21, FW_SEMIBOLD);
    SetPropW(hwnd, L"PinyinInstallerThemeFonts", reinterpret_cast<HANDLE>(fonts));

    EnumChildWindows(hwnd, [](HWND child, LPARAM parameter) -> BOOL {
        FontSet* set = reinterpret_cast<FontSet*>(parameter);
        wchar_t className[64]{};
        GetClassNameW(child, className, 64);
        SetChildFont(child, _wcsicmp(className, L"Button") == 0 ? set->bold : set->body);
        if ((GetWindowLongPtrW(child, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW) {
            SetWindowSubclass(child, OwnerButtonSubclass,
                              static_cast<UINT_PTR>(GetDlgCtrlID(child)), 0);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(fonts));

    SetChildFont(GetDlgItem(hwnd, IDC_HEADER_TITLE), fonts->bold);
    SetChildFont(GetDlgItem(hwnd, IDC_HEADER_SUBTITLE), fonts->smallFont);
    SetChildFont(GetDlgItem(hwnd, IDC_WELCOME_TITLE), fonts->title);
    SetChildFont(GetDlgItem(hwnd, IDC_PROGRESS_TITLE), fonts->title);
    SetChildFont(GetDlgItem(hwnd, IDC_FINISH_TITLE), fonts->title);
    SetChildFont(GetDlgItem(hwnd, IDC_CONFIRM_TITLE), fonts->title);

    const int headerIds[] = {IDC_HEADER_ICON, IDC_HEADER_TITLE, IDC_HEADER_SUBTITLE};
    for (int id : headerIds) {
        if (HWND child = GetDlgItem(hwnd, id)) {
            SetWindowSubclass(child, HeaderHitTestSubclass, static_cast<UINT_PTR>(id), 0);
        }
    }

    SendDlgItemMessageW(hwnd, IDC_PROGRESS_BAR, PBM_SETBARCOLOR, 0, Colors().accent);
    SendDlgItemMessageW(hwnd, IDC_PROGRESS_BAR, PBM_SETBKCOLOR, 0, Colors().card);
    SendMessageW(hwnd, DM_SETDEFID, IDC_PRIMARY_BUTTON, 0);
    UpdateWindowRegion(hwnd);
    InvalidateRect(hwnd, nullptr, FALSE);
}

inline void Cleanup(HWND hwnd) {
    DestroyFonts(hwnd);
}

inline void Paint(HWND hwnd, HDC dc, int cardBottom) {
    RECT client{};
    GetClientRect(hwnd, &client);
    FillRectColor(dc, client, Colors().window);

    RECT header{0, 0, client.right, Scale(hwnd, 44)};
    FillRectColor(dc, header, Colors().title);
    RECT line{0, Scale(hwnd, 44) - Scale(hwnd, 1),
              client.right, Scale(hwnd, 44)};
    FillRectColor(dc, line, Colors().border);

    RECT card{Scale(hwnd, 18), Scale(hwnd, 56),
              client.right - Scale(hwnd, 18), Scale(hwnd, cardBottom)};
    FillRoundRect(dc, card, Scale(hwnd, 12), Colors().card);
    StrokeRoundRect(dc, card, Scale(hwnd, 12), Colors().border);

    RECT border{client.left, client.top, client.right - 1, client.bottom - 1};
    StrokeRoundRect(dc, border, Scale(hwnd, 14), Colors().borderStrong);
}

inline void DrawOwnerButtonContent(const DRAWITEMSTRUCT& item, HDC dc) {
    HWND parent = GetParent(item.hwndItem);
    FontSet* fonts = GetFonts(parent);
    if (!fonts || item.CtlType != ODT_BUTTON || !dc) return;

    const bool primary = item.CtlID == IDC_PRIMARY_BUTTON;
    const bool close = item.CtlID == IDC_CLOSE_BUTTON;
    const bool checkbox = IsCheckboxControl(item.CtlID);
    const bool hot = GetPropW(item.hwndItem, L"PinyinInstallerButtonHot") != nullptr;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const bool checked = IsCheckStateChecked(item.hwndItem);

    wchar_t textBuffer[256]{};
    GetWindowTextW(item.hwndItem, textBuffer, 256);
    const std::wstring text(textBuffer);
    const bool cardSurface = checkbox || item.CtlID == IDC_BROWSE;
    FillRectColor(dc, item.rcItem,
                  close ? Colors().title : (cardSurface ? Colors().card : Colors().window));

    if (close) {
        if (hot || pressed) {
            FillRoundRect(dc, item.rcItem, Scale(item.hwndItem, 7),
                          pressed ? RGB(248, 221, 221) : Colors().dangerSoft);
        }
        Gdiplus::Graphics graphics(dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Pen pen(ToColor(hot ? Colors().danger : Colors().muted),
                         static_cast<Gdiplus::REAL>(Scale(item.hwndItem, 1)));
        const int cx = (item.rcItem.left + item.rcItem.right) / 2;
        const int cy = (item.rcItem.top + item.rcItem.bottom) / 2;
        const int radius = Scale(item.hwndItem, 5);
        graphics.DrawLine(&pen, cx - radius, cy - radius, cx + radius, cy + radius);
        graphics.DrawLine(&pen, cx + radius, cy - radius, cx - radius, cy + radius);
        return;
    }

    if (checkbox) {
        if (hot) {
            RECT hotRect = item.rcItem;
            InflateRect(&hotRect, Scale(item.hwndItem, 3), Scale(item.hwndItem, 1));
            FillRoundRect(dc, hotRect, Scale(item.hwndItem, 6), Colors().accentSoft);
        }
        const int box = Scale(item.hwndItem, 16);
        const int x = item.rcItem.left + Scale(item.hwndItem, 1);
        const int y = (item.rcItem.top + item.rcItem.bottom - box) / 2;
        RECT boxRect{x, y, x + box, y + box};
        FillRoundRect(dc, boxRect, Scale(item.hwndItem, 4),
                      checked ? Colors().accentSoft : RGB(255, 255, 255),
                      checked ? Colors().accent : Colors().borderStrong);
        StrokeRoundRect(dc, boxRect, Scale(item.hwndItem, 4),
                        checked ? Colors().accent : Colors().borderStrong,
                        checked ? Scale(item.hwndItem, 2) : 1);
        if (checked) {
            Gdiplus::Graphics graphics(dc);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            Gdiplus::Pen pen(ToColor(Colors().accent),
                             static_cast<Gdiplus::REAL>(Scale(item.hwndItem, 3)));
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            graphics.DrawLine(&pen, x + Scale(item.hwndItem, 3), y + Scale(item.hwndItem, 8),
                              x + Scale(item.hwndItem, 7), y + Scale(item.hwndItem, 12));
            graphics.DrawLine(&pen, x + Scale(item.hwndItem, 7), y + Scale(item.hwndItem, 12),
                              x + box - Scale(item.hwndItem, 3), y + Scale(item.hwndItem, 4));
        }
        RECT textRect = item.rcItem;
        textRect.left = boxRect.right + Scale(item.hwndItem, 9);
        DrawTextLine(dc, text, textRect, fonts->body,
                     disabled ? Colors().muted : Colors().text,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (focused) {
            RECT focus = textRect;
            InflateRect(&focus, -Scale(item.hwndItem, 2), -Scale(item.hwndItem, 2));
            DrawFocusRect(dc, &focus);
        }
        return;
    }

    RECT rect = item.rcItem;
    COLORREF fill = primary ? Colors().accent : RGB(255, 255, 255);
    COLORREF border = primary ? Colors().accent : RGB(211, 214, 211);
    COLORREF textColor = primary ? RGB(255, 255, 255) : Colors().text;
    if (hot) {
        fill = primary ? Colors().accentHover : RGB(247, 249, 247);
        border = primary ? Colors().accentHover : RGB(199, 203, 199);
    }
    if (pressed) {
        fill = MixColor(fill, RGB(0, 0, 0), 10);
        OffsetRect(&rect, 0, Scale(item.hwndItem, 1));
    }
    if (disabled) {
        fill = RGB(235, 240, 234);
        border = Colors().border;
        textColor = Colors().muted;
    }
    FillRoundRect(dc, rect, Scale(item.hwndItem, 7), fill);
    StrokeRoundRect(dc, rect, Scale(item.hwndItem, 7), border);
    DrawTextLine(dc, text, rect, fonts->bold, textColor,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (focused) {
        RECT focus = rect;
        InflateRect(&focus, -Scale(item.hwndItem, 3), -Scale(item.hwndItem, 3));
        DrawFocusRect(dc, &focus);
    }
}

inline void DrawOwnerButton(const DRAWITEMSTRUCT& item) {
    if (!item.hwndItem || !item.hDC || item.CtlType != ODT_BUTTON) return;

    RECT client{};
    if (!GetClientRect(item.hwndItem, &client)) return;
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width <= 0 || height <= 0) return;

    HDC memoryDc = CreateCompatibleDC(item.hDC);
    if (!memoryDc) return;
    HBITMAP bitmap = CreateCompatibleBitmap(item.hDC, width, height);
    if (!bitmap) {
        DeleteDC(memoryDc);
        return;
    }

    HGDIOBJ oldBitmap = SelectObject(memoryDc, bitmap);
    DRAWITEMSTRUCT buffered = item;
    buffered.hDC = memoryDc;
    OffsetRect(&buffered.rcItem, -client.left, -client.top);
    DrawOwnerButtonContent(buffered, memoryDc);

    // GDI+ can batch drawing through an HDC. Flush before the single screen blit.
    GdiFlush();
    BitBlt(item.hDC, client.left, client.top, width, height, memoryDc, 0, 0, SRCCOPY);

    SelectObject(memoryDc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(memoryDc);
}

inline bool HandleDrawItem(LPARAM lParam) {
    const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
    if (!item || item->CtlType != ODT_BUTTON) return false;
    DrawOwnerButton(*item);
    return true;
}

inline HBRUSH ControlColor(HWND hwnd, UINT message, HDC dc, LPARAM child) {
    Palette& colors = Colors();
    const int id = GetDlgCtrlID(reinterpret_cast<HWND>(child));
    if (message == WM_CTLCOLORDLG) return WindowBrush();
    if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLORBTN) {
        SetBkMode(dc, TRANSPARENT);
        const bool headerText = id == IDC_HEADER_ICON || id == IDC_HEADER_TITLE ||
                                id == IDC_HEADER_SUBTITLE;
        const bool muted = id == IDC_HEADER_SUBTITLE || id == IDC_MODE_HINT ||
                           id == IDC_PROGRESS_STATUS || id == IDC_FINISH_MESSAGE ||
                           id == IDC_CONFIRM_MESSAGE || id == IDC_FINISH_DETAIL;
        SetTextColor(dc, muted ? colors.muted : colors.text);
        return headerText ? TitleBrush() : CardBrush();
    }
    if (message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX) {
        SetBkColor(dc, colors.card);
        SetTextColor(dc, colors.text);
        return CardBrush();
    }
    (void)hwnd;
    return WindowBrush();
}

inline void ToggleCheck(HWND dialog, int id) {
    SetCheckState(dialog, id, !GetCheckState(dialog, id));
}

inline bool IsCaptionPoint(HWND hwnd, LPARAM lParam) {
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    ScreenToClient(hwnd, &point);
    return point.x >= 0 && point.y >= 0 && point.y < Scale(hwnd, 44);
}

class GdiplusSession {
public:
    GdiplusSession() {
        Gdiplus::GdiplusStartupInput input;
        status_ = Gdiplus::GdiplusStartup(&token_, &input, nullptr);
    }
    ~GdiplusSession() {
        if (status_ == Gdiplus::Ok) Gdiplus::GdiplusShutdown(token_);
    }
    bool ok() const { return status_ == Gdiplus::Ok; }

private:
    ULONG_PTR token_ = 0;
    Gdiplus::Status status_ = Gdiplus::GenericError;
};

} // namespace installer_theme