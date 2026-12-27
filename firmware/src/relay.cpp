#include "relay.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <mbedtls/base64.h>

#include <cstring>
#include <deque>

namespace companion {

bool (*relayCancelled)() = nullptr;

namespace {

constexpr uint32_t kFirstByteMs = 30000;  // the phone has to fetch it first
constexpr uint32_t kStallMs = 15000;
constexpr int kAckEvery = 3;  // the phone keeps at most 6 chunks unacknowledged
constexpr size_t kMaxDeferred = 8;

bool capable = false;
uint32_t nextId = 0;
std::deque<Line> deferred;

void send(const JsonDocument& doc) {
  std::string line;
  serializeJson(doc, line);
  line += '\n';
  bleSend(line.c_str());
}

void control(const char* type, uint32_t id, int seq = -1) {
  JsonDocument doc;
  doc["t"] = type;
  doc["id"] = id;
  if (seq >= 0) doc["seq"] = seq;
  send(doc);
}

}  // namespace

void relaySetCapable(bool value) { capable = value; }
bool relayAvailable() { return capable && bleConnected(); }

bool relayTakeDeferred(Line& out) {
  if (deferred.empty()) return false;
  out = deferred.front();
  deferred.pop_front();
  return true;
}

bool relayFetch(const std::string& url, size_t max, int& status, std::string& err,
                const std::function<bool(const uint8_t*, size_t, size_t)>& sink) {
  if (!relayAvailable()) {
    err = "iPhone not connected";
    return false;
  }
  const uint32_t id = ++nextId;
  {
    JsonDocument doc;
    doc["t"] = "net";
    doc["id"] = id;
    doc["url"] = url;
    doc["max"] = max;
    send(doc);
  }
  static Line line;
  static uint8_t data[768];
  size_t size = 0, got = 0;
  int seq = 0;
  bool started = false;
  uint32_t last = millis();
  const auto fail = [&](const char* why) {
    err = why;
    control("netcancel", id);
    return false;
  };
  for (;;) {
    if (!bleConnected()) {
      err = "iPhone disconnected";
      return false;
    }
    if (relayCancelled && relayCancelled()) return fail("cancelled");
    if (!bleTakeLine(line)) {
      if (millis() - last > (started ? kStallMs : kFirstByteMs)) return fail("iPhone stopped answering");
      delay(5);
      continue;
    }
    JsonDocument doc;
    const char* t = "";
    if (!line.bad && !deserializeJson(doc, static_cast<const char*>(line.text), line.len)) t = doc["t"] | "";
    if (strncmp(t, "net", 3) != 0) {
      if (line.len && deferred.size() < kMaxDeferred) deferred.push_back(line);
      continue;
    }
    if ((doc["id"] | 0u) != id) continue;  // left over from a cancelled transfer
    last = millis();
    if (!strcmp(t, "neterr")) {
      err = doc["err"] | "iPhone could not fetch it";
      return false;
    }
    if (!strcmp(t, "netr")) {
      status = doc["status"] | 0;
      size = doc["size"] | 0u;
      if (size > max) return fail("file is too large");
      started = true;
    } else if (!strcmp(t, "netd")) {
      const char* b64 = doc["b64"] | "";
      size_t n = 0;
      if (!started || (doc["seq"] | -1) != seq ||
          mbedtls_base64_decode(data, sizeof data, &n, reinterpret_cast<const unsigned char*>(b64), strlen(b64)) != 0 ||
          got + n > size) {
        return fail("transfer got out of step");
      }
      got += n;
      if (!sink(data, n, size)) return fail("could not save the data");
      if (++seq % kAckEvery == 0) control("netack", id, seq);
    } else if (!strcmp(t, "nete")) {
      if (!started || got != size) return fail("download interrupted");
      return true;
    }
  }
}

}  // namespace companion
