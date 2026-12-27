#include "ble_link.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include <cstring>

namespace companion {
namespace {

// Our own service UUID: the generic Nordic UART one is shared by other gadgets, and
// the phone would connect to those instead. Must match BLEClient.swift.
constexpr char kServiceUuid[] = "f7291a74-f7fd-43ab-b8bb-954749fd88ab";
constexpr char kRxUuid[] = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";  // phone -> device
constexpr char kTxUuid[] = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";  // device -> phone

// Lower transmit power keeps current peaks down on battery (brownout risk).
constexpr int8_t kTxPowerDbm = 0;

QueueHandle_t lineQueue = nullptr;
NimBLECharacteristic* txChar = nullptr;
volatile bool connected = false;
volatile bool connectFlag = false;
volatile bool disconnectFlag = false;
volatile int lastReason = 0;
volatile uint16_t connHandle = BLE_HS_CONN_HANDLE_NONE;
volatile uint32_t lines = 0;  // received on this connection

// Only touched from the NimBLE callback task.
char acc[kMaxLine];
size_t accLen = 0;
bool overflow = false;

void enqueue(const Line& line) {
  ++lines;
  if (lineQueue) xQueueSend(lineQueue, &line, 0);  // drop if the app is behind
}

void onBytes(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    char c = static_cast<char>(p[i]);
    if (c == '\n') {
      Line line{};
      if (overflow) {
        line.bad = true;
      } else {
        if (accLen > 0 && acc[accLen - 1] == '\r') --accLen;  // CRLF senders
        memcpy(line.text, acc, accLen);
        line.text[accLen] = '\0';
        line.len = static_cast<uint16_t>(accLen);
      }
      enqueue(line);
      accLen = 0;
      overflow = false;
    } else if (accLen < kMaxLine) {
      acc[accLen++] = c;
    } else {
      overflow = true;
    }
  }
}

class RxCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo& /*info*/) override {
    NimBLEAttValue value = c->getValue();
    onBytes(value.data(), value.size());
  }
};

class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* server, NimBLEConnInfo& info) override {
    connHandle = info.getConnHandle();
    lines = 0;
    connected = true;
    connectFlag = true;
    Serial.println("BLE connected");
    // Longer supervision timeout (4 s) and a relaxed 30-50 ms interval so brief
    // radio stalls don't drop the link. iOS may renegotiate.
    server->updateConnParams(info.getConnHandle(), 24, 40, 0, 400);
  }
  void onDisconnect(NimBLEServer* /*server*/, NimBLEConnInfo& /*info*/, int reason) override {
    disconnectFlag = true;
    connected = false;
    connHandle = BLE_HS_CONN_HANDLE_NONE;
    lastReason = reason;
    accLen = 0;
    overflow = false;
    Serial.printf("BLE disconnected, reason 0x%02x\n", reason);
    NimBLEDevice::getAdvertising()->start();  // keep advertising for the next phone
  }
};

}  // namespace

bool bleStart(const char* deviceName) {
  lineQueue = xQueueCreate(12, sizeof(Line));
  if (!lineQueue) return false;

  NimBLEDevice::init(deviceName);
  NimBLEDevice::setPower(kTxPowerDbm);

  NimBLEServer* server = NimBLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());

  NimBLEService* service = server->createService(kServiceUuid);
  NimBLECharacteristic* rx = service->createCharacteristic(
      kRxUuid, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  rx->setCallbacks(new RxCallbacks());
  txChar = service->createCharacteristic(kTxUuid, NIMBLE_PROPERTY::NOTIFY);
  service->start();

  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  NimBLEAdvertisementData advData;
  advData.setFlags(BLE_HS_ADV_F_DISC_GEN);
  advData.addServiceUUID(kServiceUuid);
  NimBLEAdvertisementData scanData;
  scanData.setName(deviceName);
  adv->setAdvertisementData(advData);
  adv->setScanResponseData(scanData);
  return adv->start();
}

bool bleTakeLine(Line& out) {
  if (!lineQueue) return false;
  return xQueueReceive(lineQueue, &out, 0) == pdTRUE;
}

void bleSend(const char* text) {
  if (!txChar || !connected) return;
  const auto* p = reinterpret_cast<const uint8_t*>(text);
  size_t left = strlen(text);
  const uint16_t mtu = NimBLEDevice::getServer()->getPeerMTU(connHandle);
  const size_t chunk = mtu > 23 ? mtu - 3 : 20;
  while (left > 0 && connected) {
    const size_t n = left < chunk ? left : chunk;
    bool sent = false;
    for (int tries = 0; tries < 20 && !sent; ++tries) {
      sent = txChar->notify(p, n, connHandle);
      if (!sent) delay(10);  // the radio's buffers are full
    }
    if (!sent) return;
    p += n;
    left -= n;
  }
}

bool bleConnected() { return connected; }

const char* bleStateText() {
  static char text[32];
  if (!connected) return NimBLEDevice::getAdvertising()->isAdvertising() ? "advertising" : "not advertising";
  snprintf(text, sizeof text, "connected, %lu messages", static_cast<unsigned long>(lines));
  return text;
}

bool bleTakeConnect() {
  if (!connectFlag) return false;
  connectFlag = false;
  return true;
}

bool bleTakeDisconnect(int& reason) {
  if (!disconnectFlag) return false;
  disconnectFlag = false;
  reason = lastReason;
  return true;
}

}  // namespace companion
