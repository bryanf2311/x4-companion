// Host stand-ins for the hardware the firmware touches. Real time, real threads.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#define SET_LOOP_TASK_STACK_SIZE(n)
#define LOW 0
#define HIGH 1
#define INPUT_PULLUP 2
#define OUTPUT 3
extern std::atomic<int> gPins[64];
struct Exit { const char* why; };  // thrown instead of restarting or sleeping
inline uint32_t millis() {
  static const auto t0 = std::chrono::steady_clock::now();
  return 1000 + std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
}
inline void delay(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
inline int digitalRead(int p) { return gPins[p]; }
inline void digitalWrite(int p, int v) { gPins[p] = v; }
inline void pinMode(int, int) {}
struct SerialStub {
  void begin(int) {}
  void println(const char*) {}
  void printf(const char*, ...) {}
};
extern SerialStub Serial;
