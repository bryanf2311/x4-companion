#pragma once

// The EPUB side of Books, on the SDK's FreeInkBook engine. Each chapter is laid
// out once into page files under /books/.cache/<book>/, so later page turns are
// one read and one draw. All working memory is taken on open and given back on close.

#include <stddef.h>
#include <stdint.h>

namespace companion {

class EpubReader {
 public:
  // `busy` is called before work that takes a while (laying out a chapter).
  void setBusy(void (*busy)()) { busy_ = busy; }

  // Opens /books/<file> at the saved place. On failure error() says why.
  void open(const char* file);
  void close();
  bool isOpen() const;

  // One page forward (+1) or back (-1). False at either end of the book.
  bool turn(int delta);

  // Draws the current page's text and pictures into the 800x480 panel buffer.
  void draw(uint8_t* framebuffer, int width, int height, int widthBytes);

  const char* title() const;
  int percent() const;
  const char* error() const { return error_; }  // nullptr while all is well

 private:
  struct State;
  bool loadChapter(int spine);
  void savePosition();

  State* s_ = nullptr;
  const char* error_ = nullptr;
  void (*busy_)() = nullptr;
};

}  // namespace companion
