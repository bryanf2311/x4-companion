// NVS stand-in: values last for the run.
#pragma once
#include <map>
#include <string>
inline std::map<std::string, int> gPrefs;
struct Preferences {
  bool begin(const char*, bool) { return true; }
  void end() {}
  int getInt(const char* k, int d) { return gPrefs.count(k) ? gPrefs[k] : d; }
  void putInt(const char* k, int v) { gPrefs[k] = v; }
};
