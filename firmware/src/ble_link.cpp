#include "ble_link.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include <cstring>

namespace companion {
namespace {

// Nordic UART Service UUIDs (same as most generic BLE serial apps).
constexpr char kServiceUuid[] = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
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

// Only touched from the NimBLE callback task.
char acc[kMaxLine];
size_t accLen = 0;
bool overflow = false;

void enqueue(const Line& line) {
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
    connected = true;
    connectFlag = true;
    Serial.println("BLE connected");
    // Longer supervision timeout (4 s) and a relaxed 30-50 ms interval so brief
    // radio stalls don't drop the link. iOS may renegotiate.
    server->updateConnParams(info.getConnHandle(), 24, 40, 0, 400);
  }
  void onDisconnect(NimBLEServer* /*server*/, NimBLEConnInfo& /*info*/, int reason) override {
    connected = false;
    disconnectFlag = true;
    lastReason = reason;
    accLen = 0;
    overflow = false;
    Serial.printf("BLE disconnected, reason 0x%02x\n", reason);
    NimBLEDevice::getAdvertising()->start();  // keep advertising for the next phone
  }
};

}  // namespace

bool bleStart(const char* deviceName) {
  lineQueue = xQueueCreate(8, sizeof(Line));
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
  txChar->setValue(reinterpret_cast<const uint8_t*>(text), strlen(text));
  txChar->notify();
}

bool bleConnected() { return connected; }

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
