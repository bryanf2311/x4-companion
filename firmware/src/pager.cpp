#include "pager.h"

#include <SDCardManager.h>

#include <cstring>

#include "text.h"

namespace companion {
namespace {

// Longest stretch of source text one page can use. Loop task only.
constexpr size_t kRaw = 4096;
char raw[kRaw];

size_t readRaw(const TextSource& src, size_t start, size_t want) {
  if (src.path) {
    FsFile f = SdMan.open(src.path, O_RDONLY);
    if (!f) return 0;
    int n = f.seekSet(start) ? f.read(raw, want) : 0;
    f.close();
    return n > 0 ? static_cast<size_t>(n) : 0;
  }
  if (!src.mem || start >= src.memLen) return 0;
  const size_t n = src.memLen - start < want ? src.memLen - start : want;
  memcpy(raw, src.mem + start, n);
  return n;
}

}  // namespace

size_t sourceSize(const TextSource& src) {
  if (!src.path) return src.memLen;
  FsFile f = SdMan.open(src.path, O_RDONLY);
  if (!f) return 0;
  size_t size = f.fileSize();
  f.close();
  return size;
}

bool readPage(const TextSource& src, size_t start, const PageLayout& layout, char* out, size_t outCap,
              size_t& next) {
  out[0] = '\0';
  next = start;
  const size_t got = readRaw(src, start, kRaw);
  if (got == 0) return false;

  size_t i = 0;  // read position in raw
  size_t o = 0;  // write position in out
  // A saved position can land inside a character: skip its tail bytes.
  while (i < got && i < 3 && (static_cast<uint8_t>(raw[i]) & 0xC0) == 0x80) ++i;
  while (i < got && (raw[i] == '\n' || raw[i] == '\r')) ++i;  // no blank lines at the top

  bool blank = false;    // the last line was empty
  bool wrapped = false;  // this line continues the previous one
  for (int line = 0; line < layout.lines && i < got;) {
    const size_t lineStart = o;
    size_t breakIn = 0, breakOut = 0;
    bool hasBreak = false, ended = false;
    int width = 0;
    while (i < got) {
      uint32_t cp;
      const size_t used = decodeUtf8(raw + i, got - i, cp);
      if (cp == '\n') {
        i += used;
        ended = true;
        break;
      }
      char buf[4];
      const char* text = displayText(cp, buf);
      const bool space = text[0] == ' ';
      if (space && wrapped && o == lineStart) {  // no space at the start of a wrapped line
        i += used;
        continue;
      }
      int adv = 0;
      const size_t len = strlen(text);
      for (size_t k = 0; k < len;) {
        uint32_t c;
        k += decodeUtf8(text + k, len - k, c);
        adv += layout.advance(c);
      }
      if (width + adv > layout.width && o > lineStart) {
        if (space) {
          i += used;
        } else if (hasBreak) {
          i = breakIn;
          o = breakOut;
        }
        break;
      }
      if (o + len + 2 > outCap) break;
      if (space) {
        hasBreak = true;
        breakIn = i + used;
        breakOut = o;
      }
      memcpy(out + o, text, len);
      o += len;
      width += adv;
      i += used;
    }
    if (o + 2 > outCap) break;
    const bool empty = o == lineStart;
    if (ended && empty && (blank || wrapped)) {  // collapse runs of blank lines
      wrapped = false;
      continue;
    }
    blank = empty;
    wrapped = !ended;
    out[o++] = '\n';
    ++line;
  }
  out[o] = '\0';
  while (i < got && (raw[i] == '\n' || raw[i] == '\r')) ++i;
  next = start + (i > 0 ? i : 1);
  return true;
}

size_t previousPage(const TextSource& src, size_t start, const PageLayout& layout) {
  if (start == 0) return 0;
  const size_t back = kRaw - 1;
  size_t at = start > back ? start - back : 0;
  if (at > 0) {  // begin on a line or word, not in the middle of one
    const size_t got = readRaw(src, at, start - at);
    size_t skip = 0;
    while (skip < got && raw[skip] != '\n' && skip < got / 4) ++skip;
    if (skip >= got / 4) {
      skip = 0;
      while (skip < got && raw[skip] != ' ') ++skip;
    }
    if (skip < got) at += skip + 1;
  }
  static char scratch[kPageCap];
  for (;;) {
    size_t next;
    if (!readPage(src, at, layout, scratch, sizeof scratch, next) || next >= start) return at;
    at = next;
  }
}

}  // namespace companion
