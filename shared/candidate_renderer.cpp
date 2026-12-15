#include "candidate_renderer.h"
#include "emoji_text_renderer.h"
#include "ui_utils.h"

#include <gdiplus.h>
#include <algorithm>
#include <cmath>
#include <cwchar>

namespace {

using namespace Gdiplus;

int S(int px, UINT dpi) {
    return pinyin_ui::ScalePx(px, dpi);
}

struct CandidateCompactnessMetrics {
    int padX = 0;
    int padY = 0;
    int itemPadX = 0;
    int itemGap = 0;
    int minRowHeight = 0;
    int rowHeightExtra = 0;
};

CandidateCompactnessMetrics ResolveCompactnessMetrics(
    CandidateCompactness compactness, UINT dpi) {
    int padX = 12;
    int padY = 7;
    int itemPadX = 7;
    int itemGap = 5;
    int minRowHeight = 28;
    int rowHeightExtra = 6;
    switch (compactness) {
    case CandidateCompactness::Low:
        padX = 16;
        padY = 10;
        itemPadX = 10;
        itemGap = 8;
        minRowHeight = 32;
        rowHeightExtra = 10;
        break;
    case CandidateCompactness::High:
        padX = 8;
        padY = 4;
        itemPadX = 4;
        itemGap = 2;
        minRowHeight = 22;
        rowHeightExtra = 3;
        break;
    case CandidateCompactness::Medium:
    default:
        break;
    }
    return CandidateCompactnessMetrics{
        S(padX, dpi),
        S(padY, dpi),
        S(itemPadX, dpi),
        S(itemGap, dpi),
        S(minRowHeight, dpi),
        S(rowHeightExtra, dpi),
    };
}

using pinyin_ui::AddRoundedRect;
using pinyin_ui::FillRoundedRect;
using pinyin_ui::Luminance;
using pinyin_ui::StrokeRoundedRect;
using pinyin_ui::ToColor;

COLORREF ContrastText(COLORREF background) {
    return Luminance(background) > 148 ? RGB(20, 28, 20) : RGB(255, 255, 255);
}

void ConfigureTextFormat(StringFormat& format,
                           StringAlignment alignment = StringAlignmentNear,
                           StringAlignment lineAlignment = StringAlignmentCenter) {
    format.SetAlignment(alignment);
    format.SetLineAlignment(lineAlignment);
    format.SetTrimming(StringTrimmingNone);
    format.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsMeasureTrailingSpaces |
                          StringFormatFlagsNoClip);
}
int TextWidth(Graphics& graphics, Font& font, const std::wstring& text) {
    if (text.empty()) return 0;
    RectF bounds;
    StringFormat format;
    ConfigureTextFormat(format);
    const Status status = graphics.MeasureString(text.c_str(), static_cast<INT>(text.size()),
        &font, PointF(0.0f, 0.0f), &format, &bounds);
    return status == Ok ? static_cast<int>(std::ceil(bounds.Width)) : 0;
}

void DrawTextLine(Graphics& graphics, Font& font, const std::wstring& text,
                  const RectF& rect, COLORREF color, StringAlignment alignment,
                  StringAlignment lineAlignment = StringAlignmentCenter) {
    if (text.empty()) return;
    SolidBrush brush(ToColor(color));
    StringFormat format;
    ConfigureTextFormat(format, alignment, lineAlignment);
    graphics.DrawString(text.c_str(), static_cast<INT>(text.size()), &font, rect,
                        &format, &brush);
}

void DrawTextAt(Graphics& graphics, Font& font, const std::wstring& text,
                REAL x, REAL y, REAL width, REAL height, COLORREF color) {
    DrawTextLine(graphics, font, text, RectF(x, y, width, height), color,
                 StringAlignmentNear);
}
void DrawGear(Graphics& graphics, const RECT& rect, COLORREF color, UINT dpi) {
    const float cx = (rect.left + rect.right) * 0.5f;
    const float cy = (rect.top + rect.bottom) * 0.5f;
    const float radius = std::min(rect.right - rect.left, rect.bottom - rect.top) * 0.31f;
    const float toothOuter = radius * 1.55f;
    const float toothInner = radius * 1.17f;
    Pen pen(ToColor(color), static_cast<REAL>(std::max(1, S(2, dpi))));
    pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);

    for (int i = 0; i < 8; ++i) {
        const float angle = static_cast<float>(i) * 3.1415926535f / 4.0f;
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        graphics.DrawLine(&pen, cx + c * toothInner, cy + s * toothInner,
                          cx + c * toothOuter, cy + s * toothOuter);
    }
    graphics.DrawEllipse(&pen, cx - radius, cy - radius, radius * 2.0f, radius * 2.0f);
    const float holeRadius = radius * 0.38f;
    graphics.DrawEllipse(&pen, cx - holeRadius, cy - holeRadius,
                         holeRadius * 2.0f, holeRadius * 2.0f);
}

void OffsetRectTo(RECT& target, const RECT& source, POINT origin) {
    target = source;
    OffsetRect(&target, origin.x, origin.y);
}


} // namespace

CandidateRenderLayout MeasureCandidateWindow(HDC hdc,
                                             const CandidateRenderOptions& options) {
    CandidateRenderLayout layout;
    if (!hdc) return layout;

    const PinyinSettings defaults;
    const PinyinSettings& settings = options.settings ? *options.settings : defaults;
    const UINT dpi = options.dpi ? options.dpi : 96;
    layout.vertical = settings.verticalLayout;

    Graphics measureGraphics(hdc);
    measureGraphics.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    measureGraphics.SetPixelOffsetMode(PixelOffsetModeNone);
    const REAL fontSizePx = static_cast<REAL>(S(settings.fontSize, dpi));
    Font font(settings.fontName.c_str(), fontSizePx,
              FontStyleRegular, UnitPixel);
    const REAL fontHeight = font.GetHeight(&measureGraphics);

    const int border = std::max(1, S(1, dpi));
    const CandidateCompactnessMetrics metrics =
        ResolveCompactnessMetrics(settings.compactness, dpi);
    const int padX = metrics.padX;
    const int padY = metrics.padY;
    const int itemPadX = metrics.itemPadX;
    const int itemGap = metrics.itemGap;
    const int compositionGap = S(18, dpi);
    const int gearSize = S(20, dpi);
    const int gearGap = S(10, dpi);
    const int rowHeight = std::max<int>(metrics.minRowHeight,
        static_cast<int>(std::ceil(fontHeight)) + metrics.rowHeightExtra);
    layout.rowHeight = rowHeight;
    layout.itemPadX = itemPadX;

    const std::wstring composition = options.includeComposition ? options.composition : L"";
    int compositionWidth = TextWidth(measureGraphics, font, composition);
    int pageWidth = 0;
    std::wstring pageText;
    if (options.showPageHint && options.pageCount > 1) {
        pageText = std::to_wstring(options.pageIndex + 1) + L"/" +
                   std::to_wstring(options.pageCount) + L"页";
        pageWidth = TextWidth(measureGraphics, font, pageText);
    }

    const int total = static_cast<int>(options.candidates.size());
    std::vector<int> itemWidths(static_cast<size_t>(total), 0);
    int widestItem = 0;
    for (int i = 0; i < total; ++i) {
        const std::wstring index = std::to_wstring(i + 1) + L".";
        itemWidths[static_cast<size_t>(i)] =
            TextWidth(measureGraphics, font, index) +
            TextWidth(measureGraphics, font, options.candidates[static_cast<size_t>(i)]) +
            itemPadX * 2;
        widestItem = std::max(widestItem, itemWidths[static_cast<size_t>(i)]);
    }

    const int maxWidth = options.maxWidth > 0 ? options.maxWidth : 0;
    const int maxHeight = options.maxHeight > 0 ? options.maxHeight : 0;

    auto hiddenTextWidth = [&](int hidden) {
        if (hidden <= 0) return 0;
        return TextWidth(measureGraphics, font, L"+" + std::to_wstring(hidden)) + S(10, dpi);
    };

    if (!layout.vertical) {
        int visible = total;
        int hidden = 0;
        int width = 0;
        auto measureHorizontal = [&](int count) {
            int result = border * 2 + padX * 2;
            if (!composition.empty()) result += compositionWidth + compositionGap;
            for (int i = 0; i < count; ++i) {
                result += itemWidths[static_cast<size_t>(i)] + itemGap;
            }
            hidden = total - count;
            result += hiddenTextWidth(hidden);
            if (options.showGear) result += gearGap + gearSize;
            if (pageWidth) result += gearGap + pageWidth;
            return result;
        };

        width = measureHorizontal(visible);
        while (visible > 0 && maxWidth > 0 && width > maxWidth) {
            --visible;
            width = measureHorizontal(visible);
        }
        if (maxWidth > 0) width = std::min(width, maxWidth);

        layout.width = std::max(width, border * 2 + padX * 2 + S(8, dpi));
        layout.height = border * 2 + padY * 2 + rowHeight;
        layout.frame = RECT{0, 0, layout.width, layout.height};
        layout.visibleCandidates = visible;
        layout.hiddenCandidates = hidden;

        int cursorX = border + padX;
        const int rowY = border + padY;
        if (!composition.empty()) {
            layout.composition = RECT{cursorX, rowY, cursorX + compositionWidth, rowY + rowHeight};
            cursorX += compositionWidth + compositionGap;
        }

        const int rightReserve = (options.showGear ? gearGap + gearSize : 0) +
                                 (pageWidth ? gearGap + pageWidth : 0);
        const int overflowWidth = hiddenTextWidth(hidden);
        const int itemsRight = std::max(cursorX, layout.width - border - padX - rightReserve - overflowWidth);
        for (int i = 0; i < visible; ++i) {
            int itemWidth = itemWidths[static_cast<size_t>(i)];
            if (cursorX + itemWidth > itemsRight) {
                layout.visibleCandidates = i;
                layout.hiddenCandidates = total - i;
                break;
            }
            CandidateRenderItem item;
            item.index = i;
            item.selected = i == options.selectedIndex;
            item.rect = RECT{cursorX, rowY, cursorX + itemWidth, rowY + rowHeight};
            layout.items.push_back(item);
            cursorX += itemWidth + itemGap;
        }

        int reserveX = layout.width - border - padX;
        if (pageWidth) {
            reserveX -= pageWidth;
            layout.pageHint = RECT{reserveX, rowY, reserveX + pageWidth, rowY + rowHeight};
            reserveX -= gearGap;
        }
        if (options.showGear) {
            reserveX -= gearSize;
            layout.gear = RECT{reserveX, rowY + (rowHeight - gearSize) / 2,
                               reserveX + gearSize, rowY + (rowHeight - gearSize) / 2 + gearSize};
            reserveX -= gearGap;
        }
        if (layout.hiddenCandidates > 0) {
            int overflowW = hiddenTextWidth(layout.hiddenCandidates);
            reserveX -= overflowW;
            layout.overflow = RECT{reserveX, rowY + S(4, dpi),
                                   reserveX + overflowW, rowY + rowHeight - S(4, dpi)};
        }
    } else {
        int visible = total;
        int hidden = 0;
        auto footerHeight = [&](int count) {
            const bool hasOverflow = total - count > 0;
            return (options.showGear || pageWidth || hasOverflow) ? rowHeight : 0;
        };
        auto measureVertical = [&](int count, int& height) {
            hidden = total - count;
            const int footer = footerHeight(count);
            height = border * 2 + padY * 2 + (composition.empty() ? 0 : rowHeight) +
                     count * rowHeight + footer;
            int width = border * 2 + padX * 2 + std::max({compositionWidth, widestItem, gearSize, pageWidth});
            if (hidden > 0) width = std::max(width, border * 2 + padX * 2 + hiddenTextWidth(hidden));
            return width;
        };

        int height = 0;
        int width = measureVertical(visible, height);
        while (visible > 1 && maxHeight > 0 && height > maxHeight) {
            --visible;
            width = measureVertical(visible, height);
        }
        if (maxHeight > 0) height = std::min(height, maxHeight);
        if (maxWidth > 0) width = std::min(width, maxWidth);

        layout.width = std::max(width, border * 2 + padX * 2 + S(24, dpi));
        layout.height = std::max(height, border * 2 + padY * 2 + rowHeight);
        layout.frame = RECT{0, 0, layout.width, layout.height};
        layout.visibleCandidates = visible;
        layout.hiddenCandidates = hidden;

        int cursorY = border + padY;
        if (!composition.empty()) {
            layout.composition = RECT{border + padX, cursorY,
                                      layout.width - border - padX, cursorY + rowHeight};
            cursorY += rowHeight;
        }
        const int itemLeft = border + padX;
        const int itemRight = layout.width - border - padX;
        for (int i = 0; i < visible; ++i) {
            CandidateRenderItem item;
            item.index = i;
            item.selected = i == options.selectedIndex;
            item.rect = RECT{itemLeft, cursorY, itemRight, cursorY + rowHeight};
            layout.items.push_back(item);
            cursorY += rowHeight;
        }

        if (options.showGear || pageWidth || hidden > 0) {
            const int footerTop = cursorY;
            layout.gear = RECT{itemRight - gearSize, footerTop + (rowHeight - gearSize) / 2,
                               itemRight, footerTop + (rowHeight - gearSize) / 2 + gearSize};
            if (pageWidth) {
                layout.pageHint = RECT{itemRight - gearSize - gearGap - pageWidth, footerTop,
                                       itemRight - gearSize - gearGap, footerTop + rowHeight};
            }
            if (hidden > 0) {
                int overflowW = hiddenTextWidth(hidden);
                layout.overflow = RECT{itemLeft, footerTop + S(4, dpi),
                                       itemLeft + overflowW, footerTop + rowHeight - S(4, dpi)};
            }
        }
    }

    if (!options.showGear) layout.gear = RECT{};
    return layout;
}

void DrawCandidateWindow(Graphics& graphics,
                         POINT origin,
                         const CandidateRenderOptions& options,
                         const CandidateRenderLayout& layout,
                         bool drawShadow) {
    if (layout.width <= 0 || layout.height <= 0) return;

    const PinyinSettings defaults;
    const PinyinSettings& settings = options.settings ? *options.settings : defaults;
    const UINT dpi = options.dpi ? options.dpi : 96;
    const int radius = settings.roundedCorner ? S(10, dpi) : 0;
    const int border = std::max(1, S(1, dpi));

    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(PixelOffsetModeHalf);
    graphics.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    graphics.SetPixelOffsetMode(PixelOffsetModeNone);

    RECT frame{};
    OffsetRectTo(frame, layout.frame, origin);
    if (drawShadow) {
        for (int i = 3; i >= 1; --i) {
            RECT shadow = frame;
            OffsetRect(&shadow, 0, S(i, dpi));
            InflateRect(&shadow, S(i, dpi), S(i, dpi));
            FillRoundedRect(graphics, shadow, radius + S(i, dpi), RGB(0, 0, 0),
                            static_cast<BYTE>(8 * (4 - i)));
        }
    }

    FillRoundedRect(graphics, frame, radius, settings.bgColor);
    const COLORREF selectionBg = settings.inputColor;
    const COLORREF selectionText = ContrastText(selectionBg);
    const int selectionRadius = settings.roundedCorner ? S(5, dpi) : 0;
    const BYTE candidateHoverAlpha = 28;  // ~11% inputColor over bgColor

    const REAL fontSizePx = static_cast<REAL>(S(settings.fontSize, dpi));
    Font font(settings.fontName.c_str(), fontSizePx,
              FontStyleRegular, UnitPixel);

    if (layout.composition.right && layout.composition.bottom && !options.composition.empty()) {
        RECT composition{};
        OffsetRectTo(composition, layout.composition, origin);
        DrawTextLine(graphics, font, options.composition,
            RectF(static_cast<REAL>(composition.left), static_cast<REAL>(composition.top),
                  static_cast<REAL>(composition.right - composition.left),
                  static_cast<REAL>(composition.bottom - composition.top)),
            settings.inputColor, StringAlignmentNear);
    }

    for (const auto& item : layout.items) {
        if (item.index < 0 || item.index >= static_cast<int>(options.candidates.size())) continue;
        RECT itemRect{};
        OffsetRectTo(itemRect, item.rect, origin);
        if (item.selected) {
            FillRoundedRect(graphics, itemRect, selectionRadius, selectionBg);
        } else if (item.index == options.hoveredIndex) {
            FillRoundedRect(graphics, itemRect, selectionRadius, settings.inputColor,
                            candidateHoverAlpha);
        }

        const std::wstring index = std::to_wstring(item.index + 1) + L".";
        const std::wstring& candidate = options.candidates[static_cast<size_t>(item.index)];
        const REAL itemHeight = static_cast<REAL>(itemRect.bottom - itemRect.top);
        const REAL indexWidth = static_cast<REAL>(TextWidth(graphics, font, index));
        const REAL textX = static_cast<REAL>(itemRect.left + layout.itemPadX);
        DrawTextAt(graphics, font, index, textX, static_cast<REAL>(itemRect.top),
                   indexWidth + S(2, dpi), itemHeight,
                   item.selected ? selectionText : settings.indexColor);
        const REAL candidateWidth = static_cast<REAL>(std::max<int>(
            1, static_cast<int>(itemRect.right - (textX + indexWidth) - layout.itemPadX)));
        const COLORREF candidateColor = item.selected ? selectionText : settings.textColor;
        const REAL candidateX = textX + indexWidth;
        bool candidateDrawn = false;
        if (pinyin_emoji::containsEmoji(candidate)) {
            const int candidateLeft = static_cast<int>(candidateX);
            const RECT candidateRect{candidateLeft, itemRect.top,
                                     candidateLeft + static_cast<int>(candidateWidth),
                                     itemRect.bottom};
            candidateDrawn = pinyin_emoji::drawText(
                graphics, candidate, settings.fontName, fontSizePx,
                candidateColor, candidateRect);
            if (!candidateDrawn) {
                Font emojiFont(L"Segoe UI Emoji", fontSizePx,
                               FontStyleRegular, UnitPixel);
                DrawTextAt(graphics, emojiFont, candidate, candidateX,
                           static_cast<REAL>(itemRect.top), candidateWidth,
                           itemHeight, candidateColor);
                candidateDrawn = true;
            }
        }
        if (!candidateDrawn) {
            DrawTextAt(graphics, font, candidate, candidateX,
                       static_cast<REAL>(itemRect.top), candidateWidth, itemHeight,
                       candidateColor);
        }
    }

    if (layout.overflow.right && layout.overflow.bottom) {
        RECT overflow{};
        OffsetRectTo(overflow, layout.overflow, origin);
        FillRoundedRect(graphics, overflow, S(4, dpi), settings.borderColor, 90);
        const std::wstring text = L"+" + std::to_wstring(layout.hiddenCandidates);
        DrawTextLine(graphics, font, text,
            RectF(static_cast<REAL>(overflow.left), static_cast<REAL>(overflow.top),
                  static_cast<REAL>(overflow.right - overflow.left),
                  static_cast<REAL>(overflow.bottom - overflow.top)),
            settings.textColor, StringAlignmentCenter);
    }

    if (layout.pageHint.right && layout.pageHint.bottom && options.pageCount > 1) {
        RECT hint{};
        OffsetRectTo(hint, layout.pageHint, origin);
        const std::wstring page = std::to_wstring(options.pageIndex + 1) + L"/" +
                                  std::to_wstring(options.pageCount) + L"页";
        DrawTextLine(graphics, font, page,
            RectF(static_cast<REAL>(hint.left), static_cast<REAL>(hint.top),
                  static_cast<REAL>(hint.right - hint.left),
                  static_cast<REAL>(hint.bottom - hint.top)),
            settings.indexColor, StringAlignmentNear);
    }

    if (layout.gear.right && layout.gear.bottom && options.showGear) {
        RECT gear{};
        OffsetRectTo(gear, layout.gear, origin);
        if (options.gearHovered) {
            RECT hover = gear;
            InflateRect(&hover, S(4, dpi), S(4, dpi));
            FillRoundedRect(graphics, hover, S(5, dpi), settings.borderColor, 72);
        }
        DrawGear(graphics, gear, settings.inputColor, dpi);
    }

    StrokeRoundedRect(graphics, frame, radius, settings.borderColor, border);
}

void DrawCandidateWindow(HDC hdc,
                         POINT origin,
                         const CandidateRenderOptions& options,
                         const CandidateRenderLayout& layout,
                         bool drawShadow) {
    if (!hdc) return;
    Graphics graphics(hdc);
    DrawCandidateWindow(graphics, origin, options, layout, drawShadow);
    graphics.Flush();
}
