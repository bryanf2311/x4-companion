#include "bundle.h"

#include <ArduinoJson.h>
#include <SDCardManager.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "crypto.h"
#include "model.h"
#include "text.h"

namespace companion {
namespace {

constexpr char kStaging[] = "/apps/.new";

struct Entry {
  char name[41];
  const uint8_t* data;
  uint32_t size;
};

uint32_t le(const uint8_t* p, int n) {
  uint32_t v = 0;
  for (int i = n - 1; i >= 0; --i) v = v << 8 | p[i];
  return v;
}

bool fail(char* err, size_t cap, const char* why) {
  snprintf(err, cap, "%s", why);
  return false;
}

bool validEntryName(const char* n) {
  if (!*n || *n == '/' || *n == '.' || strstr(n, "..") || n[strlen(n) - 1] == '/') return false;
  for (const char* c = n; *c; ++c) {
    if (!isalnum(static_cast<unsigned char>(*c)) && !strchr("._/-", *c)) return false;
  }
  return true;
}

bool parseManifest(const uint8_t* data, size_t n, AppInfo& out) {
  JsonDocument doc;
  if (deserializeJson(doc, reinterpret_cast<const char*>(data), n)) return false;
  const char* id = doc["id"] | "";
  if (!validAppId(id) || (doc["api"] | 0) != 1) return false;
  out = AppInfo{};
  copyStr(out.id, id, sizeof out.id);
  copyDisplay(out.name, doc["name"] | id, sizeof out.name);
  copyDisplay(out.version, doc["version"] | "0", sizeof out.version);
  out.phone = !strcmp(doc["type"] | "device", "phone");
  for (const char* p : doc["permissions"].as<JsonArray>()) {
    if (!p) continue;
    if (!strcmp(p, "net")) out.permissions |= PermNet;
    if (!strcmp(p, "phone")) out.permissions |= PermPhone;
    if (!strcmp(p, "storage")) out.permissions |= PermStorage;
    if (!strcmp(p, "books")) out.permissions |= PermBooks;
  }
  return true;
}

bool writeEntry(const Entry& e) {
  char path[96];
  snprintf(path, sizeof path, "%s/%s", kStaging, e.name);
  char* slash = strrchr(path, '/');
  *slash = '\0';
  SdMan.mkdir(path);
  *slash = '/';
  FsFile f = SdMan.open(path, O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return false;
  const bool ok = f.write(e.data, e.size) == e.size;
  f.close();
  return ok;
}

}  // namespace

bool validAppId(const char* id) {
  const size_t n = strlen(id);
  if (n < 1 || n > 23) return false;
  for (size_t i = 0; i < n; ++i) {
    if (!((id[i] >= 'a' && id[i] <= 'z') || (id[i] >= '0' && id[i] <= '9') || id[i] == '-')) return false;
  }
  return true;
}

bool readInstalled(const char* id, AppInfo& out) {
  if (!validAppId(id)) return false;
  char path[64];
  snprintf(path, sizeof path, "/apps/%s/manifest.json", id);
  FsFile f = SdMan.open(path, O_RDONLY);
  if (!f) return false;
  uint8_t data[1024];
  const int n = f.read(data, sizeof data);
  f.close();
  return n > 0 && parseManifest(data, n, out) && !strcmp(out.id, id);
}

int listInstalled(AppInfo* out, int cap) {
  int n = 0;
  FsFile dir = SdMan.open("/apps", O_RDONLY);
  if (!dir) return 0;
  for (FsFile f = dir.openNextFile(); f && n < cap; f = dir.openNextFile()) {
    char name[24] = {};
    const bool isDir = f.isDirectory();
    f.getName(name, sizeof name);
    f.close();
    if (isDir && readInstalled(name, out[n])) n++;
  }
  dir.close();
  std::sort(out, out + n, [](const AppInfo& a, const AppInfo& b) { return strcmp(a.name, b.name) < 0; });
  return n;
}

bool installBundle(const char* path, char* err, size_t cap) {
  FsFile f = SdMan.open(path, O_RDONLY);
  if (!f) return fail(err, cap, "could not read bundle");
  const size_t size = f.fileSize();
  if (size < 32 || size > kMaxBundle) {
    f.close();
    return fail(err, cap, "bundle size out of range");
  }
  std::vector<uint8_t> b(size);
  const bool readOk = f.read(b.data(), size) == static_cast<int>(size);
  f.close();
  if (!readOk) return fail(err, cap, "could not read bundle");

  if (memcmp(&b[size - 4], "XTE1", 4) != 0) return fail(err, cap, "not an .xte file");
  const size_t sigLen = le(&b[size - 6], 2);
  if (sigLen == 0 || sigLen + 6 >= size) return fail(err, cap, "not signed");
  const size_t zipLen = size - 6 - sigLen;
  uint8_t hash[32];
  Sha256 sha;
  sha.update(b.data(), zipLen);
  sha.finish(hash);
  if (!verifySignature(hash, &b[zipLen], sigLen)) return fail(err, cap, "signature is not valid");

  std::vector<Entry> entries;
  for (size_t at = 0; at + 30 <= zipLen && le(&b[at], 4) == 0x04034b50;) {
    const uint32_t flags = le(&b[at + 6], 2), method = le(&b[at + 8], 2), stored = le(&b[at + 18], 4);
    const uint32_t nameLen = le(&b[at + 26], 2), extraLen = le(&b[at + 28], 2);
    const size_t data = at + 30 + nameLen + extraLen;
    if (method != 0 || (flags & 8) || nameLen > 40 || data > zipLen || stored > zipLen - data) {
      return fail(err, cap, "unsupported bundle");
    }
    Entry e{};
    memcpy(e.name, &b[at + 30], nameLen);
    e.data = &b[data];
    e.size = stored;
    if (!validEntryName(e.name)) return fail(err, cap, "bad file name in bundle");
    entries.push_back(e);
    at = data + stored;
  }

  const auto find = [&](const char* name) -> const Entry* {
    for (const Entry& e : entries) {
      if (!strcmp(e.name, name)) return &e;
    }
    return nullptr;
  };
  const Entry* manifest = find("manifest.json");
  AppInfo info;
  if (!manifest || manifest->size > 1024 || !parseManifest(manifest->data, manifest->size, info)) {
    return fail(err, cap, "bad manifest");
  }
  if (!find("main.lua") || !find("icon.bin") || (info.phone && !find("phone.js"))) {
    return fail(err, cap, "bundle is incomplete");
  }

  SdMan.ensureDirectoryExists("/apps");
  if (SdMan.exists(kStaging)) SdMan.removeDir(kStaging);
  SdMan.mkdir(kStaging);
  for (const Entry& e : entries) {
    if (!writeEntry(e)) {
      SdMan.removeDir(kStaging);
      return fail(err, cap, "could not write to the SD card");
    }
  }
  char target[48];
  snprintf(target, sizeof target, "/apps/%s", info.id);
  if (SdMan.exists(target)) SdMan.removeDir(target);
  if (!SdMan.rename(kStaging, target)) return fail(err, cap, "could not install");
  return true;
}

bool uninstallApp(const char* id) {
  if (!validAppId(id)) return false;
  char path[64];
  snprintf(path, sizeof path, "/apps/%s", id);
  if (!SdMan.exists(path) || !SdMan.removeDir(path)) return false;
  snprintf(path, sizeof path, "/apps-data/%s.json", id);
  SdMan.remove(path);
  return true;
}

}  // namespace companion
