#include "ble_link.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_random.h>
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
volatile uint16_t connHandle = BLE_HS_CONN_HANDLE_NONE;
volatile uint16_t mtu = 23;
volatile uint32_t passkey = 0;
const char* volatile state = "advertising";

// The link is paired and encrypted: the phone may now be talked to.
void markConnected(NimBLEConnInfo& info) {
  passkey = 0;
  connHandle = info.getConnHandle();
  mtu = info.getMTU();
  state = "secured";
  if (connected) return;
  connected = true;
  connectFlag = true;
  Serial.println("BLE secured");
}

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
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo& info) override {
    // RX only accepts writes on an encrypted, authenticated link, so a write proves it.
    if (!connected) markConnected(info);
    NimBLEAttValue value = c->getValue();
    onBytes(value.data(), value.size());
  }
};

class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* server, NimBLEConnInfo& info) override {
    connHandle = info.getConnHandle();
    mtu = 23;
    state = "linked, not secured";
    Serial.println("BLE link up");
    // Longer supervision timeout (4 s) and a relaxed 30-50 ms interval so brief
    // radio stalls don't drop the link. iOS may renegotiate.
    server->updateConnParams(info.getConnHandle(), 24, 40, 0, 400);
    // The phone starts pairing itself when its first write is refused (Apple's
    // guidance). Asking from this side as well can make the two collide.
  }
  void onMTUChange(uint16_t value, NimBLEConnInfo& /*info*/) override { mtu = value; }
  uint32_t onPassKeyDisplay() override {
    passkey = 100000 + esp_random() % 900000;
    return passkey;
  }
  void onAuthenticationComplete(NimBLEConnInfo& info) override {
    passkey = 0;
    if (info.isEncrypted() && info.isAuthenticated()) {
      markConnected(info);
    } else {
      state = info.isEncrypted() ? "failed: no code used" : "failed: not encrypted";
      Serial.println("BLE pairing failed");
      NimBLEDevice::getServer()->disconnect(info.getConnHandle());
    }
  }
  void onDisconnect(NimBLEServer* /*server*/, NimBLEConnInfo& /*info*/, int reason) override {
    disconnectFlag = true;  // also for links that never got secured
    connected = false;
    passkey = 0;
    connHandle = BLE_HS_CONN_HANDLE_NONE;
    lastReason = reason;
    if (strncmp(state, "failed", 6)) state = "advertising";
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
  NimBLEDevice::setMTU(247);
  // Bonding, man-in-the-middle protection, LE Secure Connections. The X4 shows the code.
  NimBLEDevice::setSecurityAuth(true, true, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);
  // Exchange identity keys too: an iPhone changes its address, and without its
  // identity key the X4 cannot recognise a phone it has already paired.
  NimBLEDevice::setSecurityInitKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
  NimBLEDevice::setSecurityRespKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);

  NimBLEServer* server = NimBLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());

  NimBLEService* service = server->createService(kServiceUuid);
  NimBLECharacteristic* rx = service->createCharacteristic(
      kRxUuid, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::WRITE_ENC |
                   NIMBLE_PROPERTY::WRITE_AUTHEN);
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

uint32_t blePasskey() { return passkey; }

const char* bleStateText() { return state; }

void blePoll() {
  if (connected || connHandle == BLE_HS_CONN_HANDLE_NONE) return;
  NimBLEConnInfo info = NimBLEDevice::getServer()->getPeerInfoByHandle(connHandle);
  if (info.isEncrypted() && info.isAuthenticated()) markConnected(info);
}

void bleForgetBonds() {
  NimBLEDevice::deleteAllBonds();
  if (connHandle != BLE_HS_CONN_HANDLE_NONE) NimBLEDevice::getServer()->disconnect(connHandle);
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
