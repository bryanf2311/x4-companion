// In-RAM store of the latest message per app. Newest first.
#pragma once
#include <cstdint>
#include <cstring>

namespace companion {

constexpr int kMaxApps = 6;     // fits one list screen on the 800x480 panel
constexpr int kAppLen = 24;     // incl. NUL
constexpr int kTitleLen = 40;   // incl. NUL
constexpr int kBodyLen = 513;   // 512 chars + NUL

struct Message {
  char app[kAppLen];
  char title[kTitleLen];
  char body[kBodyLen];
};

class Store {
 public:
  int count() const { return count_; }
  const Message& at(int i) const { return items_[i]; }

  // Replaces the message for `app` (moving it to the front), or inserts a new
  // one at the front, evicting the oldest when full.
  void upsert(const char* app, const char* title, const char* body) {
    int idx = indexOf(app);
    if (idx < 0) {
      if (count_ < kMaxApps) {
        idx = count_++;
      } else {
        idx = count_ - 1;  // evict the oldest (last)
      }
    }
    for (int i = idx; i > 0; --i) items_[i] = items_[i - 1];  // shift to front
    Message& m = items_[0];
    copyTo(m.app, app, kAppLen);
    copyTo(m.title, title, kTitleLen);
    copyTo(m.body, body, kBodyLen);
  }

  int indexOf(const char* app) const {
    for (int i = 0; i < count_; ++i) {
      if (strncmp(items_[i].app, app, kAppLen - 1) == 0) return i;
    }
    return -1;
  }

 private:
  static void copyTo(char* dst, const char* src, size_t cap) {
    strncpy(dst, src ? src : "", cap - 1);
    dst[cap - 1] = '\0';
  }

  Message items_[kMaxApps];
  int count_ = 0;
};

}  // namespace companion
