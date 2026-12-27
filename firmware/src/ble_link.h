// BLE link: Nordic UART-style service. Phone writes newline-terminated JSON
// lines to RX; device notifies JSON replies and events on TX.
#pragma once
#include <cstddef>
#include <cstdint>

namespace companion {

constexpr size_t kMaxLine = 1024;

struct Line {
  uint16_t len;   // bytes in text (0 when bad)
  bool bad;       // true if the line overflowed kMaxLine
  char text[kMaxLine + 1];
};

// Starts advertising as `deviceName` and serves the UART-style service.
bool bleStart(const char* deviceName);
// Pops one complete received line. Returns false when none is waiting.
bool bleTakeLine(Line& out);
// Sends one line (the caller includes the trailing '\n') on TX if connected.
void bleSend(const char* text);
bool bleConnected();
// True once after each new connection.
bool bleTakeConnect();
// True once after each disconnect; `reason` is the HCI reason code.
bool bleTakeDisconnect(int& reason);

}  // namespace companion
