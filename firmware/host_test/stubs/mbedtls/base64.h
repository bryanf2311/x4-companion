#pragma once
#include <cstddef>
inline int mbedtls_base64_decode(unsigned char* o, size_t cap, size_t* n, const unsigned char* s, size_t len) {
  unsigned acc = 0; int bits = 0; *n = 0;
  for (size_t i = 0; i < len && s[i] != '='; ++i) {
    unsigned char c = s[i];
    int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
    if (v < 0) return -1;
    acc = acc << 6 | v; bits += 6;
    if (bits >= 8) { bits -= 8; if (*n >= cap) return -1; o[(*n)++] = acc >> bits; }
  }
  return 0;
}
