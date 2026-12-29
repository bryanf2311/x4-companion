// Installed .xte apps (see APPS.md). Layout: /apps/<id>/<entries>.
#pragma once
#include <cstddef>
#include <cstdint>

namespace companion {

constexpr int kMaxInstalled = 12;
constexpr size_t kMaxBundle = 10 * 1024 * 1024;
constexpr char kIncomingBundle[] = "/apps/.incoming.xte";

enum Permission : uint8_t { PermNet = 1, PermPhone = 2, PermStorage = 4, PermBooks = 8 };

struct AppInfo {
  char id[24];
  char name[40];
  char version[12];
  bool phone;  // has a phone.js half
  uint8_t permissions;
};

bool validAppId(const char* id);
bool readInstalled(const char* id, AppInfo& out);
int listInstalled(AppInfo* out, int cap);  // sorted by name
// Verifies the signed bundle at `path` and installs it. Nothing changes on failure.
bool installBundle(const char* path, char* err, size_t errCap);
bool uninstallApp(const char* id);

}  // namespace companion
