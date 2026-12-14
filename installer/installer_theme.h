#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>
#include <gdiplus.h>
#include "installer_resources.h"
#include "theme_utils.h"
#include <algorithm>
#include <string>

namespace installer_theme {

using Palette = pinyin_theme::UiPalette;

inline Palette& Colors() { static Palette value; return value; }

inline void SetPalette(const Palette& palette) { Colors() = palette; }

inline UINT Dpi(HWND hwnd) {
    HDC dc = GetDC(hwnd);
    UINT value = dc ? static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSY)) : 96;
    if (dc) ReleaseDC(hwnd, dc);
    return value ? value : 96;
}

inline int Scale(HWND hwnd, int value) {
    return pinyin_ui::ScalePx(value, Dpi(hwnd));
}

inline RECT DluRect(HWND hwnd, int left, int top, int right, int bottom) {
    RECT rect{left, top, right, bottom};
    MapDialogRect(hwnd, &rect);
    return rect;
}

using pinyin_ui::FillRectColor;
using pinyin_ui::MixColor;
using pinyin_ui::ToColor;

inline void AddRoundRect(Gdiplus::GraphicsPath& path, const RECT& rect, int radius) {
    pinyin_ui::AddRoundedRect(path, rect, radius);
}

inline void FillRoundRect(HDC dc, const RECT& rect, int radius, COLORREF color,
                          BYTE alpha = 255) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    pinyin_ui::FillRoundedRect(graphics, rect, radius, color, alpha);
}

inline void StrokeRoundRect(HDC dc, const RECT& rect, int radius, COLORREF color,
                            int width = 1, BYTE alpha = 255) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    pinyin_ui::StrokeRoundedRect(graphics, rect, radius, color, width, alpha);
}

inline HFONT CreateUiFont(HWND hwnd, int logicalPx, int weight) {
    return pinyin_ui::CreateUiFont(logicalPx, weight, Dpi(hwnd));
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
    pinyin_ui::DrawTextLine(dc, text, rect, font, color, flags);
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
                          pressed ? Colors().danger : Colors().dangerSoft);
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
        const bool darkTheme = pinyin_ui::IsDarkColor(Colors().window);
        const int trackWidth = Scale(item.hwndItem, 37);
        const int trackHeight = Scale(item.hwndItem, 20);
        const int trackGap = Scale(item.hwndItem, 10);
        SIZE textSize{};
        HGDIOBJ oldFont = SelectObject(dc, fonts->body);
        GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &textSize);
        SelectObject(dc, oldFont);
        const int preferredTrackLeft = item.rcItem.left + Scale(item.hwndItem, 1) +
            textSize.cx + Scale(item.hwndItem, 14);
        const int maxTrackLeft = item.rcItem.right - Scale(item.hwndItem, 1) - trackWidth;
        const int trackLeft = std::min(preferredTrackLeft, maxTrackLeft);
        const int trackTop = (item.rcItem.top + item.rcItem.bottom - trackHeight) / 2;
        RECT track{trackLeft, trackTop, trackLeft + trackWidth, trackTop + trackHeight};

        COLORREF trackColor = checked
            ? (hot ? Colors().accentHover : Colors().accent)
            : pinyin_ui::OffControlFill(Colors().control, Colors().text, darkTheme);
        if (!checked && hot && !disabled) {
            trackColor = MixColor(trackColor, Colors().accent, 18);
        }
        COLORREF trackOutline = pinyin_ui::ControlOutlineColor(
            trackColor, Colors().text, darkTheme);
        COLORREF knobColor = Colors().control;
        if (disabled) {
            if (checked) {
                trackColor = MixColor(Colors().accent, RGB(0, 0, 0), 38);
                knobColor = pinyin_ui::DisabledControlKnob(
                    Colors().control, Colors().text, darkTheme);
            } else {
                trackColor = pinyin_ui::DisabledControlFill(
                    Colors().disabled, Colors().text, darkTheme);
                knobColor = MixColor(Colors().control, Colors().card, 25);
            }
            trackOutline = pinyin_ui::ControlOutlineColor(
                trackColor, Colors().text, darkTheme);
        }

        {
            Gdiplus::Graphics graphics(dc);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            pinyin_ui::FillRoundedRect(graphics, track, trackHeight / 2, trackColor);
            pinyin_ui::StrokeRoundedRect(graphics, track, trackHeight / 2,
                                         trackOutline, Scale(item.hwndItem, 1));
            const int knobSize = Scale(item.hwndItem, 14);
            const int knobX = checked
                ? track.right - knobSize - Scale(item.hwndItem, 3)
                : track.left + Scale(item.hwndItem, 3);
            RECT knob{knobX, track.top + Scale(item.hwndItem, 3),
                      knobX + knobSize, track.top + Scale(item.hwndItem, 3) + knobSize};
            pinyin_ui::FillCircle(graphics, knob, knobColor);
            Gdiplus::Pen knobPen(ToColor(MixColor(knobColor, Colors().text,
                                                  darkTheme ? 22 : 14)),
                                 static_cast<Gdiplus::REAL>(Scale(item.hwndItem, 1)));
            graphics.DrawEllipse(&knobPen, knob.left, knob.top,
                                 knob.right - knob.left - 1,
                                 knob.bottom - knob.top - 1);
        }

        RECT textRect = item.rcItem;
        textRect.left += Scale(item.hwndItem, 1);
        textRect.right = track.left - trackGap;
        const COLORREF labelColor = disabled
            ? (checked ? MixColor(Colors().text, Colors().card, 20) : Colors().muted)
            : Colors().text;
        DrawTextLine(dc, text, textRect, fonts->body, labelColor,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (focused) {
            RECT focus = textRect;
            InflateRect(&focus, -Scale(item.hwndItem, 2), -Scale(item.hwndItem, 2));
            DrawFocusRect(dc, &focus);
        }
        return;
    }

    RECT rect = item.rcItem;
    COLORREF fill = primary ? Colors().accent : Colors().control;
    COLORREF border = primary ? Colors().accent : Colors().border;
    COLORREF textColor = primary ? Colors().onAccent : Colors().text;
    if (hot) {
        fill = primary ? Colors().accentHover : Colors().controlHover;
        border = primary ? Colors().accentHover : Colors().borderStrong;
    }
    if (pressed) {
        fill = MixColor(fill, RGB(0, 0, 0), 10);
        OffsetRect(&rect, 0, Scale(item.hwndItem, 1));
    }
    if (disabled) {
        fill = Colors().disabled;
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
