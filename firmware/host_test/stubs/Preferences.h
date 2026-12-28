// NVS stand-in: values last for the run.
#pragma once
#include <map>
#include <string>
inline std::map<std::string, int> gPrefs;
inline std::map<std::string, std::string> gPrefStrings;
struct Preferences {
  bool begin(const char*, bool) { return true; }
  void end() {}
  int getInt(const char* k, int d) { return gPrefs.count(k) ? gPrefs[k] : d; }
  void putInt(const char* k, int v) { gPrefs[k] = v; }
  // Arduino returns a String; std::string has the c_str() the firmware uses.
  std::string getString(const char* k, const char* d) { return gPrefStrings.count(k) ? gPrefStrings[k] : d; }
  void putString(const char* k, const char* v) { gPrefStrings[k] = v; }
};
