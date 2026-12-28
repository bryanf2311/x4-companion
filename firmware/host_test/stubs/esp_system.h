#pragma once
#include <Arduino.h>
enum esp_reset_reason_t { ESP_RST_POWERON, ESP_RST_BROWNOUT, ESP_RST_SW, ESP_RST_PANIC, ESP_RST_INT_WDT, ESP_RST_TASK_WDT, ESP_RST_WDT, ESP_RST_DEEPSLEEP };
inline esp_reset_reason_t esp_reset_reason() { return ESP_RST_POWERON; }
inline uint32_t esp_random() { static uint32_t n = 1000; return ++n; }
[[noreturn]] inline void esp_restart() { throw Exit{"restart"}; }
