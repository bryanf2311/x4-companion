#include "pager.h"

#include <SDCardManager.h>

#include <cstdint>
#include <cstring>

namespace companion {

size_t sourceSize(const TextSource& src) {
  if (src.path) {
    FsFile f = SdMan.open(src.path, O_RDONLY);
    if (!f) return 0;
    size_t size = f.fileSize();
    f.close();
    return size;
  }
  return src.memLen;
}

bool readPage(const TextSource& src, size_t start, char* out, size_t outCap, size_t& next) {
  uint8_t raw[kPageRaw + 8];
  size_t got = 0;

  if (src.path) {
    FsFile f = SdMan.open(src.path, O_RDONLY);
    if (!f) return false;
    if (!f.seekSet(start)) {
      f.close();
      return false;
    }
    int n = f.read(raw, kPageRaw + 4);  // read a little past the page to find a break
    f.close();
    if (n < 0) return false;
    got = static_cast<size_t>(n);
  } else {
    if (start > src.memLen) start = src.memLen;
    got = src.memLen - start;
    if (got > kPageRaw + 4) got = kPageRaw + 4;
    memcpy(raw, src.mem + start, got);
  }

  // Cut at the last space or newline before the page limit, so words stay whole.
  size_t cut = got;
  if (got > kPageRaw) {
    cut = kPageRaw;
    for (size_t i = kPageRaw; i > kPageRaw / 2; --i) {
      if (raw[i - 1] == ' ' || raw[i - 1] == '\n') {
        cut = i;
        break;
      }
    }
  }
  // Never split a UTF-8 sequence: continuation bytes start with 10xxxxxx.
  while (cut > 1 && cut < got && (raw[cut] & 0xC0) == 0x80) --cut;
  if (cut == 0) cut = 1;

  // The panel font is ASCII only: map control bytes to spaces and non-ASCII to '?'.
  size_t o = 0;
  for (size_t i = 0; i < cut && o + 1 < outCap; ++i) {
    uint8_t c = raw[i];
    if (c == '\r') continue;
    if (c == '\n') {
      out[o++] = '\n';
    } else if (c == '\t' || c < 0x20) {
      out[o++] = ' ';
    } else if (c >= 0x80) {
      out[o++] = '?';
    } else {
      out[o++] = static_cast<char>(c);
    }
  }
  out[o] = '\0';
  next = start + cut;
  return true;
}

}  // namespace companion
