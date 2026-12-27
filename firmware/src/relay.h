// Internet through the iPhone: the X4 names an address, the phone fetches it and
// streams the body back over Bluetooth. See APPS.md, "Phone relay".
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include "ble_link.h"

namespace companion {

void relaySetCapable(bool capable);  // the connected app said it can relay
bool relayAvailable();               // ... and the phone is still connected

// Streams a GET through the phone. `sink(data, n, total)` returns false to stop.
bool relayFetch(const std::string& url, size_t max, int& status, std::string& err,
                const std::function<bool(const uint8_t*, size_t, size_t)>& sink);

// Set by the UI: true when the user wants to give up on the transfer.
extern bool (*relayCancelled)();

// Lines from the phone that arrived during a transfer and are not part of it.
bool relayTakeDeferred(Line& out);

}  // namespace companion
