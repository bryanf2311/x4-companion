#include "protocol.h"

#include <ArduinoJson.h>
#include <Preferences.h>
#include <SDCardManager.h>
#include <mbedtls/base64.h>

#include <sys/time.h>

#include <cctype>
#include <cstdio>
#include <cstring>

#include "bundle.h"
#include "dashboard.h"
#include "net.h"
#include "relay.h"
#include "text.h"

namespace companion {

AppStore gApps;

namespace {

constexpr uint32_t kMaxBookBytes = 4u * 1024u * 1024u;
constexpr uint32_t kMaxEpubBytes = 16u * 1024u * 1024u;  // pictures make them big

FsFile xfer;
bool xferOpen = false;
uint32_t xferExpected = 0;
uint32_t xferGot = 0;
char xferPath[64] = {};
bool xferApp = false;

void setOk(Result& r) { r.reply = "{\"ok\":true}\n"; }

void setErr(Result& r, const char* msg) {
  JsonDocument doc;
  doc["ok"] = false;
  doc["error"] = msg;
  r.reply.clear();
  serializeJson(doc, r.reply);
  r.reply += '\n';
}

bool endsWithCI(const char* s, const char* suffix) {
  size_t n = strlen(s), m = strlen(suffix);
  if (n < m) return false;
  for (size_t i = 0; i < m; ++i) {
    if (tolower(static_cast<unsigned char>(s[n - m + i])) !=
        tolower(static_cast<unsigned char>(suffix[i]))) {
      return false;
    }
  }
  return true;
}

// Book names: letters, digits, '.', '-', '_' (no spaces, no leading dot), .epub, .txt or .md.
bool validBookName(const char* name) {
  size_t n = strlen(name);
  if (n < 4 || n > 40 || name[0] == '.') return false;
  for (size_t i = 0; i < n; ++i) {
    unsigned char c = static_cast<unsigned char>(name[i]);
    if (!(isalnum(c) || c == '.' || c == '-' || c == '_')) return false;
  }
  return endsWithCI(name, ".epub") || endsWithCI(name, ".txt") || endsWithCI(name, ".md");
}

// App and item ids are used in JSON replies, so keep them to a safe character set.
void sanitizeId(char* s) {
  for (size_t i = 0; s[i]; ++i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (!(isalnum(c) || c == '-' || c == '_' || c == '.' || c == ':')) s[i] = '_';
  }
}

void handleApp(JsonDocument& doc, Result& r) {
  const char* idIn = doc["id"] | "";
  if (!*idIn) idIn = doc["app"] | "";  // legacy {"app","title","body"} message
  if (!*idIn) return setErr(r, "need id");

  char id[kIdLen];
  copyStr(id, idIn, kIdLen);
  sanitizeId(id);

  const char* type = doc["type"] | "text";
  Kind kind = Kind::Text;
  if (!strcmp(type, "list")) kind = Kind::List;
  else if (!strcmp(type, "status")) kind = Kind::Status;
  else if (strcmp(type, "text") != 0) return setErr(r, "type must be list, text or status");

  const char* title = doc["title"] | "";
  if (!*title) title = id;

  AppSlot* a = gApps.acquire(id);
  copyDisplay(a->title, title, kTitleLen);
  a->kind = kind;

  if (kind == Kind::Text) {
    copyStr(a->body, doc["body"] | "", kBodyLen);
    a->bodyLen = static_cast<uint16_t>(strlen(a->body));
  } else if (kind == Kind::List) {
    JsonArray items = doc["items"];
    for (JsonObject it : items) {
      if (a->itemCount >= kMaxItems) break;
      Item& x = a->items[a->itemCount++];
      copyStr(x.id, it["id"] | "", kIdLen);
      sanitizeId(x.id);
      copyDisplay(x.label, it["label"] | "", kLabelLen);
      copyDisplay(x.sub, it["sub"] | "", kSubLen);
    }
  } else {
    JsonArray rows = doc["rows"];
    for (JsonObject rw : rows) {
      if (a->rowCount >= kMaxRows) break;
      Row& x = a->rows[a->rowCount++];
      copyDisplay(x.key, rw["k"] | "", kKeyLen);
      copyDisplay(x.value, rw["v"] | "", kValLen);
    }
  }

  r.changed = true;
  copyStr(r.changedId, id, kIdLen);
  setOk(r);
}

void handleRemove(JsonDocument& doc, Result& r) {
  const char* id = doc["id"] | "";
  if (!*id) return setErr(r, "need id");
  if (!gApps.remove(id)) return setErr(r, "no such app");
  r.changed = true;
  copyStr(r.changedId, id, kIdLen);
  setOk(r);
}

void handleOpen(JsonDocument& doc, Result& r) {
  const char* id = doc["id"] | "";
  if (!*id) return setErr(r, "need id");
  if (!gApps.find(id)) return setErr(r, "no such app");
  r.hasOpen = true;
  copyStr(r.openId, id, kIdLen);
  setOk(r);
}

void handleFile(JsonDocument& doc, Result& r) {
  const char* op = doc["op"] | "";

  if (!strcmp(op, "begin")) {
    if (xferOpen) fileTransferReset();
    const char* name = doc["name"] | "";
    uint32_t size = doc["size"] | 0u;
    xferApp = !strcmp(doc["kind"] | "book", "app");
    if (!SdMan.ready()) return setErr(r, "no SD card");
    if (xferApp) {
      if (size == 0 || size > kMaxBundle) return setErr(r, "size out of range");
      SdMan.ensureDirectoryExists("/apps");
      snprintf(xferPath, sizeof xferPath, "%s", kIncomingBundle);
    } else {
      if (!validBookName(name)) return setErr(r, "name must be letters, digits, . - _ and end in .epub, .txt or .md");
      if (size == 0 || size > (endsWithCI(name, ".epub") ? kMaxEpubBytes : kMaxBookBytes)) return setErr(r, "size out of range");
      SdMan.ensureDirectoryExists("/books");
      snprintf(xferPath, sizeof xferPath, "/books/%s", name);
    }
    xfer = SdMan.open(xferPath, O_WRONLY | O_CREAT | O_TRUNC);
    if (!xfer) return setErr(r, "could not create file");
    xferOpen = true;
    xferExpected = size;
    xferGot = 0;
    return setOk(r);
  }

  if (!strcmp(op, "data")) {
    if (!xferOpen) return setErr(r, "no transfer in progress");
    const char* b64 = doc["b64"] | "";
    static uint8_t chunk[512];
    size_t outLen = 0;
    if (mbedtls_base64_decode(chunk, sizeof chunk, &outLen, reinterpret_cast<const unsigned char*>(b64),
                              strlen(b64)) != 0) {
      fileTransferReset();
      return setErr(r, "bad base64, transfer aborted");
    }
    if (xferGot + outLen > xferExpected || xfer.write(chunk, outLen) != outLen) {
      fileTransferReset();
      return setErr(r, "write failed, transfer aborted");
    }
    xferGot += static_cast<uint32_t>(outLen);
    r.reply = "{\"ok\":true,\"got\":" + std::to_string(xferGot) + "}\n";
    return;
  }

  if (!strcmp(op, "end")) {
    if (!xferOpen) return setErr(r, "no transfer in progress");
    xfer.close();
    xferOpen = false;
    if (xferGot != xferExpected) {
      SdMan.remove(xferPath);
      return setErr(r, "size mismatch, file removed");
    }
    if (xferApp) {
      char err[64];
      const bool ok = installBundle(xferPath, err, sizeof err);
      SdMan.remove(xferPath);
      if (!ok) return setErr(r, err);
      r.appsChanged = true;
    } else {
      r.filesChanged = true;
    }
    r.reply = "{\"ok\":true,\"bytes\":" + std::to_string(xferGot) + "}\n";
    return;
  }

  if (!strcmp(op, "abort")) {
    fileTransferReset();
    return setOk(r);
  }

  setErr(r, "op must be begin, data, end or abort");
}

void handleApps(Result& r) {
  static AppInfo apps[kMaxInstalled];
  const int n = listInstalled(apps, kMaxInstalled);
  JsonDocument doc;
  doc["ok"] = true;
  JsonArray list = doc["apps"].to<JsonArray>();
  for (int i = 0; i < n; ++i) {
    JsonObject a = list.add<JsonObject>();
    a["id"] = apps[i].id;
    a["v"] = apps[i].version;
    a["name"] = apps[i].name;
    a["type"] = apps[i].phone ? "phone" : "device";
  }
  serializeJson(doc, r.reply);
  r.reply += '\n';
}

void handleWifi(JsonDocument& doc, Result& r) {
  NetConfig c = netLoad();
  if (doc["forget"] | false) {
    c.ssid.clear();
    c.pass.clear();
  } else {
    if (doc["store"].is<const char*>()) {
      c.store = doc["store"].as<const char*>();
      while (!c.store.empty() && c.store.back() == '/') c.store.pop_back();
      if (c.store.size() > 200) return setErr(r, "store address too long");
    }
    const char* ssid = doc["ssid"] | "";
    if (*ssid) {
      if (strlen(ssid) > 32) return setErr(r, "network name too long");
      if (doc["pass"].is<const char*>()) c.pass = doc["pass"].as<const char*>();
      else if (c.ssid != ssid) c.pass.clear();
      c.ssid = ssid;
      r.netTest = true;
    }
  }
  netSave(c);
  r.netChanged = true;
  setOk(r);
}

// What the iPhone knows for the home screen. Every field is optional.
void handleDash(JsonDocument& doc, Result& r) {
  if (doc["time"].is<int64_t>() && doc["offset"].is<int>()) {
    const struct timeval tv = {static_cast<time_t>(doc["time"].as<int64_t>()), 0};
    settimeofday(&tv, nullptr);
    Preferences p;
    if (p.begin("x4", false)) {
      p.putInt("tzoff", doc["offset"].as<int>());
      p.end();
    }
  }
  DashSettings s = dashLoadSettings();
  bool changed = false;
  if (doc["code"].is<const char*>()) {
    const std::string given = doc["code"].as<const char*>();
    const std::string code = normalizeCode(given);
    if (!given.empty() && code.empty()) return setErr(r, "the brief code is 20 letters");
    changed = changed || code != s.code;
    s.code = code;
  }
  JsonVariantConst town = doc["town"];
  if (town.is<JsonObjectConst>()) {
    char name[41] = {};
    copyDisplay(name, town["name"] | "", sizeof name);
    const float lat = town["lat"] | 999.0f, lon = town["lon"] | 999.0f;
    if (!*name || lat < -90 || lat > 90 || lon < -180 || lon > 180) return setErr(r, "bad town");
    char a[16], o[16];
    snprintf(a, sizeof a, "%.2f", static_cast<double>(lat));
    snprintf(o, sizeof o, "%.2f", static_cast<double>(lon));
    changed = changed || s.lat != a || s.lon != o || s.town != name;
    s.town = name;
    s.lat = a;
    s.lon = o;
  }
  if (changed) dashSaveSettings(s);
  r.dashChanged = true;
  setOk(r);
}

}  // namespace

void fileTransferReset() {
  if (!xferOpen) return;
  xfer.close();
  xferOpen = false;
  SdMan.remove(xferPath);
}

void handleLine(const Line& line, Result& r) {
  if (line.bad) return setErr(r, "line too long");
  if (line.len == 0) return;  // blank line: no reply

  JsonDocument doc;
  if (deserializeJson(doc, line.text, line.len)) return setErr(r, "invalid json");

  const char* t = doc["t"] | "";
  if (!strcmp(t, "ping")) {
    r.wantHello = true;  // the hello reply doubles as the pong
    relaySetCapable(doc["relay"] | false);
    return;
  }
  if (!strcmp(t, "file")) return handleFile(doc, r);
  if (!strcmp(t, "open")) return handleOpen(doc, r);
  if (!strcmp(t, "rm")) return handleRemove(doc, r);
  if (!strcmp(t, "app") || !*t) return handleApp(doc, r);
  if (!strcmp(t, "apps")) return handleApps(r);
  if (!strcmp(t, "wifi")) return handleWifi(doc, r);
  if (!strcmp(t, "dash")) return handleDash(doc, r);
  if (!strcmp(t, "ota")) {
    r.wantOta = true;
    return setOk(r);
  }
  if (!strcmp(t, "uninstall") || !strcmp(t, "run")) {
    const char* id = doc["id"] | "";
    AppInfo info;
    if (!readInstalled(id, info)) return setErr(r, "not installed");
    if (*t == 'r') {
      r.hasRun = true;
      copyStr(r.runId, id, kIdLen);
    } else {
      if (!uninstallApp(id)) return setErr(r, "could not remove");
      r.appsChanged = true;
      copyStr(r.appsId, id, kIdLen);
    }
    return setOk(r);
  }
  if (!strcmp(t, "app_msg")) {
    r.hasMsg = true;
    copyStr(r.msgId, doc["id"] | "", kIdLen);
    serializeJson(doc["data"], r.msg);
    return;  // the app decides the reply
  }
  if (!strncmp(t, "net", 3)) return;  // the tail of a cancelled transfer
  setErr(r, "unknown t");
}

}  // namespace companion
