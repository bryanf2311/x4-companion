#pragma once
#include <cstdint>
struct BatteryMonitor { bool readPercentageChecked(uint16_t& p) { p = 84; return true; } };
