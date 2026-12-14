#pragma once
// shared/ui_utils.h - small GDI/GDI+ helpers shared by Win32 UI code.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <gdiplus.h>
#include <algorithm>
#include <string>

namespace pinyin_ui {

inline int ScalePx(int px, UINT dpi) {
    return std::max(1, MulDiv(px, static_cast<int>(dpi), 96));
}

inline int ClampByte(int value) {
    return std::clamp(value, 0, 255);
}

inline COLORREF MixColor(COLORREF a, COLORREF b, int percentB) {
    percentB = std::clamp(percentB, 0, 100);
    const int percentA = 100 - percentB;
    return RGB((GetRValue(a) * percentA + GetRValue(b) * percentB) / 100,
               (GetGValue(a) * percentA + GetGValue(b) * percentB) / 100,
               (GetBValue(a) * percentA + GetBValue(b) * percentB) / 100);
}

inline COLORREF ShiftColor(COLORREF color, int delta) {
    return RGB(ClampByte(GetRValue(color) + delta),
               ClampByte(GetGValue(color) + delta),
               ClampByte(GetBValue(color) + delta));
}

inline int Luminance(COLORREF color) {
    return (GetRValue(color) * 299 + GetGValue(color) * 587 +
            GetBValue(color) * 114) / 1000;
}

inline bool IsDarkColor(COLORREF color) {
    return Luminance(color) < 128;
}

// Shared control-state palette. Keeping these derivations here ensures
// checkboxes and switches remain legible and visually consistent across the
// settings, installer, and uninstaller UIs.
inline COLORREF OffControlFill(COLORREF control, COLORREF text, bool dark) {
    return MixColor(control, text, dark ? 36 : 26);
}

inline COLORREF ControlOutlineColor(COLORREF fill, COLORREF text, bool dark) {
    return MixColor(fill, text, dark ? 22 : 16);
}

inline COLORREF DisabledControlFill(COLORREF disabled, COLORREF text, bool dark) {
    return MixColor(disabled, text, dark ? 32 : 24);
}

inline COLORREF DisabledControlKnob(COLORREF control, COLORREF text, bool dark) {
    return MixColor(control, text, dark ? 35 : 30);
}

inline COLORREF ContrastTextColor(COLORREF background) {
    return Luminance(background) > 148 ? RGB(20, 28, 20) : RGB(255, 255, 255);
}

inline Gdiplus::Color ToColor(COLORREF color, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(color), GetGValue(color), GetBValue(color));
}

inline void AddRoundedRect(Gdiplus::GraphicsPath& path, const RECT& rect, int radius) {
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
    path.AddArc(rect.right - diameter, rect.bottom - diameter,
                diameter, diameter, 0.0f, 90.0f);
    path.AddArc(rect.left, rect.bottom - diameter, diameter, diameter, 90.0f, 90.0f);
    path.CloseFigure();
}

inline void FillRoundedRect(Gdiplus::Graphics& graphics, const RECT& rect,
                            int radius, COLORREF color, BYTE alpha = 255) {
    Gdiplus::GraphicsPath path;
    AddRoundedRect(path, rect, radius);
    Gdiplus::SolidBrush brush(ToColor(color, alpha));
    graphics.FillPath(&brush, &path);
}

inline void StrokeRoundedRect(Gdiplus::Graphics& graphics, const RECT& rect,
                              int radius, COLORREF color, int width = 1,
                              BYTE alpha = 255) {
    Gdiplus::GraphicsPath path;
    AddRoundedRect(path, rect, radius);
    Gdiplus::Pen pen(ToColor(color, alpha),
                     static_cast<Gdiplus::REAL>(std::max(1, width)));
    graphics.DrawPath(&pen, &path);
}

inline void FillCircle(Gdiplus::Graphics& graphics, const RECT& rect,
                       COLORREF color, BYTE alpha = 255) {
    Gdiplus::SolidBrush brush(ToColor(color, alpha));
    graphics.FillEllipse(&brush, rect.left, rect.top,
                         rect.right - rect.left, rect.bottom - rect.top);
}

inline void FillRectColor(HDC dc, const RECT& rect, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

inline HFONT CreateUiFont(int logicalPx, int weight, UINT dpi,
                          const wchar_t* face = L"Microsoft YaHei UI") {
    return CreateFontW(-ScalePx(logicalPx, dpi), 0, 0, 0, weight,
                       FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, face);
}

inline void DrawTextLine(HDC dc, const std::wstring& text, RECT rect, HFONT font,
                         COLORREF color,
                         UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE) {
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect, flags);
    SelectObject(dc, oldFont);
}

} // namespace pinyin_ui
