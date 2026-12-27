#include "ble_link.h"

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

QueueHandle_t lineQueue = nullptr;
NimBLECharacteristic* txChar = nullptr;
volatile bool connected = false;

// Only touched from the NimBLE callback task.
char acc[kMaxLine];
size_t accLen = 0;
bool overflow = false;

void enqueue(const Line& line) {
  if (lineQueue) xQueueSend(lineQueue, &line, 0);  // drop if the UI is behind
}

void onBytes(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    char c = static_cast<char>(p[i]);
    if (c == '\n') {
      Line line{};
      if (overflow) {
        line.bad = true;
      } else {
        // Trim a trailing '\r' from CRLF senders.
        if (accLen > 0 && acc[accLen - 1] == '\r') --accLen;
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
  void onConnect(NimBLEServer* /*server*/, NimBLEConnInfo& /*info*/) override {
    connected = true;
  }
  void onDisconnect(NimBLEServer* /*server*/, NimBLEConnInfo& /*info*/, int /*reason*/) override {
    connected = false;
    accLen = 0;
    overflow = false;
    NimBLEDevice::getAdvertising()->start();  // keep advertising for the next phone
  }
};

}  // namespace

bool bleStart(const char* deviceName) {
  lineQueue = xQueueCreate(4, sizeof(Line));
  if (!lineQueue) return false;

  NimBLEDevice::init(deviceName);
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

}  // namespace companion
