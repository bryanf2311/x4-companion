// Splits a text source into screen-sized pages. Works on an SD file or RAM.
#pragma once
#include <cstddef>

namespace companion {

struct TextSource {
  const char* path = nullptr;  // SD file path, when set
  const char* mem = nullptr;   // otherwise RAM text
  size_t memLen = 0;
};

constexpr size_t kPageRaw = 700;             // raw bytes per page (fits the body area)
constexpr size_t kPageCap = kPageRaw + 16;   // output buffer size
constexpr size_t kMaxPages = 1024;           // pages remembered for going back

size_t sourceSize(const TextSource& src);

// Reads the page that starts at byte `start`. Writes NUL-terminated text to
// `out` and the start of the following page to `next`.
bool readPage(const TextSource& src, size_t start, char* out, size_t outCap, size_t& next);

}  // namespace companion
