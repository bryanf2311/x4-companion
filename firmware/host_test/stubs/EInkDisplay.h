// The panel shows `glass`, which only changes on a refresh, like the real one.
#pragma once
#include <Arduino.h>
struct EInkDisplay {
  enum RefreshMode { FULL_REFRESH, HALF_REFRESH, FAST_REFRESH };
  uint8_t fb[48000], glass[48000];
  std::atomic<int> refreshes{0}, fulls{0};
  EInkDisplay(int, int, int, int, int, int) { memset(fb, 255, sizeof fb); memset(glass, 255, sizeof glass); }
  void begin() {}
  uint8_t* getFrameBuffer() { return fb; }
  int getDisplayWidth() { return 800; }
  int getDisplayHeight() { return 480; }
  int getDisplayWidthBytes() { return 100; }
  void displayBuffer(RefreshMode m, bool = false) {
    memcpy(glass, fb, sizeof fb);
    delay(m == FULL_REFRESH ? 600 : 300);
    if (m == FULL_REFRESH) fulls++;
    refreshes++;
  }
  void displayBufferAsync(RefreshMode m) { displayBuffer(m); }
  void deepSleep() {}
};
