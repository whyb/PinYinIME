#include "emoji_text_renderer.h"

#include <d2d1.h>
#include <dwrite_3.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <vector>

namespace pinyin_emoji {
namespace {

using Microsoft::WRL::ComPtr;
using namespace Gdiplus;

struct RendererState {
    ComPtr<ID2D1Factory> d2dFactory;
    ComPtr<IDWriteFactory5> dwriteFactory;
    ComPtr<IWICImagingFactory> wicFactory;
    ComPtr<IDWriteFontCollection> systemCollection;
    ComPtr<IDWriteFontFallback> fontFallback;
};

std::mutex g_mutex;
RendererState* g_state = nullptr;
std::wstring g_fontPath;

struct CodepointRange {
    UINT32 first;
    UINT32 last;
};

constexpr CodepointRange kEmojiScanRanges[] = {
    {0x00A9, 0x00A9}, {0x00AE, 0x00AE}, {0x203C, 0x203C},
    {0x2049, 0x2049}, {0x2122, 0x2122}, {0x2139, 0x2139},
    {0x2190, 0x21FF}, {0x2300, 0x23FF}, {0x25A0, 0x27BF},
    {0x2B00, 0x2BFF}, {0x3030, 0x3030}, {0x303D, 0x303D},
    {0x3297, 0x3297}, {0x3299, 0x3299}, {0x200D, 0x200D},
    {0x1F000, 0x1FAFF}, {0xE0020, 0xE007F},
};

bool IsEmojiCodepoint(uint32_t cp) {
    if (cp == 0xFE0F || cp == 0x20E3) return true;
    for (const auto& range : kEmojiScanRanges) {
        if (cp >= range.first && cp <= range.last) return true;
    }
    return false;
}

bool NextCodepoint(const std::wstring& text, std::size_t& index, uint32_t& cp) {
    if (index >= text.size()) return false;
    const uint32_t first = static_cast<uint32_t>(text[index++]);
    if (first >= 0xD800 && first <= 0xDBFF && index < text.size()) {
        const uint32_t second = static_cast<uint32_t>(text[index]);
        if (second >= 0xDC00 && second <= 0xDFFF) {
            ++index;
            cp = 0x10000 + ((first - 0xD800) << 10) + (second - 0xDC00);
            return true;
        }
    }
    cp = first;
    return true;
}

std::vector<DWRITE_UNICODE_RANGE> BuildTwemojiRanges(IDWriteFontFace* face) {
    std::vector<DWRITE_UNICODE_RANGE> ranges;
    if (!face) return ranges;

    for (const auto& scan : kEmojiScanRanges) {
        bool open = false;
        for (UINT32 cp = scan.first; cp <= scan.last; ++cp) {
            UINT16 glyph = 0;
            if (FAILED(face->GetGlyphIndices(&cp, 1, &glyph)) || glyph == 0) {
                open = false;
                continue;
            }
            if (!open) {
                ranges.push_back(DWRITE_UNICODE_RANGE{cp, cp});
                open = true;
            } else {
                ranges.back().last = cp;
            }
        }
    }
    return ranges;
}

IDWriteFontFallback* BuildFontFallback(
    IDWriteFactory5* factory,
    IDWriteFontCollection* systemCollection,
    IDWriteFontCollection* emojiCollection,
    IDWriteFontFace* emojiFace) {
    ComPtr<IDWriteFactory2> factory2;
    if (FAILED(factory->QueryInterface(IID_PPV_ARGS(&factory2))) || !factory2) {
        return nullptr;
    }

    ComPtr<IDWriteFontFallback> systemFallback;
    if (FAILED(factory2->GetSystemFontFallback(&systemFallback)) || !systemFallback) {
        return nullptr;
    }

    ComPtr<IDWriteFontFallbackBuilder> builder;
    if (FAILED(factory2->CreateFontFallbackBuilder(&builder)) || !builder) {
        return nullptr;
    }

    const auto emojiRanges = BuildTwemojiRanges(emojiFace);
    if (emojiCollection && !emojiRanges.empty()) {
        const wchar_t* families[] = {L"Twemoji Mozilla"};
        builder->AddMapping(emojiRanges.data(), static_cast<UINT32>(emojiRanges.size()),
                            families, 1, emojiCollection, L"zh-CN", nullptr, 1.0f);
    }

    std::vector<DWRITE_UNICODE_RANGE> broadRanges;
    broadRanges.reserve(sizeof(kEmojiScanRanges) / sizeof(kEmojiScanRanges[0]));
    for (const auto& range : kEmojiScanRanges) {
        broadRanges.push_back(DWRITE_UNICODE_RANGE{range.first, range.last});
    }
    const wchar_t* systemEmojiFamilies[] = {L"Segoe UI Emoji"};
    builder->AddMapping(broadRanges.data(), static_cast<UINT32>(broadRanges.size()),
                        systemEmojiFamilies, 1, systemCollection, L"zh-CN", nullptr, 1.0f);
    builder->AddMappings(systemFallback.Get());

    IDWriteFontFallback* fallback = nullptr;
    if (FAILED(builder->CreateFontFallback(&fallback))) return nullptr;
    return fallback;
}

RendererState* CreateState(const std::wstring& fontPath) {
    // WIC uses COM. The TSF host and settings EXE normally initialize COM
    // already; tolerate callers that have not done so yet.
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    auto state = std::make_unique<RendererState>();

    ID2D1Factory* d2dRaw = nullptr;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, &d2dRaw)) || !d2dRaw) {
        return nullptr;
    }
    state->d2dFactory.Attach(d2dRaw);

    IDWriteFactory5* dwriteRaw = nullptr;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                   __uuidof(IDWriteFactory5),
                                   reinterpret_cast<IUnknown**>(&dwriteRaw))) ||
        !dwriteRaw) {
        return nullptr;
    }
    state->dwriteFactory.Attach(dwriteRaw);

    IWICImagingFactory* wicRaw = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IWICImagingFactory, reinterpret_cast<void**>(&wicRaw))) ||
        !wicRaw) {
        return nullptr;
    }
    state->wicFactory.Attach(wicRaw);

    if (FAILED(state->dwriteFactory->GetSystemFontCollection(
            &state->systemCollection, FALSE)) || !state->systemCollection) {
        return nullptr;
    }

    ComPtr<IDWriteFontCollection1> emojiCollection;
    ComPtr<IDWriteFontFace> emojiFace;
    if (!fontPath.empty()) {
        IDWriteFontFile* fontFileRaw = nullptr;
        if (SUCCEEDED(state->dwriteFactory->CreateFontFileReference(
                fontPath.c_str(), nullptr, &fontFileRaw)) && fontFileRaw) {
            ComPtr<IDWriteFontFile> fontFile;
            fontFile.Attach(fontFileRaw);
            IDWriteFontSetBuilder1* builderRaw = nullptr;
            if (SUCCEEDED(state->dwriteFactory->CreateFontSetBuilder(&builderRaw)) &&
                builderRaw && SUCCEEDED(builderRaw->AddFontFile(fontFile.Get()))) {
                ComPtr<IDWriteFontSetBuilder1> builder;
                builder.Attach(builderRaw);
                ComPtr<IDWriteFontSet> fontSet;
                if (SUCCEEDED(builder->CreateFontSet(&fontSet)) && fontSet &&
                    SUCCEEDED(state->dwriteFactory->CreateFontCollectionFromFontSet(
                        fontSet.Get(), &emojiCollection)) && emojiCollection) {
                    UINT32 familyIndex = 0;
                    BOOL exists = FALSE;
                    if (SUCCEEDED(emojiCollection->FindFamilyName(
                            L"Twemoji Mozilla", &familyIndex, &exists)) && exists) {
                        ComPtr<IDWriteFontFamily> family;
                        ComPtr<IDWriteFont> font;
                        if (SUCCEEDED(emojiCollection->GetFontFamily(familyIndex, &family)) &&
                            family &&
                            SUCCEEDED(family->GetFirstMatchingFont(
                                DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, &font)) && font) {
                            font->CreateFontFace(&emojiFace);
                        }
                    }
                }
            } else if (builderRaw) {
                builderRaw->Release();
            }
        }
    }

    IDWriteFontFallback* fallback = BuildFontFallback(
        state->dwriteFactory.Get(), state->systemCollection.Get(),
        emojiCollection.Get(), emojiFace.Get());
    if (fallback) state->fontFallback.Attach(fallback);
    return state.release();
}

}  // namespace

void initialize(const std::wstring& fontPath) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_state && g_fontPath == fontPath) return;
    RendererState* state = CreateState(fontPath);
    if (state) {
        g_state = state;
        g_fontPath = fontPath;
    }
}

bool containsEmoji(const std::wstring& text) {
    std::size_t index = 0;
    uint32_t cp = 0;
    while (NextCodepoint(text, index, cp)) {
        if (IsEmojiCodepoint(cp)) return true;
    }
    return false;
}

bool drawText(Gdiplus::Graphics& graphics,
              const std::wstring& text,
              const std::wstring& fontName,
              float fontSizePx,
              COLORREF color,
              const RECT& rect) {
    if (text.empty() || !containsEmoji(text)) return false;

    RendererState* state = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        state = g_state;
    }
    if (!state) return false;

    const int width = std::clamp<int>(rect.right - rect.left, 1, 4096);
    const int height = std::clamp<int>(rect.bottom - rect.top, 1, 512);
    IDWriteTextFormat* formatRaw = nullptr;
    const std::wstring family = fontName.empty() ? L"Microsoft YaHei UI" : fontName;
    if (FAILED(state->dwriteFactory->CreateTextFormat(
            family.c_str(), state->systemCollection.Get(),
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, std::max(1.0f, fontSizePx),
            L"zh-CN", &formatRaw)) || !formatRaw) {
        return false;
    }
    ComPtr<IDWriteTextFormat> format;
    format.Attach(formatRaw);
    format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    ComPtr<IDWriteTextFormat1> format1;
    if (state->fontFallback &&
        SUCCEEDED(format.As(&format1)) && format1) {
        format1->SetFontFallback(state->fontFallback.Get());
    }

    IDWriteTextLayout* layoutRaw = nullptr;
    if (FAILED(state->dwriteFactory->CreateTextLayout(
            text.c_str(), static_cast<UINT32>(text.size()),
            format1 ? format1.Get() : format.Get(),
            static_cast<FLOAT>(width), static_cast<FLOAT>(height), &layoutRaw)) ||
        !layoutRaw) {
        return false;
    }
    ComPtr<IDWriteTextLayout> layout;
    layout.Attach(layoutRaw);

    IWICBitmap* bitmapRaw = nullptr;
    if (FAILED(state->wicFactory->CreateBitmap(
            static_cast<UINT>(width), static_cast<UINT>(height),
            GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmapRaw)) ||
        !bitmapRaw) {
        return false;
    }
    ComPtr<IWICBitmap> bitmap;
    bitmap.Attach(bitmapRaw);

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                          D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ID2D1RenderTarget* rtRaw = nullptr;
    if (FAILED(state->d2dFactory->CreateWicBitmapRenderTarget(
            bitmap.Get(), &props, &rtRaw)) || !rtRaw) {
        return false;
    }
    ComPtr<ID2D1RenderTarget> rt;
    rt.Attach(rtRaw);

    ID2D1SolidColorBrush* brushRaw = nullptr;
    const D2D1_COLOR_F brushColor = D2D1::ColorF(
        GetRValue(color) / 255.0f, GetGValue(color) / 255.0f,
        GetBValue(color) / 255.0f, 1.0f);
    if (FAILED(rt->CreateSolidColorBrush(brushColor, &brushRaw)) || !brushRaw) {
        return false;
    }
    ComPtr<ID2D1SolidColorBrush> brush;
    brush.Attach(brushRaw);

    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    rt->DrawTextLayout(D2D1::Point2F(0.0f, 0.0f), layout.Get(), brush.Get(),
                       D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT |
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
    if (FAILED(rt->EndDraw())) return false;

    WICRect lockRect{0, 0, width, height};
    IWICBitmapLock* lockRaw = nullptr;
    if (FAILED(bitmap->Lock(&lockRect, WICBitmapLockRead, &lockRaw)) || !lockRaw) {
        return false;
    }
    ComPtr<IWICBitmapLock> lock;
    lock.Attach(lockRaw);
    UINT stride = 0;
    UINT dataSize = 0;
    BYTE* data = nullptr;
    if (FAILED(lock->GetStride(&stride)) ||
        FAILED(lock->GetDataPointer(&dataSize, &data)) ||
        !data || stride == 0 || dataSize < stride * static_cast<UINT>(height)) {
        return false;
    }

    std::vector<BYTE> pixels(data, data + dataSize);
    Gdiplus::Bitmap textBitmap(width, height, static_cast<INT>(stride),
                               PixelFormat32bppPARGB, pixels.data());
    if (textBitmap.GetLastStatus() != Gdiplus::Ok) return false;

    const Gdiplus::GraphicsState saved = graphics.Save();
    graphics.SetCompositingMode(Gdiplus::CompositingModeSourceOver);
    graphics.SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeNone);
    graphics.DrawImage(&textBitmap, static_cast<INT>(rect.left),
                       static_cast<INT>(rect.top), width, height);
    graphics.Restore(saved);
    return true;
}

}  // namespace pinyin_emoji
