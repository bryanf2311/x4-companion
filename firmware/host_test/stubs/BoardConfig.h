#pragma once
#include <Arduino.h>
namespace BoardConfig {
struct Profile { struct { int8_t latch0 = 1; } power; };
inline Profile ACTIVE;
inline void holdPowerRails() { gPins[1] = HIGH; }
inline void driveReleasingHold(int p, int v) { gPins[p] = v; }
}
