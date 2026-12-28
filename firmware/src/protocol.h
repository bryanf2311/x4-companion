// Phone -> device command handling (one JSON object per BLE line).
#pragma once
#include <string>

#include "ble_link.h"
#include "model.h"

namespace companion {

struct Result {
  std::string reply;           // JSON line to send back, empty for none
  bool changed = false;        // the app store changed
  char changedId[kIdLen] = {}; // which app changed or was removed
  bool hasOpen = false;        // phone asked to open an app
  char openId[kIdLen] = {};
  bool filesChanged = false;   // a book was received
  bool wantHello = false;      // phone asked for device info
  bool appsChanged = false;    // an .xte app was installed or removed
  char appsId[kIdLen] = {};    // which one
  bool hasRun = false;         // phone asked to open an installed app
  char runId[kIdLen] = {};
  bool hasMsg = false;         // message for the open app
  char msgId[kIdLen] = {};
  std::string msg;             // its JSON
  bool netChanged = false;     // Wi-Fi or store settings were saved
  bool netTest = false;        // ... and there is a network to try
  bool wantOta = false;        // phone asked for the update screen
  bool dashChanged = false;    // the phone sent the brief code, a town or the time
  uint32_t hlAck = 0;          // the highlight the phone answered for
  bool hlOk = false;           // ... and Readwise took it
};

void handleLine(const Line& line, Result& r);

// Closes an in-progress file transfer and deletes the partial file.
void fileTransferReset();

}  // namespace companion
