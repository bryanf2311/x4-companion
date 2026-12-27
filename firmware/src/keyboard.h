// On-screen keyboard for one line of text (Wi-Fi password, store address).
#pragma once
#include <FreeInkUI.h>

#include <string>

namespace companion {

class Keyboard {
 public:
  enum class Result { None, Changed, Submit };

  // `secret` hides the text behind dots until "Show" is tapped.
  void start(const std::string& initial, size_t maxLength, bool secret, const char* submitLabel);
  void draw(freeink::ui::DrawTarget& target) const;
  Result tap(int x, int y);
  const std::string& text() const { return text_; }

  // Where the key with this label is on the current layer (used by the tests).
  bool find(const char* label, int& x, int& y) const;

 private:
  struct Key {
    char label[6];
    int16_t x, y, w;
  };
  static constexpr int kMaxKeys = 40;
  int layout(Key* keys) const;

  std::string text_;
  size_t max_ = 0;
  char submit_[6] = {};
  bool secret_ = false;
  bool reveal_ = false;
  bool shift_ = false;
  uint8_t layer_ = 0;  // letters, numbers, more symbols
};

}  // namespace companion
