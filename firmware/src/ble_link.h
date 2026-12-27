// BLE peripheral: a Nordic UART-style service carrying newline-terminated text.
// No pairing and no encryption: see README.
#pragma once
#include <cstddef>
#include <cstdint>

namespace companion {

constexpr size_t kMaxLine = 1024;

struct Line {
  uint16_t len;
  bool bad;  // the line was too long and was thrown away
  char text[kMaxLine + 1];
};

bool bleStart(const char* deviceName);
bool bleTakeLine(Line& out);       // the next line from the phone, if any
void bleSend(const char* text);    // split into as many notifications as needed
bool bleConnected();
// Where the link stands, for the Status screen.
const char* bleStateText();
bool bleTakeConnect();             // true once after each connection
bool bleTakeDisconnect(int& reason);

}  // namespace companion
