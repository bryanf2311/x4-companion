// BLE link: Nordic UART-style service, paired and encrypted. The phone writes
// newline-terminated JSON lines to RX; the device notifies on TX.
#pragma once
#include <cstddef>
#include <cstdint>

namespace companion {

constexpr size_t kMaxLine = 1024;

struct Line {
  uint16_t len;  // bytes in text (0 when bad)
  bool bad;      // true if the line overflowed kMaxLine
  char text[kMaxLine + 1];
};

bool bleStart(const char* deviceName);
bool bleTakeLine(Line& out);
// Sends one line (with its '\n'), split over notifications. Dropped unless paired.
void bleSend(const char* text);
bool bleConnected();    // a paired, authenticated phone is connected
void blePoll();  // call often: notices a secured link even if the callback was missed
// Where the link stands, for the Status screen.
const char* bleStateText();
uint32_t blePasskey();  // code to show while pairing, 0 otherwise
void bleForgetBonds();
bool bleTakeConnect();  // true once after each authenticated connection
bool bleTakeDisconnect(int& reason);

}  // namespace companion
