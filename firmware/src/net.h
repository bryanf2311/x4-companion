// Wi-Fi and HTTPS. Wi-Fi is only on while something is being fetched.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace companion {

struct NetConfig {
  std::string ssid, pass, store;
};

NetConfig netLoad();
void netSave(const NetConfig& config);

struct Network {
  std::string ssid;
  int rssi;
  bool open;
};

// Visible networks, strongest first, one entry per name.
bool netScan(std::vector<Network>& out, std::string& err);
// Joins a network without saving it. message: IP address, or why it failed.
bool netJoin(const std::string& ssid, const std::string& pass, std::string& message);
bool netConnect(std::string& message);  // the saved network
void netOff();

// GET into a string. False on a network error or a body larger than `max`.
bool netGet(const std::string& url, std::string& body, size_t max, int& status, std::string& err);
bool netDownload(const std::string& url, const char* sdPath, size_t max, std::string& err);

// Downloads a firmware image into the spare slot, checks its hash and signature,
// and only then selects it for the next boot.
bool netFirmware(const std::string& url, size_t size, const uint8_t* sig, size_t sigLen,
                 void (*progress)(int percent), std::string& err);

}  // namespace companion
