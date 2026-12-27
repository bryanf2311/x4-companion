// Lays a text source out into screen-sized pages. Works on an SD file or RAM.
#pragma once
#include <cstddef>
#include <cstdint>

namespace companion {

struct TextSource {
  const char* path = nullptr;  // SD file path, when set
  const char* mem = nullptr;   // otherwise RAM text
  size_t memLen = 0;
};

struct PageLayout {
  int width = 0;                     // px
  int lines = 0;                     // lines per page
  int (*advance)(uint32_t) = nullptr;  // glyph advance in px
};

constexpr size_t kPageCap = 4096;   // laid-out text of one page
constexpr size_t kMaxPages = 1024;  // page starts remembered for going back

size_t sourceSize(const TextSource& src);

// Lays out the page that starts at byte `start`: NUL-terminated text in `out`
// with one '\n' after every screen line, and the start of the following page
// in `next`. Returns false when there is nothing to read.
bool readPage(const TextSource& src, size_t start, const PageLayout& layout, char* out, size_t outCap,
              size_t& next);

// Start of the page before `start`. 0 at the beginning of the text.
size_t previousPage(const TextSource& src, size_t start, const PageLayout& layout);

}  // namespace companion
