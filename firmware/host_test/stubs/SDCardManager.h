// SD card backed by the directory in gSdRoot.
#pragma once
#include <Arduino.h>
#include <algorithm>
#include <vector>
#include <filesystem>
#include <fcntl.h>
extern std::string gSdRoot;
struct FsFile {
  FILE* f = nullptr;
  std::vector<std::filesystem::path> list;
  size_t at = 0;
  std::filesystem::path p;
  bool ok = false;
  explicit operator bool() const { return ok; }
  bool operator!() const { return !ok; }
  bool isDirectory() const { return std::filesystem::is_directory(p); }
  size_t getName(char* b, size_t n) { auto s = p.filename().string(); if (s.size() >= n) return 0; strcpy(b, s.c_str()); return s.size(); }
  FsFile openNextFile() { FsFile r; if (at < list.size()) { r.p = list[at++]; r.ok = true; } return r; }
  size_t fileSize() { return std::filesystem::file_size(p); }
  bool seekSet(size_t o) { return fseek(f, o, SEEK_SET) == 0; }
  int read(void* b, size_t n) { return fread(b, 1, n, f); }
  size_t write(const void* b, size_t n) { return fwrite(b, 1, n, f); }
  void close() { if (f) fclose(f); f = nullptr; ok = false; }
};
struct SdStub {
  bool begin() { return true; }
  bool ready() { return true; }
  bool ensureDirectoryExists(const char* p) { std::filesystem::create_directories(gSdRoot + p); return true; }
  bool exists(const char* p) { return std::filesystem::exists(gSdRoot + p); }
  bool mkdir(const char* p) { std::error_code e; std::filesystem::create_directories(gSdRoot + p, e); return !e; }
  bool removeDir(const char* p) { return std::filesystem::remove_all(gSdRoot + p) > 0; }
  bool rename(const char* a, const char* b) { std::error_code e; std::filesystem::rename(gSdRoot + a, gSdRoot + b, e); return !e; }
  bool remove(const char* p) { return std::filesystem::remove(gSdRoot + p); }
  FsFile open(const char* path, int flags) {
    FsFile r; r.p = gSdRoot + path;
    if (std::filesystem::is_directory(r.p)) {
      for (auto& e : std::filesystem::directory_iterator(r.p)) r.list.push_back(e.path());
      std::sort(r.list.begin(), r.list.end());
      r.ok = true;
    } else {
      const char* mode = "rb";
      if (flags & O_APPEND) mode = "ab";
      else if (flags & O_WRONLY) mode = "wb";
      r.f = fopen(r.p.c_str(), mode);
      r.ok = r.f != nullptr;
    }
    return r;
  }
};
extern SdStub SdMan;
