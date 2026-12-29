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
  uint32_t offset;  // where the entry's data starts in the bundle file
  uint32_t size;
};

constexpr size_t kCopyChunk = 1024;

uint32_t le(const uint8_t* p, int n) {
  uint32_t v = 0;
  for (int i = n - 1; i >= 0; --i) v = v << 8 | p[i];
  return v;
}

bool fail(char* err, size_t cap, const char* why) {
  snprintf(err, cap, "%s", why);
  return false;
}

bool readAt(FsFile& f, size_t at, uint8_t* dst, size_t n) {
  return f.seekSet(at) && f.read(dst, n) == static_cast<int>(n);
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

// Copies one entry from the bundle file to its place in the staging folder, in chunks.
bool writeEntry(FsFile& bundle, const Entry& e) {
  char path[96];
  snprintf(path, sizeof path, "%s/%s", kStaging, e.name);
  char* slash = strrchr(path, '/');
  *slash = '\0';
  SdMan.mkdir(path);
  *slash = '/';
  FsFile f = SdMan.open(path, O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return false;
  bool ok = bundle.seekSet(e.offset);
  uint8_t buf[kCopyChunk];
  uint32_t done = 0;
  while (ok && done < e.size) {
    const size_t n = std::min<size_t>(sizeof buf, e.size - done);
    ok = bundle.read(buf, n) == static_cast<int>(n) && f.write(buf, n) == n;
    done += static_cast<uint32_t>(n);
  }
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
  // The last 6 bytes: signature length (uint16) and "XTE1".
  uint8_t tail[6];
  if (!f.seekSet(size - 6) || f.read(tail, sizeof tail) != static_cast<int>(sizeof tail)) {
    f.close();
    return fail(err, cap, "could not read bundle");
  }
  if (memcmp(&tail[2], "XTE1", 4) != 0) {
    f.close();
    return fail(err, cap, "not an .xte file");
  }
  const size_t sigLen = le(&tail[0], 2);
  if (sigLen == 0 || sigLen > 128 || sigLen + 6 >= size) {
    f.close();
    return fail(err, cap, "not signed");
  }
  const size_t zipLen = size - 6 - sigLen;
  uint8_t sig[128];
  if (!readAt(f, zipLen, sig, sigLen)) {
    f.close();
    return fail(err, cap, "could not read bundle");
  }
  // The signature covers the zip part; hash it in chunks, the bundle may be up to 10 MB.
  uint8_t hash[32];
  Sha256 sha;
  uint8_t buf[kCopyChunk];
  size_t hashed = 0;
  if (!f.seekSet(0)) {
    f.close();
    return fail(err, cap, "could not read bundle");
  }
  while (hashed < zipLen) {
    const size_t n = std::min<size_t>(sizeof buf, zipLen - hashed);
    if (f.read(buf, n) != static_cast<int>(n)) {
      f.close();
      return fail(err, cap, "could not read bundle");
    }
    sha.update(buf, n);
    hashed += n;
  }
  sha.finish(hash);
  if (!verifySignature(hash, sig, sigLen)) {
    f.close();
    return fail(err, cap, "signature is not valid");
  }

  // Walk the zip's local headers; the data of each entry stays in the bundle file.
  std::vector<Entry> entries;
  for (size_t at = 0; at + 30 <= zipLen;) {
    uint8_t hdr[30];
    if (!readAt(f, at, hdr, sizeof hdr) || le(&hdr[0], 4) != 0x04034b50) break;
    const uint32_t flags = le(&hdr[6], 2), method = le(&hdr[8], 2), stored = le(&hdr[18], 4);
    const uint32_t nameLen = le(&hdr[26], 2), extraLen = le(&hdr[28], 2);
    const size_t data = at + 30 + nameLen + extraLen;
    if (method != 0 || (flags & 8) || nameLen > 40 || data > zipLen || stored > zipLen - data) {
      f.close();
      return fail(err, cap, "unsupported bundle");
    }
    Entry e{};
    if (!readAt(f, at + 30, reinterpret_cast<uint8_t*>(e.name), nameLen)) {
      f.close();
      return fail(err, cap, "could not read bundle");
    }
    e.name[nameLen] = '\0';
    e.offset = static_cast<uint32_t>(data);
    e.size = stored;
    if (!validEntryName(e.name)) {
      f.close();
      return fail(err, cap, "bad file name in bundle");
    }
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
  uint8_t manifestData[1024];
  if (!manifest || manifest->size > sizeof manifestData ||
      !readAt(f, manifest->offset, manifestData, manifest->size) ||
      !parseManifest(manifestData, manifest->size, info)) {
    f.close();
    return fail(err, cap, "bad manifest");
  }
  if (!find("main.lua") || !find("icon.bin") || (info.phone && !find("phone.js"))) {
    f.close();
    return fail(err, cap, "bundle is incomplete");
  }

  SdMan.ensureDirectoryExists("/apps");
  if (SdMan.exists(kStaging)) SdMan.removeDir(kStaging);
  SdMan.mkdir(kStaging);
  for (const Entry& e : entries) {
    if (!writeEntry(f, e)) {
      f.close();
      SdMan.removeDir(kStaging);
      return fail(err, cap, "could not write to the SD card");
    }
  }
  f.close();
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
