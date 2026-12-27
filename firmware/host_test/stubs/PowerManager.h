#pragma once
#include <BoardConfig.h>
namespace freeink { struct PowerManager {
  static void waitForPowerButtonRelease() {}
  static void powerDownRailsForSleep() {}
  [[noreturn]] static void deepSleepUntilPowerButton() { throw Exit{gPins[1] ? "sleep" : "off"}; }
}; }
