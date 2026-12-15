#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <gdiplus.h>
#include <string>
#include <vector>
#include "pinyin_settings.h"

// Geometry is expressed in device pixels, relative to (0,0).
struct CandidateRenderItem {
    RECT rect{};
    int index = -1;
    bool selected = false;
};

struct CandidateRenderLayout {
    int width = 0;
    int height = 0;
    bool vertical = false;
    int rowHeight = 0;
    int itemPadX = 0;
    int visibleCandidates = 0;
    int hiddenCandidates = 0;
    RECT frame{};
    RECT composition{};
    RECT overflow{};
    RECT pageHint{};
    RECT gear{};
    std::vector<CandidateRenderItem> items;
};

struct CandidateRenderOptions {
    const PinyinSettings* settings = nullptr;
    UINT dpi = 96;
    int maxWidth = 0;
    int maxHeight = 0;
    int selectedIndex = 0;
    int hoveredIndex = -1;
    std::wstring composition;
    std::vector<std::wstring> candidates;
    bool includeComposition = true;
    bool showGear = true;
    bool gearHovered = false;
    bool showPageHint = false;
    int pageIndex = 0;
    int pageCount = 0;
};

CandidateRenderLayout MeasureCandidateWindow(HDC hdc,
                                             const CandidateRenderOptions& options);

// GDI+ overload used by the layered candidate window. Drawing directly into a
// 32-bpp PARGB bitmap preserves anti-aliased rounded corners and the shadow.
void DrawCandidateWindow(Gdiplus::Graphics& graphics,
                         POINT origin,
                         const CandidateRenderOptions& options,
                         const CandidateRenderLayout& layout,
                         bool drawShadow = true);

// The caller supplies an HDC backed by a memory bitmap when flicker-free drawing
// is required. The function is shared by the settings preview and CandidateWindow.
void DrawCandidateWindow(HDC hdc,
                         POINT origin,
                         const CandidateRenderOptions& options,
                         const CandidateRenderLayout& layout,
                         bool drawShadow = true);
