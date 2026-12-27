// Minimal Logging.h for the SDK's FrontlightManager, which expects the firmware to
// provide LOG_INF / LOG_ERR with a tag and a printf-style format. Output goes to Serial.
#pragma once
#include <Arduino.h>

#define LOG_INF(tag, fmt, ...) Serial.printf("[%s] " fmt "\n", tag, ##__VA_ARGS__)
#define LOG_ERR(tag, fmt, ...) Serial.printf("[%s] ERROR " fmt "\n", tag, ##__VA_ARGS__)
