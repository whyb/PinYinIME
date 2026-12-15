// shared/emoji_text_renderer.h — Color emoji text rendering with a private
// Twemoji Mozilla font and DirectWrite fallback.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <gdiplus.h>

#include <string>

namespace pinyin_emoji {

// Loads the private font once per process. Safe to call repeatedly.
void initialize(const std::wstring& fontPath);

// Returns true when the text contains a codepoint that needs emoji fallback.
bool containsEmoji(const std::wstring& text);

// Draws emoji-containing text with DirectWrite color font support into the
// target GDI+ graphics. Returns false when the caller should use its normal
// GDI+ text path instead.
bool drawText(Gdiplus::Graphics& graphics,
              const std::wstring& text,
              const std::wstring& fontName,
              float fontSizePx,
              COLORREF color,
              const RECT& rect);

}  // namespace pinyin_emoji
