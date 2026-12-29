#include "luaapp.h"

#include <Arduino.h>
#include <SDCardManager.h>

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <vector>

// This toolchain's <limits.h> hides the long long limits from C++; Lua needs them.
#include <climits>
#ifndef LLONG_MAX
#define LLONG_MAX __LONG_LONG_MAX__
#define LLONG_MIN (-__LONG_LONG_MAX__ - 1LL)
#define ULLONG_MAX (__LONG_LONG_MAX__ * 2ULL + 1ULL)
#endif

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

#include "draw.h"
#include "text.h"

namespace companion {

using freeink::ui::Color;
using freeink::ui::makeRect;
using freeink::ui::Paint;
using freeink::ui::TextAlign;

// The functions apps can call. Lua errors longjmp out of these, so they keep no
// objects with destructors alive across calls that can fail.
struct LuaApi {
  static LuaApp& app(lua_State* L) {
    LuaApp* a;
    memcpy(&a, lua_getextraspace(L), sizeof a);
    return *a;
  }

  static void* alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    auto* a = static_cast<LuaApp*>(ud);
    const size_t old = ptr ? osize : 0;
    if (nsize == 0) {
      free(ptr);
      a->used_ -= old;
      return nullptr;
    }
    if (nsize > old && a->used_ - old + nsize > LuaApp::kMemoryLimit) return nullptr;
#ifdef ESP_PLATFORM
    void* p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM);
    if (!p) p = realloc(ptr, nsize);  // no PSRAM: small apps still run
#else
    void* p = realloc(ptr, nsize);
#endif
    if (p) a->used_ = a->used_ - old + nsize;
    return p;
  }

  static void hook(lua_State* L, lua_Debug*) {
    if (static_cast<int32_t>(millis() - app(L).deadline_) < 0) return;
    lua_sethook(L, hook, LUA_MASKCOUNT, 1);  // keep failing, so pcall cannot trap it
    luaL_error(L, "app took too long");
  }

  static freeink::ui::DrawTarget& target(lua_State* L) {
    auto* t = app(L).target_;
    if (!t) luaL_error(L, "drawing only works inside draw()");
    return *t;
  }
  static int intArg(lua_State* L, int i) {
    const lua_Number v = luaL_checknumber(L, i);
    return v < -2000 ? -2000 : v > 2000 ? 2000 : static_cast<int>(v);
  }
  static const char* optString(lua_State* L, int table, const char* key, const char* fallback) {
    if (!lua_istable(L, table)) return fallback;
    lua_getfield(L, table, key);
    const char* v = lua_isstring(L, -1) ? lua_tostring(L, -1) : fallback;
    lua_pop(L, 1);  // the string stays referenced by the table
    return v;
  }
  static int optInt(lua_State* L, int table, const char* key, int fallback) {
    if (!lua_istable(L, table)) return fallback;
    lua_getfield(L, table, key);
    const int v = lua_isnumber(L, -1) ? static_cast<int>(lua_tonumber(L, -1)) : fallback;
    lua_pop(L, 1);
    return v;
  }
  static bool optBool(lua_State* L, int table, const char* key) {
    if (!lua_istable(L, table)) return false;
    lua_getfield(L, table, key);
    const bool v = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return v;
  }
  static Color colorOf(const char* name) {
    if (!strcmp(name, "white")) return Color::White;
    if (!strcmp(name, "light")) return Color::LightGray;
    if (!strcmp(name, "dark")) return Color::DarkGray;
    return Color::Black;
  }
  static void require(lua_State* L, uint8_t permission, const char* name) {
    if (!(app(L).info_.permissions & permission)) luaL_error(L, "needs the \"%s\" permission", name);
  }

  static int uiText(lua_State* L) {
    auto& t = target(L);
    const auto r = makeRect(intArg(L, 1), intArg(L, 2), intArg(L, 3), intArg(L, 4));
    static char shown[1024];
    copyDisplay(shown, luaL_tolstring(L, 5, nullptr), sizeof shown, true);
    const char* font = optString(L, 6, "font", "body");
    const char* align = optString(L, 6, "align", "left");
    freeink::ui::FontId id = FontBody;
    if (!strcmp(font, "small")) id = FontSmall;
    else if (!strcmp(font, "title")) id = FontTitle;
    else if (!strcmp(font, "reader")) id = FontReader;
    else if (!strcmp(font, "huge")) id = FontHuge;
    const TextAlign a = !strcmp(align, "center") ? TextAlign::Center
                        : !strcmp(align, "right") ? TextAlign::Right
                                                  : TextAlign::Left;
    int lines = optInt(L, 6, "lines", 1);
    lines = lines < 1 ? 1 : lines > 16 ? 16 : lines;
    drawString(t, r, shown, id, a, colorOf(optString(L, 6, "color", "black")), lines);
    return 0;
  }

  static int uiRect(lua_State* L) {
    auto& t = target(L);
    const auto r = makeRect(intArg(L, 1), intArg(L, 2), intArg(L, 3), intArg(L, 4));
    const Color c = colorOf(optString(L, 5, "color", "black"));
    int radius = optInt(L, 5, "radius", 0);
    radius = radius < 0 ? 0 : radius > 100 ? 100 : radius;
    if (r.width > 960 || r.height > 1600) return 0;
    if (optBool(L, 5, "fill")) {
      const bool gray = c == Color::LightGray || c == Color::DarkGray;
      t.fill(r, gray ? Paint::dither(c) : Paint::solid(c), radius);
    } else {
      int width = optInt(L, 5, "width", 2);
      width = width < 1 ? 1 : width > 20 ? 20 : width;
      t.stroke(r, Paint::solid(c), width, radius);
    }
    return 0;
  }

  static int uiLine(lua_State* L) {
    auto& t = target(L);
    const freeink::ui::Point a{static_cast<int16_t>(intArg(L, 1)), static_cast<int16_t>(intArg(L, 2))};
    const freeink::ui::Point b{static_cast<int16_t>(intArg(L, 3)), static_cast<int16_t>(intArg(L, 4))};
    int width = static_cast<int>(luaL_optnumber(L, 5, 2));
    width = width < 1 ? 1 : width > 20 ? 20 : width;
    t.line(a, b, width, Paint::solid(Color::Black));
    return 0;
  }

  // Loads and draws one image; returns an error text without raising.
  static const char* image(LuaApp& a, int x, int y, const char* name, Color color) {
    if (strstr(name, "..") || name[0] == '/') return "bad image name";
    char path[96];
    snprintf(path, sizeof path, "/apps/%s/%s", a.info_.id, name);
    FsFile f = SdMan.open(path, O_RDONLY);
    if (!f) return "no such image";
    uint8_t head[4];
    if (f.read(head, 4) != 4) {
      f.close();
      return "bad image";
    }
    const int w = head[0] | head[1] << 8, h = head[2] | head[3] << 8;
    const int bytes = (w + 7) / 8 * h;
    if (w < 1 || h < 1 || w > 480 || h > 800) {
      f.close();
      return "bad image";
    }
    std::vector<uint8_t> bits(bytes);
    const bool ok = f.read(bits.data(), bytes) == bytes;
    f.close();
    if (!ok) return "bad image";
    drawBits(*a.target_, x, y, w, h, bits.data(), color);
    return nullptr;
  }

  static int uiImage(lua_State* L) {
    target(L);
    const int x = intArg(L, 1), y = intArg(L, 2);
    const char* err = image(app(L), x, y, luaL_checkstring(L, 3), colorOf(luaL_optstring(L, 4, "black")));
    if (err) return luaL_error(L, "%s", err);
    return 0;
  }

  static int uiHeader(lua_State* L) {
    auto& t = target(L);
    static char shown[96];
    copyDisplay(shown, luaL_tolstring(L, 1, nullptr), sizeof shown);
    drawTitleBar(t, 480, shown, nullptr, true);
    return 0;
  }

  static int uiRedraw(lua_State* L) {
    app(L).redraw_ = true;
    return 0;
  }
  static int appExit(lua_State* L) {
    app(L).exit_ = true;
    return 0;
  }
  static int appTimer(lua_State* L) {
    lua_Number ms = luaL_checknumber(L, 1);
    if (ms < 1000) ms = 1000;
    if (ms > 86400000) ms = 86400000;
    app(L).timerAt_ = millis() + static_cast<uint32_t>(ms);
    if (!app(L).timerAt_) app(L).timerAt_ = 1;
    return 0;
  }

  static int storeGet(lua_State* L) {
    require(L, PermStorage, "storage");
    JsonVariantConst v = app(L).store_[luaL_checkstring(L, 1)];
    if (v.is<bool>()) lua_pushboolean(L, v.as<bool>());
    else if (v.is<long long>()) lua_pushinteger(L, v.as<long long>());
    else if (v.is<double>()) lua_pushnumber(L, v.as<double>());
    else if (v.is<const char*>()) lua_pushstring(L, v.as<const char*>());
    else lua_pushnil(L);
    return 1;
  }

  static bool persist(LuaApp& a) {
    if (measureJson(a.store_) > 4096) return false;
    std::string out;
    serializeJson(a.store_, out);
    SdMan.ensureDirectoryExists("/apps-data");
    char path[64];
    snprintf(path, sizeof path, "/apps-data/%s.json", a.info_.id);
    FsFile f = SdMan.open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (!f) return false;
    const bool ok = f.write(out.data(), out.size()) == out.size();
    f.close();
    return ok;
  }

  static int storeSet(lua_State* L) {
    require(L, PermStorage, "storage");
    LuaApp& a = app(L);
    const char* key = luaL_checkstring(L, 1);
    switch (lua_type(L, 2)) {
      case LUA_TNIL: a.store_.remove(key); break;
      case LUA_TBOOLEAN: a.store_[std::string(key)] = static_cast<bool>(lua_toboolean(L, 2)); break;
      case LUA_TNUMBER:
        if (lua_isinteger(L, 2)) a.store_[std::string(key)] = static_cast<long long>(lua_tointeger(L, 2));
        else a.store_[std::string(key)] = static_cast<double>(lua_tonumber(L, 2));
        break;
      case LUA_TSTRING: a.store_[std::string(key)] = std::string(lua_tostring(L, 2)); break;
      default: return luaL_error(L, "only strings, numbers and booleans can be stored");
    }
    if (!persist(a)) return luaL_error(L, "could not save (limit is 4 KB)");
    return 0;
  }

  static void toJson(lua_State* L, int i, JsonVariant out, int depth) {
    switch (lua_type(L, i)) {
      case LUA_TBOOLEAN: out.set(static_cast<bool>(lua_toboolean(L, i))); break;
      case LUA_TNUMBER:
        if (lua_isinteger(L, i)) out.set(static_cast<long long>(lua_tointeger(L, i)));
        else out.set(static_cast<double>(lua_tonumber(L, i)));
        break;
      case LUA_TSTRING: out.set(std::string(lua_tostring(L, i))); break;
      case LUA_TTABLE: {
        if (depth > 6 || !lua_checkstack(L, 4)) return;
        const int t = lua_absindex(L, i);
        const size_t n = lua_rawlen(L, t);
        if (n > 0) {
          JsonArray list = out.to<JsonArray>();
          for (size_t k = 1; k <= n && k <= 64; ++k) {
            lua_rawgeti(L, t, k);
            toJson(L, -1, list.add<JsonVariant>(), depth + 1);
            lua_pop(L, 1);
          }
        } else {
          JsonObject object = out.to<JsonObject>();
          lua_pushnil(L);
          while (lua_next(L, t)) {
            if (lua_type(L, -2) == LUA_TSTRING) {
              toJson(L, -1, object[std::string(lua_tostring(L, -2))].to<JsonVariant>(), depth + 1);
            }
            lua_pop(L, 1);
          }
        }
        break;
      }
      default: break;
    }
  }

  static void fromJson(lua_State* L, JsonVariantConst v, int depth) {
    luaL_checkstack(L, 4, "data too deep");
    if (v.is<bool>()) {
      lua_pushboolean(L, v.as<bool>());
    } else if (v.is<long long>()) {
      lua_pushinteger(L, v.as<long long>());
    } else if (v.is<double>()) {
      lua_pushnumber(L, v.as<double>());
    } else if (v.is<const char*>()) {
      lua_pushstring(L, v.as<const char*>());
    } else if (v.is<JsonArrayConst>() && depth < 8) {
      lua_newtable(L);
      int k = 1;
      for (JsonVariantConst e : v.as<JsonArrayConst>()) {
        fromJson(L, e, depth + 1);
        lua_rawseti(L, -2, k++);
      }
    } else if (v.is<JsonObjectConst>() && depth < 8) {
      lua_newtable(L);
      for (JsonPairConst p : v.as<JsonObjectConst>()) {
        fromJson(L, p.value(), depth + 1);
        lua_setfield(L, -2, p.key().c_str());
      }
    } else {
      lua_pushnil(L);
    }
  }

  static bool send(lua_State* L) {
    LuaApp& a = app(L);
    JsonDocument doc;
    toJson(L, 1, doc.to<JsonVariant>(), 0);
    if (measureJson(doc) > 900) return false;
    std::string out;
    serializeJson(doc, out);
    a.host_->phoneSend(a.info_.id, out);
    return true;
  }
  static int phoneSend(lua_State* L) {
    require(L, PermPhone, "phone");
    luaL_checktype(L, 1, LUA_TTABLE);
    if (!send(L)) return luaL_error(L, "message is too long");
    return 0;
  }
  static int phoneConnected(lua_State* L) {
    lua_pushboolean(L, app(L).host_->phoneConnected());
    return 1;
  }

  static int fetch(lua_State* L, const char* url) {
    std::string body, err;
    int status = 0;
    if (app(L).host_->httpGet(url, status, body, err)) {
      lua_pushinteger(L, status);
      lua_pushlstring(L, body.data(), body.size());
    } else {
      lua_pushnil(L);
      lua_pushstring(L, err.c_str());
    }
    return 2;
  }
  static int httpGet(lua_State* L) {
    require(L, PermNet, "net");
    const int n = fetch(L, luaL_checkstring(L, 1));
    app(L).deadline_ = millis() + LuaApp::kTimeLimitMs;  // waiting on the network is free
    return n;
  }

  static int print(lua_State* L) {
    Serial.printf("[app] %s\n", luaL_tolstring(L, 1, nullptr));
    return 0;
  }

  // Files: an app's own files live in /apps-data/<id>/ (permission "storage");
  // books live in /books and show in the Books app (permission "books").
  static constexpr size_t kMaxFileText = 64 * 1024;
  static constexpr size_t kMaxBookBytes = 4 * 1024 * 1024;

  static bool safeName(const char* name) {
    const size_t n = strlen(name);
    if (n == 0 || n > 40 || name[0] == '.' || strstr(name, "..")) return false;
    for (const char* p = name; *p; ++p) {
      const unsigned char c = static_cast<unsigned char>(*p);
      if (!(isalnum(c) || c == '.' || c == '-' || c == '_')) return false;
    }
    return true;
  }
  static bool bookName(const char* name) {
    const size_t n = strlen(name);
    return safeName(name) && ((n > 4 && !strcmp(name + n - 4, ".txt")) || (n > 3 && !strcmp(name + n - 3, ".md")));
  }
  // Size of a file on the SD card; false if it does not exist.
  static bool sizeOf(const char* path, size_t& size) {
    FsFile f = SdMan.open(path, O_RDONLY);
    if (!f) return false;
    size = f.fileSize();
    f.close();
    return true;
  }

  // Writes (or appends) the text in argument 2 to `path`. Nothing is left open on error.
  static int writeText(lua_State* L, const char* path, bool append) {
    size_t n = 0;
    const char* text = luaL_checklstring(L, 2, &n);
    if (n > kMaxFileText) return luaL_error(L, "text is larger than 64 KB");
    bool ok = false;
    FsFile f = SdMan.open(path, O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC));
    if (f) {
      ok = n == 0 || f.write(text, n) == n;
      f.close();
    }
    if (!ok) return luaL_error(L, "could not write the file (SD card full or missing?)");
    lua_pushboolean(L, 1);
    return 1;
  }

  static int readText(lua_State* L, const char* path) {
    size_t size = 0;
    if (!sizeOf(path, size)) {
      lua_pushnil(L);
      return 1;
    }
    if (size > kMaxFileText) return luaL_error(L, "file is larger than 64 KB");
    luaL_Buffer b;
    char* out = luaL_buffinitsize(L, &b, size);
    bool ok = size == 0;
    FsFile f = SdMan.open(path, O_RDONLY);
    if (f) {
      ok = ok || f.read(out, size) == static_cast<int>(size);
      f.close();
    }
    if (!ok) return luaL_error(L, "could not read the file");
    luaL_pushresultsize(&b, size);
    return 1;
  }

  static int filesWrite(lua_State* L) { return filesWriteOrAppend(L, false); }
  static int filesAppend(lua_State* L) { return filesWriteOrAppend(L, true); }
  static int filesWriteOrAppend(lua_State* L, bool append) {
    require(L, PermStorage, "storage");
    const char* name = luaL_checkstring(L, 1);
    if (!safeName(name)) return luaL_error(L, "file names use letters, digits, . - _ only (40 characters)");
    char dir[48], path[96];
    snprintf(dir, sizeof dir, "/apps-data/%s", app(L).info_.id);
    snprintf(path, sizeof path, "%s/%s", dir, name);
    SdMan.ensureDirectoryExists(dir);
    return writeText(L, path, append);
  }
  static int filesRead(lua_State* L) {
    require(L, PermStorage, "storage");
    const char* name = luaL_checkstring(L, 1);
    if (!safeName(name)) return luaL_error(L, "bad file name");
    char path[96];
    snprintf(path, sizeof path, "/apps-data/%s/%s", app(L).info_.id, name);
    return readText(L, path);
  }

  // Read-only: a file the app's bundle carries (entries such as "assets/data.txt").
  // No permission needed; same 64 KB limit as files.read. nil if the file is not there.
  static int assetsRead(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    const size_t n = strlen(name);
    bool ok = n > 0 && n <= 40 && name[0] != '/' && !strstr(name, "..");
    for (const char* p = name; ok && *p; ++p) {
      const unsigned char c = static_cast<unsigned char>(*p);
      ok = isalnum(c) || c == '.' || c == '-' || c == '_' || c == '/';
    }
    if (!ok) return luaL_error(L, "asset names are relative paths such as assets/data.txt");
    char path[96];
    snprintf(path, sizeof path, "/apps/%s/%s", app(L).info_.id, name);
    return readText(L, path);
  }

  static int booksWriteOrAppend(lua_State* L, bool append) {
    require(L, PermBooks, "books");
    const char* name = luaL_checkstring(L, 1);
    if (!bookName(name)) return luaL_error(L, "book names end in .txt or .md and use letters, digits, . - _");
    char path[96];
    snprintf(path, sizeof path, "/books/%s", name);
    SdMan.ensureDirectoryExists("/books");
    if (append) {
      size_t current = 0, added = 0;
      luaL_checklstring(L, 2, &added);
      if (sizeOf(path, current) && current + added > kMaxBookBytes) return luaL_error(L, "book is larger than 4 MB");
    }
    return writeText(L, path, append);
  }
  static int booksWrite(lua_State* L) { return booksWriteOrAppend(L, false); }
  static int booksAppend(lua_State* L) { return booksWriteOrAppend(L, true); }

  static void table(lua_State* L, const char* name, const luaL_Reg* fns) {
    lua_newtable(L);
    luaL_setfuncs(L, fns, 0);
    lua_setglobal(L, name);
  }

  static void openLibraries(lua_State* L) {
    const luaL_Reg libs[] = {{LUA_GNAME, luaopen_base},       {LUA_STRLIBNAME, luaopen_string},
                             {LUA_TABLIBNAME, luaopen_table}, {LUA_MATHLIBNAME, luaopen_math},
                             {LUA_UTF8LIBNAME, luaopen_utf8}};
    for (const auto& lib : libs) {
      luaL_requiref(L, lib.name, lib.func, 1);
      lua_pop(L, 1);
    }
    for (const char* banned : {"load", "loadfile", "dofile", "require", "collectgarbage"}) {
      lua_pushnil(L);
      lua_setglobal(L, banned);
    }
    lua_register(L, "print", print);

    static const luaL_Reg ui[] = {{"text", uiText},     {"rect", uiRect},     {"line", uiLine},
                                  {"image", uiImage},   {"header", uiHeader}, {"redraw", uiRedraw},
                                  {nullptr, nullptr}};
    table(L, "ui", ui);
    lua_getglobal(L, "ui");
    lua_pushinteger(L, 480);
    lua_setfield(L, -2, "width");
    lua_pushinteger(L, 800);
    lua_setfield(L, -2, "height");
    lua_pop(L, 1);
    static const luaL_Reg appFns[] = {{"exit", appExit}, {"timer", appTimer}, {nullptr, nullptr}};
    table(L, "app", appFns);
    static const luaL_Reg storeFns[] = {{"get", storeGet}, {"set", storeSet}, {nullptr, nullptr}};
    table(L, "store", storeFns);
    static const luaL_Reg phoneFns[] = {{"send", phoneSend}, {"connected", phoneConnected}, {nullptr, nullptr}};
    table(L, "phone", phoneFns);
    static const luaL_Reg httpFns[] = {{"get", httpGet}, {nullptr, nullptr}};
    table(L, "http", httpFns);
    static const luaL_Reg fileFns[] = {{"write", filesWrite}, {"append", filesAppend}, {"read", filesRead},
                                       {nullptr, nullptr}};
    table(L, "files", fileFns);
    static const luaL_Reg bookFns[] = {{"write", booksWrite}, {"append", booksAppend}, {nullptr, nullptr}};
    table(L, "books", bookFns);
    static const luaL_Reg assetFns[] = {{"read", assetsRead}, {nullptr, nullptr}};
    table(L, "assets", assetFns);
  }
};

template <typename F>
bool LuaApp::protect(F&& body) {
  if (!running()) return false;
  deadline_ = millis() + kTimeLimitMs;
  lua_sethook(L_, LuaApi::hook, LUA_MASKCOUNT, 1000);
  lua_pushcfunction(L_, [](lua_State* L) -> int {
    (*static_cast<std::remove_reference_t<F>*>(lua_touserdata(L, 1)))(L);
    return 0;
  });
  lua_pushlightuserdata(L_, &body);
  const bool ok = lua_pcall(L_, 1, 0, 0) == LUA_OK;
  if (!ok) {
    const char* message = lua_tostring(L_, -1);
    error_ = message ? message : "app error";
    lua_pop(L_, 1);
    target_ = nullptr;
    redraw_ = true;
  }
  return ok;
}

template <typename F>
bool LuaApp::call(const char* name, F&& pushArgs, int results) {
  bool truthy = false;
  protect([&](lua_State* L) {
    lua_getglobal(L, name);
    if (!lua_isfunction(L, -1)) return;
    const int n = pushArgs(L);
    lua_call(L, n, results);
    if (results) truthy = lua_toboolean(L, -1);
  });
  return truthy;
}

namespace {
int noArgs(lua_State*) { return 0; }
}  // namespace

bool LuaApp::start(const AppInfo& info, LuaHost& host) {
  stop();
  info_ = info;
  host_ = &host;
  error_.clear();
  redraw_ = exit_ = false;
  timerAt_ = 0;
  used_ = 0;
  store_.clear();
  char path[64];
  snprintf(path, sizeof path, "/apps-data/%s.json", info.id);
  if (FsFile f = SdMan.open(path, O_RDONLY)) {
    std::vector<char> data(4096);
    const int n = f.read(data.data(), data.size());
    f.close();
    if (n > 0) deserializeJson(store_, static_cast<const char*>(data.data()), static_cast<size_t>(n));
  }

  snprintf(path, sizeof path, "/apps/%s/main.lua", info.id);
  std::vector<char> source;
  if (FsFile f = SdMan.open(path, O_RDONLY)) {
    const size_t size = f.fileSize();
    if (size <= kMaxBundle) {
      source.resize(size);
      if (f.read(source.data(), size) != static_cast<int>(size)) source.clear();
    }
    f.close();
  }
  if (source.empty()) {
    error_ = "main.lua is missing";
    return false;
  }
  L_ = lua_newstate(LuaApi::alloc, this);
  if (!L_) {
    error_ = "not enough memory";
    return false;
  }
  LuaApp* self = this;
  memcpy(lua_getextraspace(L_), &self, sizeof self);
  const bool loaded = protect([&](lua_State* L) {
    LuaApi::openLibraries(L);
    // "t": source text only. Precompiled chunks can corrupt the interpreter.
    if (luaL_loadbufferx(L, source.data(), source.size(), "=main.lua", "t") != LUA_OK) lua_error(L);
    lua_call(L, 0, 0);
  });
  if (!loaded) return false;
  call("on_open", noArgs);
  return running();
}

void LuaApp::stop() {
  if (!L_) return;
  call("on_close", noArgs);
  lua_sethook(L_, nullptr, 0, 0);
  lua_close(L_);
  L_ = nullptr;
}

void LuaApp::draw(freeink::ui::DrawTarget& target) {
  target_ = &target;
  call("draw", noArgs);
  target_ = nullptr;
}

void LuaApp::button(const char* name) {
  call("on_button", [&](lua_State* L) {
    lua_pushstring(L, name);
    return 1;
  });
}

void LuaApp::tap(int x, int y) {
  call("on_tap", [&](lua_State* L) {
    lua_pushinteger(L, x);
    lua_pushinteger(L, y);
    return 2;
  });
}

void LuaApp::hold(int x, int y) {
  call("on_hold", [&](lua_State* L) {
    lua_pushinteger(L, x);
    lua_pushinteger(L, y);
    return 2;
  });
}

bool LuaApp::back() { return call("on_back", noArgs, 1); }

void LuaApp::message(const std::string& json) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) return;
  call("on_message", [&](lua_State* L) {
    LuaApi::fromJson(L, doc.as<JsonVariantConst>(), 0);
    return 1;
  });
}

void LuaApp::phone(bool connected) {
  call("on_phone", [&](lua_State* L) {
    lua_pushboolean(L, connected);
    return 1;
  });
}

void LuaApp::poll(uint32_t now) {
  if (!timerAt_ || static_cast<int32_t>(now - timerAt_) < 0) return;
  timerAt_ = 0;
  call("on_timer", noArgs);
}

bool LuaApp::takeRedraw() {
  const bool r = redraw_;
  redraw_ = false;
  return r;
}

}  // namespace companion
