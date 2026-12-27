// App model: apps pushed from the phone (list / text / status screens).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>

namespace companion {

constexpr int kMaxApps = 6;
constexpr int kMaxItems = 16;
constexpr int kMaxRows = 12;
constexpr int kIdLen = 24;
constexpr int kTitleLen = 40;
constexpr int kLabelLen = 48;
constexpr int kSubLen = 40;
constexpr int kKeyLen = 24;
constexpr int kValLen = 48;
constexpr int kBodyLen = 2048;

enum class Kind : uint8_t { None, List, Text, Status };

struct Item {
  char id[kIdLen];
  char label[kLabelLen];
  char sub[kSubLen];
};

struct Row {
  char key[kKeyLen];
  char value[kValLen];
};

struct AppSlot {
  bool used = false;
  Kind kind = Kind::None;
  uint32_t seq = 0;  // higher = updated more recently
  char id[kIdLen] = {};
  char title[kTitleLen] = {};
  uint8_t itemCount = 0;
  Item items[kMaxItems];
  uint8_t rowCount = 0;
  Row rows[kMaxRows];
  uint16_t bodyLen = 0;
  char body[kBodyLen] = {};
};

// Copies up to cap-1 bytes and always NUL-terminates. Null src becomes "".
inline void copyStr(char* dst, const char* src, size_t cap) {
  if (!src) src = "";
  size_t n = strnlen(src, cap - 1);
  memcpy(dst, src, n);
  dst[n] = '\0';
}

class AppStore {
 public:
  AppSlot* find(const char* id) {
    for (auto& s : slots_) {
      if (s.used && strcmp(s.id, id) == 0) return &s;
    }
    return nullptr;
  }

  // Returns a cleared slot for `id`, reusing it if present, else a free slot,
  // else evicting the least recently updated app.
  AppSlot* acquire(const char* id) {
    AppSlot* a = find(id);
    if (!a) {
      for (auto& s : slots_) {
        if (!s.used) {
          a = &s;
          break;
        }
      }
    }
    if (!a) {
      a = &slots_[0];
      for (auto& s : slots_) {
        if (s.seq < a->seq) a = &s;
      }
    }
    a->used = true;
    a->seq = nextSeq_++;
    copyStr(a->id, id, kIdLen);
    a->kind = Kind::None;
    a->title[0] = '\0';
    a->itemCount = 0;
    a->rowCount = 0;
    a->bodyLen = 0;
    a->body[0] = '\0';
    return a;
  }

  bool remove(const char* id) {
    AppSlot* a = find(id);
    if (!a) return false;
    a->used = false;
    return true;
  }

  // Fills `out` with used apps, most recently updated first.
  int ordered(AppSlot** out, int cap) {
    int n = 0;
    for (auto& s : slots_) {
      if (s.used && n < cap) out[n++] = &s;
    }
    for (int i = 1; i < n; ++i) {
      for (int j = i; j > 0 && out[j]->seq > out[j - 1]->seq; --j) {
        std::swap(out[j], out[j - 1]);
      }
    }
    return n;
  }

 private:
  AppSlot slots_[kMaxApps];
  uint32_t nextSeq_ = 1;
};

extern AppStore gApps;

}  // namespace companion
