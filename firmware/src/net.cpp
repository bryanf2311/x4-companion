#include "net.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <SDCardManager.h>
#include <Update.h>
#include <WiFi.h>

#include <algorithm>
#include <functional>
#include <memory>

#include "crypto.h"
#include "relay.h"
#include "roots.h"

// The store a new device starts with. Set at build time, not kept in the source.
#ifndef X4_DEFAULT_STORE
#define X4_DEFAULT_STORE ""
#endif

namespace companion {
namespace {

constexpr uint32_t kConnectMs = 15000;
constexpr uint32_t kStallMs = 15000;

// Streams the body of a GET to `sink`, which returns false to stop.
bool fetch(const std::string& url, size_t max, int& status, std::string& err,
           const std::function<bool(const uint8_t*, size_t, size_t)>& sink) {
  if (WiFi.status() != WL_CONNECTED) return relayFetch(url, max, status, err, sink);
  std::unique_ptr<NetworkClient> client;
  if (url.rfind("https://", 0) == 0) {
    auto* secure = new NetworkClientSecure;
    secure->setCACert(kRootCerts);
    client.reset(secure);
  } else if (url.rfind("http://", 0) == 0) {
    client.reset(new NetworkClient);
  } else {
    err = "address must start with https://";
    return false;
  }
  HTTPClient http;
  http.setTimeout(kStallMs);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!http.begin(*client, url.c_str())) {
    err = "bad address";
    return false;
  }
  status = http.GET();
  if (status <= 0) {
    err = "no answer from server";
    http.end();
    return false;
  }
  const int length = http.getSize();
  if (length < 0 || static_cast<size_t>(length) > max) {
    err = length < 0 ? "server sent no length" : "file is too large";
    http.end();
    return false;
  }
  NetworkClient* stream = http.getStreamPtr();
  static uint8_t buf[2048];
  size_t got = 0;
  uint32_t last = millis();
  while (got < static_cast<size_t>(length)) {
    const size_t avail = stream->available();
    if (avail == 0) {
      if (!http.connected() || millis() - last > kStallMs) break;
      delay(5);
      continue;
    }
    const size_t n = stream->readBytes(buf, avail < sizeof buf ? avail : sizeof buf);
    if (n == 0) continue;
    last = millis();
    got += n;
    if (!sink(buf, n, length)) break;
  }
  http.end();
  if (got != static_cast<size_t>(length)) {
    err = "download interrupted";
    return false;
  }
  return true;
}

}  // namespace

NetConfig netLoad() {
  Preferences p;
  NetConfig c;
  if (p.begin("x4", true)) {
    c.ssid = p.getString("ssid", "").c_str();
    c.pass = p.getString("pass", "").c_str();
    c.store = p.getString("store", "").c_str();
    p.end();
  }
  if (c.store.empty()) c.store = X4_DEFAULT_STORE;
  return c;
}

void netSave(const NetConfig& c) {
  Preferences p;
  if (!p.begin("x4", false)) return;
  p.putString("ssid", c.ssid.c_str());
  p.putString("pass", c.pass.c_str());
  p.putString("store", c.store == X4_DEFAULT_STORE ? "" : c.store.c_str());
  p.end();
}

bool netScan(std::vector<Network>& out, std::string& err) {
  out.clear();
  WiFi.persistent(false);
  if (!WiFi.mode(WIFI_STA)) {
    err = "Wi-Fi could not start";
    return false;
  }
  int n = WiFi.scanNetworks();
  if (n < 0) {  // the first scan after power-up can fail
    delay(200);
    n = WiFi.scanNetworks();
  }
  for (int i = 0; i < n; ++i) {
    const std::string name = WiFi.SSID(i).c_str();
    if (name.empty()) continue;  // hidden network
    const int rssi = WiFi.RSSI(i);
    const bool open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    auto same = std::find_if(out.begin(), out.end(), [&](const Network& x) { return x.ssid == name; });
    if (same == out.end()) out.push_back({name, rssi, open});
    else if (rssi > same->rssi) *same = {name, rssi, open};
  }
  WiFi.scanDelete();
  netOff();
  if (n < 0) {
    err = "Scan failed. Try again.";
    return false;
  }
  std::sort(out.begin(), out.end(), [](const Network& a, const Network& b) { return a.rssi > b.rssi; });
  return true;
}

bool netJoin(const std::string& ssid, const std::string& pass, std::string& message) {
  WiFi.persistent(false);
  if (!WiFi.mode(WIFI_STA)) {
    message = "Wi-Fi could not start";
    return false;
  }
  WiFi.begin(ssid.c_str(), pass.c_str());
  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if (millis() - start > kConnectMs) {
      message = "Could not join " + ssid + (pass.empty() ? "" : ". Check the password.");
      netOff();
      return false;
    }
    delay(100);
  }
  message = WiFi.localIP().toString().c_str();
  return true;
}

// Whether the saved network can be seen right now.
static bool inRange(const std::string& ssid) {
  std::vector<Network> seen;
  std::string err;
  if (!netScan(seen, err)) return false;
  return std::any_of(seen.begin(), seen.end(), [&](const Network& n) { return n.ssid == ssid; });
}

bool netConnect(std::string& message) {
  const NetConfig c = netLoad();
  // Away from home, don't spend 15 s trying a network that is not there.
  if (relayAvailable() && WiFi.status() != WL_CONNECTED && (c.ssid.empty() || !inRange(c.ssid))) {
    message = "via iPhone";
    return true;
  }
  if (c.ssid.empty()) {
    message = "Set up Wi-Fi in Settings first";
    return false;
  }
  if (WiFi.status() == WL_CONNECTED) {
    message = WiFi.localIP().toString().c_str();
    return true;
  }
  if (netJoin(c.ssid, c.pass, message)) return true;
  if (!relayAvailable()) return false;
  message = "via iPhone";
  return true;
}

void netOff() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}

bool netGet(const std::string& url, std::string& body, size_t max, int& status, std::string& err) {
  body.clear();
  return fetch(url, max, status, err, [&](const uint8_t* d, size_t n, size_t) {
    body.append(reinterpret_cast<const char*>(d), n);
    return true;
  });
}

bool netDownload(const std::string& url, const char* sdPath, size_t max, std::string& err) {
  FsFile f = SdMan.open(sdPath, O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) {
    err = "could not write to the SD card";
    return false;
  }
  int status = 0;
  bool ok = fetch(url, max, status, err, [&](const uint8_t* d, size_t n, size_t) { return f.write(d, n) == n; });
  f.close();
  if (ok && status != 200) {
    err = "server said " + std::to_string(status);
    ok = false;
  }
  if (!ok) SdMan.remove(sdPath);
  return ok;
}

bool netFirmware(const std::string& url, size_t size, const uint8_t* sig, size_t sigLen,
                 void (*progress)(int), std::string& err) {
  if (!Update.begin(size)) {
    err = "not enough room for the update";
    return false;
  }
  Sha256 sha;
  size_t written = 0;
  int status = 0, shown = 0;
  bool ok = fetch(url, size, status, err, [&](const uint8_t* d, size_t n, size_t) {
    sha.update(d, n);
    if (status != 200 || Update.write(const_cast<uint8_t*>(d), n) != n) return false;
    written += n;
    const int pct = static_cast<int>(written * 100 / size);
    if (pct >= shown + 25 && pct < 100) {
      shown = pct - pct % 25;
      progress(shown);
    }
    return true;
  });
  uint8_t hash[32];
  sha.finish(hash);
  if (ok && written != size) {
    err = "wrong size";
    ok = false;
  }
  if (ok && !verifySignature(hash, sig, sigLen)) {
    err = "signature is not valid";
    ok = false;
  }
  if (ok && !Update.end()) {
    err = "the image was rejected";
    ok = false;
  }
  if (!ok) Update.abort();
  return ok;
}

}  // namespace companion
