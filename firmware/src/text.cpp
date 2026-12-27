#include "text.h"

#include <cstring>

namespace companion {

size_t decodeUtf8(const char* s, size_t n, uint32_t& cp) {
  const auto at = [&](size_t i) { return i < n ? static_cast<uint8_t>(s[i]) : 0; };
  const uint8_t c = at(0);
  const auto tail = [&](size_t i) { return (at(i) & 0xC0) == 0x80; };
  if (c < 0x80) {
    cp = c;
    return 1;
  }
  if ((c & 0xE0) == 0xC0 && tail(1)) {
    cp = ((c & 0x1Fu) << 6) | (at(1) & 0x3Fu);
    return 2;
  }
  if ((c & 0xF0) == 0xE0 && tail(1) && tail(2)) {
    cp = ((c & 0x0Fu) << 12) | ((at(1) & 0x3Fu) << 6) | (at(2) & 0x3Fu);
    return 3;
  }
  if ((c & 0xF8) == 0xF0 && tail(1) && tail(2) && tail(3)) {
    cp = ((c & 0x07u) << 18) | ((at(1) & 0x3Fu) << 12) | ((at(2) & 0x3Fu) << 6) | (at(3) & 0x3Fu);
    return 4;
  }
  cp = 0xFFFD;  // stray byte
  return 1;
}

const char* displayText(uint32_t cp, char buf[4]) {
  switch (cp) {
    case '\t': case 0xA0: case 0x202F: return " ";
    case 0x2018: case 0x2019: case 0x201A: case 0x2032: return "'";
    case 0x201C: case 0x201D: case 0x201E: case 0x2033: return "\"";
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2212: return "-";
    case 0x2014: case 0x2015: return "--";
    case 0x2022: case 0x25CF: return "\xC2\xB7";  // middle dot
    case 0x2026: return "...";
    case 0x2190: return "<-";
    case 0x2192: return "->";
    case 0x20AC: return "EUR";
    case 0x2122: return "(TM)";
    case 0xAD: case 0xFEFF: return "";
    default: break;
  }
  if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) return "";
  if (cp < 0x7F) {
    buf[0] = static_cast<char>(cp);
    buf[1] = '\0';
    return buf;
  }
  if (cp <= 0x17F) {
    buf[0] = static_cast<char>(0xC0 | (cp >> 6));
    buf[1] = static_cast<char>(0x80 | (cp & 0x3F));
    buf[2] = '\0';
    return buf;
  }
  if (cp >= 0x2000 && cp <= 0x200A) return " ";                    // typographic spaces
  if (cp >= 0x200B && cp <= 0x200F) return "";                     // zero width
  if (cp >= 0x2300 && cp <= 0x2BFF) return "";                     // symbols, dingbats
  if ((cp >= 0xFE00 && cp <= 0xFE0F) || cp >= 0x1F000) return "";  // emoji
  return "?";
}

void copyDisplay(char* dst, const char* src, size_t cap, bool keepNewlines) {
  size_t o = 0;
  const size_t n = src ? strlen(src) : 0;
  for (size_t i = 0; i < n;) {
    uint32_t cp;
    i += decodeUtf8(src + i, n - i, cp);
    char buf[4];
    const char* t = displayText(cp, buf);
    if (cp == '\n') t = keepNewlines ? "\n" : " ";
    const size_t len = strlen(t);
    if (o + len >= cap) break;
    memcpy(dst + o, t, len);
    o += len;
  }
  dst[o] = '\0';
}

}  // namespace companion
