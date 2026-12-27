#pragma once
extern int gLight;
struct FrontlightManager { void begin() {} void setBrightness(int v) { gLight = v; } void prepareForDeepSleep() {} };
