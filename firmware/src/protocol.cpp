#include "protocol.h"

#include <ArduinoJson.h>
#include <SDCardManager.h>
#include <mbedtls/base64.h>

#include <cctype>
#include <cstdio>
#include <cstring>

#include "text.h"

namespace companion {

AppStore gApps;

namespace {

constexpr uint32_t kMaxBookBytes = 4u * 1024u * 1024u;

FsFile xfer;
bool xferOpen = false;
uint32_t xferExpected = 0;
uint32_t xferGot = 0;
char xferPath[64] = {};

void setOk(Result& r) { snprintf(r.reply, sizeof r.reply, "{\"ok\":true}\n"); }

void setErr(Result& r, const char* msg) {
  snprintf(r.reply, sizeof r.reply, "{\"ok\":false,\"error\":\"%s\"}\n", msg);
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

// Book names: letters, digits, '.', '-', '_' (no spaces, no leading dot), .txt or .md.
bool validBookName(const char* name) {
  size_t n = strlen(name);
  if (n < 4 || n > 40 || name[0] == '.') return false;
  for (size_t i = 0; i < n; ++i) {
    unsigned char c = static_cast<unsigned char>(name[i]);
    if (!(isalnum(c) || c == '.' || c == '-' || c == '_')) return false;
  }
  return endsWithCI(name, ".txt") || endsWithCI(name, ".md");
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
    if (!validBookName(name)) return setErr(r, "name must be letters, digits, . - _ and end in .txt or .md");
    if (size == 0 || size > kMaxBookBytes) return setErr(r, "size out of range");
    if (!SdMan.ready()) return setErr(r, "no SD card");
    SdMan.ensureDirectoryExists("/books");
    snprintf(xferPath, sizeof xferPath, "/books/%s", name);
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
    snprintf(r.reply, sizeof r.reply, "{\"ok\":true,\"got\":%lu}\n", static_cast<unsigned long>(xferGot));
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
    r.filesChanged = true;
    snprintf(r.reply, sizeof r.reply, "{\"ok\":true,\"bytes\":%lu}\n", static_cast<unsigned long>(xferGot));
    return;
  }

  if (!strcmp(op, "abort")) {
    fileTransferReset();
    return setOk(r);
  }

  setErr(r, "op must be begin, data, end or abort");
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
    return;
  }
  if (!strcmp(t, "file")) return handleFile(doc, r);
  if (!strcmp(t, "open")) return handleOpen(doc, r);
  if (!strcmp(t, "rm")) return handleRemove(doc, r);
  if (!strcmp(t, "app") || !*t) return handleApp(doc, r);
  setErr(r, "unknown t");
}

}  // namespace companion
