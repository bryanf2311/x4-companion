#include "keyboard.h"

#include <cstdio>
#include <cstring>

#include "draw.h"

namespace companion {
namespace {

using freeink::ui::Color;
using freeink::ui::makeRect;
using freeink::ui::Paint;
using freeink::ui::TextAlign;

constexpr int kKeyWidth = 48;  // ten keys across the 480 px screen
constexpr int kKeyHeight = 74;
constexpr int kTop = 470;
constexpr int kFieldY = 180;

// Between them the two symbol layers hold every printable ASCII symbol.
const char* const kRows[3][3] = {
    {"qwertyuiop", "asdfghjkl", "zxcvbnm"},
    {"1234567890", "@#$%&*-+()", "!\"':;/?"},
    {"[]{}<>^~`|", "\\_", ""},
};

}  // namespace

void Keyboard::start(const std::string& initial, size_t maxLength, bool secret, const char* submitLabel) {
  text_ = initial;
  max_ = maxLength;
  secret_ = secret;
  reveal_ = shift_ = false;
  layer_ = 0;
  snprintf(submit_, sizeof submit_, "%s", submitLabel);
}

int Keyboard::layout(Key* keys) const {
  int n = 0;
  const auto add = [&](const char* label, int x, int y, int w) {
    Key& k = keys[n++];
    snprintf(k.label, sizeof k.label, "%s", label);
    k.x = static_cast<int16_t>(x);
    k.y = static_cast<int16_t>(y);
    k.w = static_cast<int16_t>(w);
  };
  for (int row = 0; row < 3; ++row) {
    const char* chars = kRows[layer_][row];
    const int count = static_cast<int>(strlen(chars));
    int x = (480 - count * kKeyWidth) / 2;
    for (int i = 0; i < count; ++i, x += kKeyWidth) {
      char c = chars[i];
      if (layer_ == 0 && shift_) c = static_cast<char>(c - 'a' + 'A');
      const char label[2] = {c, '\0'};
      add(label, x, kTop + row * kKeyHeight, kKeyWidth);
    }
  }
  const int third = kTop + 2 * kKeyHeight;
  add(layer_ == 0 ? "Aa" : layer_ == 1 ? "#+=" : "123", 0, third, 72);
  add("Del", 408, third, 72);

  const int bottom = kTop + 3 * kKeyHeight;
  add(layer_ == 0 ? "123" : "abc", 0, bottom, 72);
  add(",", 72, bottom, 48);
  add("space", 120, bottom, layer_ == 0 ? 192 : 144);
  if (layer_ != 0) add("=", 264, bottom, 48);
  add(".", 312, bottom, 48);
  add(submit_, 360, bottom, 120);
  if (secret_) add(reveal_ ? "Hide" : "Show", 372, kFieldY + 84, 88);
  return n;
}

void Keyboard::draw(freeink::ui::DrawTarget& target) const {
  const auto field = makeRect(20, kFieldY, 440, 68);
  target.stroke(field, Paint::solid(Color::Black), 3, 12);
  std::string shown = secret_ && !reveal_ ? std::string(text_.size(), '*') : text_;
  shown += '_';
  // Keep the end, where the typing happens, in view.
  while (shown.size() > 1 && stringWidth(target, shown.c_str(), FontBody) > field.width - 28) shown.erase(0, 1);
  drawString(target, makeRect(field.x + 14, field.y, field.width - 24, field.height), shown.c_str(), FontBody,
             TextAlign::Left, Color::Black, 1);
  char count[24];
  snprintf(count, sizeof count, "%u characters", static_cast<unsigned>(text_.size()));
  drawString(target, makeRect(20, kFieldY + 84, 240, 44), count, FontSmall, TextAlign::Left, Color::Black, 1);

  Key keys[kMaxKeys];
  const int n = layout(keys);
  for (int i = 0; i < n; ++i) {
    const Key& k = keys[i];
    const bool isField = k.y < kTop;
    const auto r = makeRect(k.x + 2, k.y + 2, k.w - 4, isField ? 40 : kKeyHeight - 6);
    const bool dark = !strcmp(k.label, submit_) || (shift_ && !strcmp(k.label, "Aa"));
    if (dark) target.fill(r, Paint::solid(Color::Black), 10);
    else target.stroke(r, Paint::solid(Color::Black), 2, 10);
    const bool word = strlen(k.label) > 1;
    drawString(target, r, k.label, word ? FontSmall : FontBody, TextAlign::Center,
               dark ? Color::White : Color::Black, 1);
  }
}

Keyboard::Result Keyboard::tap(int x, int y) {
  Key keys[kMaxKeys];
  const int n = layout(keys);
  for (int i = 0; i < n; ++i) {
    const Key& k = keys[i];
    const int height = k.y < kTop ? 44 : kKeyHeight;
    if (x < k.x || x >= k.x + k.w || y < k.y || y >= k.y + height) continue;
    const char* l = k.label;
    if (!strcmp(l, submit_)) return Result::Submit;
    if (!strcmp(l, "Show") || !strcmp(l, "Hide")) {
      reveal_ = !reveal_;
    } else if (!strcmp(l, "Aa")) {
      shift_ = !shift_;
    } else if (!strcmp(l, "Del")) {
      if (text_.empty()) return Result::None;
      // A whole UTF-8 character, in case the initial text had one.
      while (text_.size() > 1 && (static_cast<uint8_t>(text_.back()) & 0xC0) == 0x80) text_.pop_back();
      text_.pop_back();
    } else if (!strcmp(l, "123")) {
      layer_ = 1;
    } else if (!strcmp(l, "#+=")) {
      layer_ = 2;
    } else if (!strcmp(l, "abc")) {
      layer_ = 0;
    } else {
      if (text_.size() >= max_) return Result::None;
      text_ += !strcmp(l, "space") ? " " : l;
      shift_ = false;  // one capital, as on a phone
    }
    return Result::Changed;
  }
  return Result::None;
}

bool Keyboard::find(const char* label, int& x, int& y) const {
  Key keys[kMaxKeys];
  const int n = layout(keys);
  for (int i = 0; i < n; ++i) {
    if (strcmp(keys[i].label, label)) continue;
    x = keys[i].x + keys[i].w / 2;
    y = keys[i].y + 20;
    return true;
  }
  return false;
}

}  // namespace companion
