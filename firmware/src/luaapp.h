// Runs the device half (main.lua) of an installed .xte app in a restricted Lua state.
#pragma once
#include <ArduinoJson.h>
#include <FreeInkUI.h>

#include <string>

#include "bundle.h"

struct lua_State;

namespace companion {

// What an app may ask the system for.
struct LuaHost {
  virtual ~LuaHost() = default;
  virtual bool phoneConnected() = 0;
  virtual void phoneSend(const char* appId, const std::string& json) = 0;
  virtual bool httpGet(const std::string& url, int& status, std::string& body, std::string& err) = 0;
};

class LuaApp {
 public:
  static constexpr size_t kMemoryLimit = 256 * 1024;
  static constexpr uint32_t kTimeLimitMs = 2000;

  ~LuaApp() { stop(); }
  bool start(const AppInfo& info, LuaHost& host);  // runs main.lua and on_open()
  void stop();                                      // runs on_close()
  bool running() const { return L_ != nullptr && error_.empty(); }
  const AppInfo& info() const { return info_; }
  const std::string& error() const { return error_; }  // set once the app has failed

  void draw(freeink::ui::DrawTarget& target);
  void button(const char* name);
  void tap(int x, int y);
  void hold(int x, int y);  // a touch held still
  bool back();  // true: the app handled it and stays open
  void message(const std::string& json);
  void phone(bool connected);
  void poll(uint32_t now);  // fires on_timer()

  bool takeRedraw();
  bool wantsExit() const { return exit_; }

 private:
  friend struct LuaApi;
  template <typename F>
  bool protect(F&& body);  // runs `body` under pcall with the time limit
  template <typename F>
  bool call(const char* name, F&& pushArgs, int results = 0);

  lua_State* L_ = nullptr;
  LuaHost* host_ = nullptr;
  freeink::ui::DrawTarget* target_ = nullptr;  // only during draw()
  AppInfo info_{};
  std::string error_;
  JsonDocument store_;
  size_t used_ = 0;
  uint32_t deadline_ = 0;
  uint32_t timerAt_ = 0;
  bool redraw_ = false;
  bool exit_ = false;
};

}  // namespace companion
