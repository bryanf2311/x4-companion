#pragma once

// The reader behind Books, on the SDK's FreeInkBook engine: EPUB, and .txt/.md as
// a book of one chapter. Each chapter is laid out once into page files under
// /books/.cache/<book>/, so later page turns are one read and one draw. All
// working memory is taken on open and given back on close.

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

#include "notes.h"

namespace companion {

// How the text is set. Each value is a step, so it can be kept and cycled.
struct ReaderStyle {
  uint8_t size = 2;     // 0..4
  uint8_t spacing = 1;  // 0..2
  uint8_t margins = 1;  // 0..2
  bool justify = true;
};

class EpubReader {
 public:
  // `busy` is called before work that takes a while (laying out a chapter).
  void setBusy(void (*busy)()) { busy_ = busy; }
  void setStyle(const ReaderStyle& style) { style_ = style; }  // used by the next open()

  // Opens /books/<file> at the saved place. On failure error() says why.
  void open(const char* file);
  void close();
  bool isOpen() const;

  // One page forward (+1) or back (-1). False at either end of the book.
  bool turn(int delta);

  // Draws the page, its highlights and any selection into the 800x480 panel buffer.
  void draw(uint8_t* framebuffer, int width, int height, int widthBytes);

  const char* title() const;
  int percent() const;
  std::string pageText() const { return words_.empty() ? std::string() : textOf(0, static_cast<int>(words_.size()) - 1); }
  const char* error() const { return error_; }  // nullptr while all is well

  // Contents and jumping.
  int tocCount() const;
  const char* tocTitle(int i) const;
  int tocDepth(int i) const;
  int tocCurrent() const;  // the entry being read, or -1
  void goToc(int i);
  void goPercent(int percent);
  void goMark(const Mark& mark);

  // Bookmarks.
  bool bookmarked() const { return bookmarked_; }
  void toggleBookmark();
  std::vector<Mark> marks(const char* kind) const;
  void removeMark(const char* kind, uint32_t id);

  // Highlights. Points are logical 480x800 coordinates on the drawn page.
  bool select(int x, int y);  // the sentence under the point
  bool selectTo(int x, int y);  // stretch the selection to this word
  void clearSelection() { selFrom_ = selTo_ = -1; }
  bool selecting() const { return selFrom_ >= 0; }
  bool saveSelection();  // stores it and queues it for Readwise
  uint32_t highlightAt(int x, int y) const;  // its id, or 0

 private:
  struct State;
  struct Word {
    int16_t x0, x1, baseline;
    uint16_t sizePx;
    std::string text;
    uint32_t highlight = 0;  // id of the highlight covering it
  };
  bool loadChapter(int spine);
  void goTo(int spine, uint32_t at);
  void savePosition();
  void refreshPageState();
  int wordAt(int x, int y) const;
  std::string textOf(int from, int to) const;
  void matchHighlights();

  State* s_ = nullptr;
  const char* error_ = nullptr;
  void (*busy_)() = nullptr;
  ReaderStyle style_;
  std::vector<Word> words_;  // of the page last drawn
  int selFrom_ = -1, selTo_ = -1;
  bool bookmarked_ = false;
};

}  // namespace companion
