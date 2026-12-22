#include "ble.h"

#include <Arduino.h>
// Must come before NimBLE: its constructor tells the Arduino core (3.3.x)
// that a BLE library is linked. Without it initArduino() releases the BLE
// controller's memory before setup() runs and NimBLEDevice::init() fails.
// NimBLE-Arduino 2.3.6 does not include it by itself.
#include <esp32-hal-alloc-ble-mem.h>
// clang-format off
#include <NimBLEDevice.h>
#include <NimBLEHIDDevice.h>
#include <nimble/nimble/host/include/host/ble_store.h>
// clang-format on
#include <freertos/queue.h>
#include <string.h>

#include "config.h"
#include "log.h"
#include "ota.h"
#include "subscribers.h"

namespace ble {
namespace {

const char* const kStrokeServiceUuid = "8110cd5b-763d-4234-9877-554292282f6f";
const char* const kStrokeCharUuid = "a9b59d1c-7e17-462c-a6af-f564cae1af5a";

constexpr uint8_t kConsumerReportId = 1;

// One 16-bit consumer-control usage per report (array input), so any media
// key can be sent: [usage lo][usage hi], then [0][0] for the release.
uint8_t kReportMap[] = {
    0x05, 0x0C,        // Usage Page (Consumer)
    0x09, 0x01,        // Usage (Consumer Control)
    0xA1, 0x01,        // Collection (Application)
    0x85, kConsumerReportId,  //   Report ID (1)
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xFF, 0x03,  //   Logical Maximum (1023)
    0x19, 0x00,        //   Usage Minimum (0)
    0x2A, 0xFF, 0x03,  //   Usage Maximum (1023)
    0x75, 0x10,        //   Report Size (16)
    0x95, 0x01,        //   Report Count (1)
    0x81, 0x00,        //   Input (Data, Array, Absolute)
    0xC0,              // End Collection
};

NimBLEServer* gServer = nullptr;
NimBLEHIDDevice* gHid = nullptr;
NimBLECharacteristic* gStroke = nullptr;
NimBLECharacteristic* gKeys = nullptr;  // HID input report
SubscriberSet gStrokeSubs;
SubscriberSet gKeySubs;

enum class TxKind : uint8_t { Stroke, Key };
struct TxItem {
  TxKind kind;
  uint8_t len;
  uint8_t data[pad::StrokePacket::kMaxSize];
};
QueueHandle_t gTx = nullptr;
constexpr UBaseType_t kTxDepth = 48;  // a few seconds of scribble

// --- pairing window ------------------------------------------------------
//
// Known peers: bonded at boot, or bonded during the window, with the LTK the
// pad recorded for each. A known address with a different key re-paired
// (pad::judgePairing() in Pairing.h). Guarded by a spinlock: the host task
// adds, the loop task clears ('x').
constexpr size_t kLtkSize = 16;
struct KnownPeer {
  NimBLEAddress addr;
  uint8_t ltk[kLtkSize];
  bool haveKey;
};
portMUX_TYPE gKnownLock = portMUX_INITIALIZER_UNLOCKED;
constexpr size_t kMaxKnown = 8;
KnownPeer gKnown[kMaxKnown];
size_t gKnownCount = 0;

// Links the pad decided to trust (onAuthenticationComplete): a known peer
// with its recorded key, or a bond the pairing window allowed. Keys and
// stroke points go only to these, and only these count as bonded for OTA.
// A link the pad rejected stays encrypted and bonded until its disconnect
// completes, so encryption alone is not enough.
SubscriberSet gTrusted;

// The LTK NimBLE stored for this identity, if any.
bool readLtk(const NimBLEAddress& id, uint8_t out[kLtkSize]) {
  struct ble_store_key_sec key;
  memset(&key, 0, sizeof(key));
  key.peer_addr = *id.getBase();
  struct ble_store_value_sec value;
  memset(&value, 0, sizeof(value));
  if (ble_store_read_our_sec(&key, &value) != 0 || !value.ltk_present) return false;
  memcpy(out, value.ltk, kLtkSize);
  return true;
}

// True when a is known; copies its recorded key into ltk (haveKey false if
// none was recorded).
bool knownLookup(const NimBLEAddress& a, uint8_t ltk[kLtkSize], bool* haveKey) {
  bool found = false;
  portENTER_CRITICAL(&gKnownLock);
  for (size_t i = 0; i < gKnownCount && !found; i++) {
    if (gKnown[i].addr == a) {
      found = true;
      *haveKey = gKnown[i].haveKey;
      memcpy(ltk, gKnown[i].ltk, kLtkSize);
    }
  }
  portEXIT_CRITICAL(&gKnownLock);
  return found;
}

size_t knownCount() {
  portENTER_CRITICAL(&gKnownLock);
  const size_t n = gKnownCount;
  portEXIT_CRITICAL(&gKnownLock);
  return n;
}

// Adds a, or updates its key if it is known already.
void knownPut(const NimBLEAddress& a, const uint8_t ltk[kLtkSize], bool haveKey) {
  portENTER_CRITICAL(&gKnownLock);
  size_t i = 0;
  while (i < gKnownCount && !(gKnown[i].addr == a)) i++;
  if (i == gKnownCount) {
    if (gKnownCount == kMaxKnown) {  // drop the oldest
      for (size_t j = 1; j < kMaxKnown; j++) gKnown[j - 1] = gKnown[j];
      gKnownCount--;
      i = gKnownCount;
    }
    gKnownCount++;
  }
  gKnown[i].addr = a;
  gKnown[i].haveKey = haveKey;
  if (haveKey) {
    memcpy(gKnown[i].ltk, ltk, kLtkSize);
  } else {
    memset(gKnown[i].ltk, 0, kLtkSize);
  }
  portEXIT_CRITICAL(&gKnownLock);
}

void knownClear() {
  portENTER_CRITICAL(&gKnownLock);
  gKnownCount = 0;
  portEXIT_CRITICAL(&gKnownLock);
}

// Bonds other than this address (so a phone re-pairing does not count
// itself).
size_t otherBonds(const NimBLEAddress& a) {
  size_t n = 0;
  const int total = NimBLEDevice::getNumBonds();
  for (int i = 0; i < total; i++) {
    if (!(NimBLEDevice::getBondedAddress(i) == a)) n++;
  }
  return n;
}

bool linkUp(uint16_t conn) {
  struct ble_gap_conn_desc desc;
  return ble_gap_conn_find(conn, &desc) == 0;
}

bool linkEncrypted(uint16_t conn) {
  struct ble_gap_conn_desc desc;
  return ble_gap_conn_find(conn, &desc) == 0 && desc.sec_state.encrypted;
}

// --- callbacks -------------------------------------------------------------

class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* server, NimBLEConnInfo& info) override {
    logLine("ble: connected %s (handle %u)\n", info.getAddress().toString().c_str(), info.getConnHandle());
    // Legacy advertising stops on a connection; keep it going so a laptop
    // can connect for an update while the phone is connected.
    if (server->getConnectedCount() < BLE_MAX_CLIENTS) NimBLEDevice::startAdvertising();
  }

  void onDisconnect(NimBLEServer*, NimBLEConnInfo& info, int reason) override {
    const uint16_t conn = info.getConnHandle();
    gTrusted.remove(conn);
    gStrokeSubs.remove(conn);
    gKeySubs.remove(conn);
    ota::onDisconnect(conn);
    logLine("ble: disconnected handle %u, reason 0x%x\n", conn, reason);
    // NimBLE restarts advertising by itself (advertiseOnDisconnect).
  }

  void onAuthenticationComplete(NimBLEConnInfo& info) override {
    const uint16_t conn = info.getConnHandle();
    gTrusted.remove(conn);
    if (!info.isEncrypted()) {
      logLine("ble: pairing failed (handle %u)\n", conn);
      return;
    }
    const NimBLEAddress id = info.getIdAddress();
    uint8_t recorded[kLtkSize];
    bool recordedKey = false;
    const bool known = knownLookup(id, recorded, &recordedKey);
    uint8_t current[kLtkSize];
    const bool haveCurrent = info.isBonded() && readLtk(id, current);
    const bool sameKey = known && recordedKey && haveCurrent && memcmp(recorded, current, kLtkSize) == 0;
    // Other peers: the bond store, or the addresses known since boot (a
    // rejected re-pair deletes a bond, but its address stays known).
    const size_t knownOthers = knownCount() - (known ? 1 : 0);
    const size_t bondOthers = otherBonds(id);
    const size_t others = knownOthers > bondOthers ? knownOthers : bondOthers;

    switch (pad::judgePairing(millis(), PAIRING_WINDOW_MS, others, known, sameKey)) {
      case pad::PairingVerdict::AcceptKnown:
        gTrusted.set(conn, true);
        logLine("ble: %s encrypted (paired phone)\n", id.toString().c_str());
        return;
      case pad::PairingVerdict::AcceptNew:
        if (info.isBonded()) knownPut(id, current, haveCurrent);
        gTrusted.set(conn, true);
        logLine("ble: %s paired%s\n", id.toString().c_str(), info.isBonded() ? " and bonded" : " (no bond)");
        return;
      case pad::PairingVerdict::Reject:
        break;
    }
    // A new phone after the pairing window, or a known address that paired
    // again (a new key: possibly someone claiming a paired phone's
    // address). Forget the keys it just got and drop it. NimBLE already
    // replaced the old bond on a repeat pairing, so the genuine phone has
    // to pair again inside the window: power-cycle the pad, then pair.
    // The address stays known so the now emptier store cannot reopen
    // pairing for anyone.
    logLine("ble: %s rejected (%s), pairing window closed\n", id.toString().c_str(),
            known ? "paired again with a new key" : "unknown");
    if (info.isBonded()) NimBLEDevice::deleteBond(id);
    gServer->disconnect(conn, BLE_ERR_AUTH_FAIL);
  }
};

class SubscribeCallbacks : public NimBLECharacteristicCallbacks {
 public:
  explicit SubscribeCallbacks(SubscriberSet& set) : set_(set) {}
  void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo& info, uint16_t subValue) override {
    set_.set(info.getConnHandle(), (subValue & 0x0001) != 0);
  }

 private:
  SubscriberSet& set_;
};

// Store full: NimBLE's default deletes the oldest bond to make room, for a
// bond record and also for a CCCD (subscription) record. After the pairing
// window that would let an unknown phone push out a paired one before it is
// rejected, or let a laptop's subscriptions silently unpair the phone, so
// refuse. CONFIG_BT_NIMBLE_MAX_CCCDS in platformio.ini leaves room for the
// subscriptions of the phone and a laptop together.
class DeviceCallbacks : public NimBLEDeviceCallbacks {
  int onStoreStatus(struct ble_store_status_event* event, void* arg) override {
    if (event->event_code == BLE_STORE_EVENT_OVERFLOW) {
      const int type = event->overflow.obj_type;
      const bool bondRecord = type == BLE_STORE_OBJ_TYPE_OUR_SEC || type == BLE_STORE_OBJ_TYPE_PEER_SEC ||
                              type == BLE_STORE_OBJ_TYPE_PEER_ADDR;
      const bool cccdRecord = type == BLE_STORE_OBJ_TYPE_CCCD;
      // The store is full, so at least one bond exists.
      if ((bondRecord || cccdRecord) && !pad::acceptNewBond(millis(), 1, PAIRING_WINDOW_MS)) {
        logLine("ble: %s store full, pairing window closed: not replacing a bond\n",
                cccdRecord ? "subscription" : "bond");
        return BLE_HS_ESTORE_CAP;
      }
    }
    return NimBLEDeviceCallbacks::onStoreStatus(event, arg);
  }
};

// --- sender task -------------------------------------------------------------

// A notify fails only when the host is out of buffers, which free up as
// packets go out: retry a little.
bool notifyTo(NimBLECharacteristic* chr, const uint8_t* data, size_t len, uint16_t conn, int tries) {
  for (int i = 0; i < tries; i++) {
    if (chr->notify(data, len, conn)) return true;
    if (!linkUp(conn)) return false;
    vTaskDelay(pdMS_TO_TICKS(5));
  }
  return false;
}

void sendKeyTo(uint16_t conn, uint16_t usage) {
  const uint8_t press[2] = {static_cast<uint8_t>(usage & 0xFF), static_cast<uint8_t>(usage >> 8)};
  const uint8_t release[2] = {0, 0};
  if (!notifyTo(gKeys, press, sizeof(press), conn, 20)) return;
  vTaskDelay(pdMS_TO_TICKS(KEY_PRESS_MS));
  // A key left down would auto-repeat on the phone (or start the assistant
  // for play/pause), so the release gets far more patience than the press.
  if (!notifyTo(gKeys, release, sizeof(release), conn, 100)) {
    logLine("ble: key release not delivered to handle %u, dropping the link\n", conn);
    gServer->disconnect(conn);
  }
}

void senderTask(void*) {
  TxItem item;
  uint16_t subs[SubscriberSet::kMax];
  for (;;) {
    if (xQueueReceive(gTx, &item, portMAX_DELAY) != pdTRUE) continue;
    if (item.kind == TxKind::Stroke) {
      const size_t n = gStrokeSubs.snapshot(subs);
      for (size_t i = 0; i < n; i++) {
        if (isTrusted(subs[i]) && linkEncrypted(subs[i])) notifyTo(gStroke, item.data, item.len, subs[i], 10);
      }
    } else {
      const uint16_t usage = static_cast<uint16_t>(item.data[0] | (item.data[1] << 8));
      const size_t n = gKeySubs.snapshot(subs);
      for (size_t i = 0; i < n; i++) {
        if (isTrusted(subs[i]) && linkEncrypted(subs[i])) sendKeyTo(subs[i], usage);
      }
    }
  }
}

bool enqueue(const TxItem& item) {
  if (gTx == nullptr) return false;
  return xQueueSend(gTx, &item, 0) == pdTRUE;
}

bool setupAdvertising() {
  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->setAppearance(GENERIC_HID);  // 0x03C0
  adv->addServiceUUID(gHid->getHidService()->getUUID());
  // Flags, appearance, the HID UUID and the 17-character name just fit the
  // 31-byte packet; if a longer name is configured it goes to the scan
  // response instead.
  if (!adv->setName(BLE_DEVICE_NAME)) {
    adv->enableScanResponse(true);
    adv->setName(BLE_DEVICE_NAME);
  }
  if (adv->start()) return true;
  logLine("ble: advertising did not start\n");
  return false;
}

}  // namespace

bool isTrusted(uint16_t connHandle) { return gTrusted.contains(connHandle); }

bool begin() {
  NimBLEDevice::setDeviceCallbacks(new DeviceCallbacks());
  if (!NimBLEDevice::init(BLE_DEVICE_NAME)) {
    // Nothing else can work without the host; the touch loop still runs.
    logLine("ble: init failed, Bluetooth is off\n");
    return false;
  }
  gTx = xQueueCreate(kTxDepth, sizeof(TxItem));
  NimBLEDevice::setPower(BLE_TX_POWER_DBM);
  // Just Works (no screen, no keys), bonding, LE Secure Connections.
  NimBLEDevice::setSecurityAuth(true, false, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

  // Every bond at boot is known, with the key it was made with.
  const int bonds = NimBLEDevice::getNumBonds();
  for (int i = 0; i < bonds; i++) {
    const NimBLEAddress a = NimBLEDevice::getBondedAddress(i);
    uint8_t ltk[kLtkSize];
    const bool haveKey = readLtk(a, ltk);
    knownPut(a, ltk, haveKey);
    if (!haveKey) logLine("ble: no key on record for %s\n", a.toString().c_str());
  }

  gServer = NimBLEDevice::createServer();
  gServer->setCallbacks(new ServerCallbacks());
  gServer->advertiseOnDisconnect(true);

  // HID: device information, HID and battery services.
  gHid = new NimBLEHIDDevice(gServer);
  gHid->setManufacturer("Capacitor Surface");
  // Vendor id source 0x02 (USB-IF), Espressif's VID, a product id of our own.
  gHid->setPnp(0x02, 0x303A, 0x4353, 0x0100);
  gHid->setHidInfo(0x00, 0x01);  // no country code; remote wake
  gHid->setReportMap(kReportMap, sizeof(kReportMap));
  gKeys = gHid->getInputReport(kConsumerReportId);  // NOTIFY, READ_ENC
  gKeys->setCallbacks(new SubscribeCallbacks(gKeySubs));
  gHid->setBatteryLevel(100);  // car USB power
  gHid->startServices();

  // Stroke points for handwriting on the phone. READ_ENC makes NimBLE start
  // pairing when an unencrypted client subscribes; the sender also skips
  // unencrypted links.
  NimBLEService* strokeSvc = gServer->createService(kStrokeServiceUuid);
  gStroke = strokeSvc->createCharacteristic(
      kStrokeCharUuid, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::NOTIFY,
      pad::StrokePacket::kMaxSize);
  gStroke->setCallbacks(new SubscribeCallbacks(gStrokeSubs));
  strokeSvc->start();

  ota::attach(gServer);

  gServer->start();
  const bool canUpdate = ota::ready();
  if (!canUpdate) logLine("ble: the update service did not start\n");
  const bool advertising = setupAdvertising();

  // Below the NimBLE host's priority, on its core; the touch loop is on
  // core 1 and never waits for this task.
  xTaskCreatePinnedToCore(senderTask, "ble_sender", 4096, nullptr, 4, nullptr, 0);

  if (advertising) logLine("ble: advertising as \"%s\", %d paired phone(s), pairing window %lu s\n", BLE_DEVICE_NAME, bonds,
          static_cast<unsigned long>(PAIRING_WINDOW_MS / 1000));
  return advertising && canUpdate;
}

bool sendStroke(const pad::StrokePacket& packet) {
  TxItem item{TxKind::Stroke, packet.len, {}};
  if (packet.len > sizeof(item.data)) return false;
  memcpy(item.data, packet.data, packet.len);
  return enqueue(item);
}

bool sendKey(uint16_t usage) {
  TxItem item{TxKind::Key, 2, {}};
  item.data[0] = static_cast<uint8_t>(usage & 0xFF);
  item.data[1] = static_cast<uint8_t>(usage >> 8);
  return enqueue(item);
}

void forgetBonds() {
  if (gServer == nullptr) {
    logLine("ble: Bluetooth is not running\n");
    return;
  }
  NimBLEDevice::deleteAllBonds();
  knownClear();
  {
    for (uint16_t conn : gServer->getPeerDevices()) gServer->disconnect(conn);
  }
  logLine("ble: forgot every paired phone; pairing is open until one pairs\n");
}

void printStatus() {
  if (gServer == nullptr) {
    logLine("ble: not running (init failed)\n");
    return;
  }
  const uint32_t up = millis();
  const int bonds = NimBLEDevice::getNumBonds();
  const bool open = pad::acceptNewBond(up, static_cast<size_t>(bonds), PAIRING_WINDOW_MS);
  uint16_t subs[SubscriberSet::kMax];
  logLine("ble: %u connected, %u stroke / %u key subscribers, %d paired, pairing %s, ota %s\n",
          gServer->getConnectedCount(), static_cast<unsigned>(gStrokeSubs.snapshot(subs)),
          static_cast<unsigned>(gKeySubs.snapshot(subs)), bonds, open ? "open" : "closed",
          ota::active() ? "receiving" : "idle");
}

}  // namespace ble
