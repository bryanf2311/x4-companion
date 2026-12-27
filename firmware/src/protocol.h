// Phone -> device command handling (one JSON object per BLE line).
#pragma once
#include "ble_link.h"
#include "model.h"

namespace companion {

struct Result {
  char reply[200] = {};        // JSON line to send back, empty for none
  bool changed = false;        // the app store changed
  char changedId[kIdLen] = {}; // which app changed or was removed
  bool hasOpen = false;        // phone asked to open an app
  char openId[kIdLen] = {};
  bool filesChanged = false;   // a book was received
  bool wantHello = false;      // phone asked for device info
};

void handleLine(const Line& line, Result& r);

// Closes an in-progress file transfer and deletes the partial file.
void fileTransferReset();

}  // namespace companion
