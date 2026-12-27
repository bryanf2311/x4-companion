// One-shot edges per update(), driven by the test through gTouch.
#pragma once
#include <Arduino.h>
struct Touch { std::atomic<bool> down{false}, home{false}; std::atomic<float> x{0}, y{0}; };
extern Touch gTouch;
struct InputManager {
  bool was = false, pressed = false, released = false, wasHome = false, homeEdge = false;
  float x0 = 0, y0 = 0, x = 0, y = 0;
  void begin() {}
  void prepareForDeepSleep() {}
  void update() {
    const bool d = gTouch.down, h = gTouch.home;
    pressed = d && !was; released = !d && was; homeEdge = h && !wasHome;
    if (d) { x = gTouch.x; y = gTouch.y; }
    if (pressed) { x0 = x; y0 = y; }
    was = d; wasHome = h;
  }
  bool wasHomeKeyPressed() { return homeEdge; }
  bool wasTouchPressedAt(float& a, float& b) { a = x0; b = y0; return pressed; }
  bool isTouchHeldAt(float& a, float& b) { a = x; b = y; return was; }
  bool wasTouchReleased() { return released; }
  bool wasTouchTap(float& a, float& b) {
    a = x0; b = y0;
    return released && std::abs(x - x0) * 799 < 60 && std::abs(y - y0) * 479 < 60;
  }
};
