// Text the panel fonts can draw: UTF-8 decoding and mapping to U+0020..U+017F.
#pragma once
#include <cstddef>
#include <cstdint>

namespace companion {

// Decodes one codepoint from s[0..n). Returns bytes consumed (at least 1).
size_t decodeUtf8(const char* s, size_t n, uint32_t& cp);

// Printable replacement for `cp` as UTF-8: "" to drop it, "?" when unsupported.
// `buf` backs the result for codepoints that map to themselves.
const char* displayText(uint32_t cp, char buf[4]);

// Copies src as displayable UTF-8. Always NUL-terminates, never splits a character.
void copyDisplay(char* dst, const char* src, size_t cap, bool keepNewlines = false);

}  // namespace companion
