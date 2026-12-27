// Small drawing helpers shared by the system screens and .xte apps.
#pragma once
#include <FreeInkUI.h>

#include "icons.h"

namespace companion {

// Font slots of the display target.
enum : freeink::ui::FontId { FontSmall, FontBody, FontTitle, FontReader, FontHuge };

constexpr int kMargin = 20;
constexpr int kHeaderHeight = 84;

inline void drawString(freeink::ui::DrawTarget& t, freeink::ui::Rect r, const char* s, freeink::ui::FontId font,
                       freeink::ui::TextAlign align = freeink::ui::TextAlign::Left,
                       freeink::ui::Color color = freeink::ui::Color::Black, int lines = 1) {
  freeink::ui::TextStyle style;
  style.font = font;
  style.align = align;
  style.color = color;
  style.maxLines = static_cast<uint8_t>(lines);
  t.text(r, s, style);
}

inline int stringWidth(freeink::ui::DrawTarget& t, const char* s, freeink::ui::FontId font) {
  freeink::ui::TextStyle style;
  style.font = font;
  return t.measureText(font, s, style).width;
}

// A 1-bit image: rows padded to bytes, set bit = ink.
inline void drawBits(freeink::ui::DrawTarget& t, int x, int y, int w, int h, const uint8_t* bits,
                     freeink::ui::Color color = freeink::ui::Color::Black) {
  freeink::ui::BitmapRef ref;
  ref.data = bits;
  ref.width = static_cast<uint16_t>(w);
  ref.height = static_cast<uint16_t>(h);
  t.bitmap(freeink::ui::makeRect(x, y, w, h), ref, freeink::ui::BitmapMode::Center, freeink::ui::Paint::solid(color));
}

// Title band. `back` draws the back arrow; `right` is a short note on the right.
inline void drawTitleBar(freeink::ui::DrawTarget& t, int width, const char* title, const char* right, bool back) {
  using freeink::ui::makeRect;
  int x = kMargin;
  if (back) {
    drawBits(t, x + 12 - kIconPx / 2, kHeaderHeight / 2 - kIconPx / 2, kIconPx, kIconPx, kIconChevronLeft);
    x += 38;
  }
  int rightWidth = 0;
  if (right && *right) {
    rightWidth = stringWidth(t, right, FontSmall) + 12;
    drawString(t, makeRect(width - kMargin - rightWidth, 0, rightWidth, kHeaderHeight), right, FontSmall,
               freeink::ui::TextAlign::Right);
  }
  drawString(t, makeRect(x, 0, width - kMargin - rightWidth - x, kHeaderHeight), title, FontTitle);
  t.fill(makeRect(kMargin, kHeaderHeight - 3, width - 2 * kMargin, 3),
         freeink::ui::Paint::solid(freeink::ui::Color::Black));
}

}  // namespace companion
