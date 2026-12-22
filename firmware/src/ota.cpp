#include "ota.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_ota_ops.h>
#include <freertos/queue.h>
#include <freertos/ringbuf.h>

#include "PadLogic.h"
#include "ble.h"
#include "config.h"
#include "log.h"
#include "subscribers.h"

namespace ota {
namespace {

const char* const kServiceUuid = "a5ef244c-e860-4ce6-8da3-95f62f5d0c74";
const char* const kControlUuid = "b16b22a4-2a5f-49aa-bd1d-67c949086db4";
const char* const kDataUuid = "eb273453-8f5c-41a0-9dbe-0e5c210d6f0d";

// One queued write: this header, then len bytes of the written value.
enum class ItemKind : uint8_t { Control = 1, Data = 2 };
struct ItemHeader {
  ItemKind kind;
  uint8_t flags;  // kEncrypted | kBonded, as the link was when it wrote
  uint16_t conn;
  uint16_t len;
};
constexpr uint8_t kEncrypted = 0x01;
constexpr uint8_t kBonded = 0x02;

// esp_ota_* on the next app slot. Only the OTA writer task calls it.
class EspOtaSink : public pad::OtaSink {
 public:
  bool begin(uint32_t size) override {
    abort();
    part_ = esp_ota_get_next_update_partition(nullptr);
    if (part_ == nullptr) {
      logLine("ota: no update partition\n");
      return false;
    }
    // Erases only the sectors the image needs; takes a few seconds.
    esp_err_t err = esp_ota_begin(part_, size, &handle_);
    if (err != ESP_OK) {
      logLine("ota: esp_ota_begin failed: %s\n", esp_err_to_name(err));
      return false;
    }
    open_ = true;
    return true;
  }

  bool write(const uint8_t* data, size_t len) override {
    if (!open_) return false;
    esp_err_t err = esp_ota_write(handle_, data, len);
    if (err != ESP_OK) {
      logLine("ota: esp_ota_write failed: %s\n", esp_err_to_name(err));
      return false;
    }
    return true;
  }

  bool finish() override {
    if (!open_) return false;
    open_ = false;  // esp_ota_end releases the handle whatever it returns
    esp_err_t err = esp_ota_end(handle_);  // checks the image header and checksum
    if (err != ESP_OK) {
      logLine("ota: esp_ota_end failed: %s\n", esp_err_to_name(err));
      return false;
    }
    err = esp_ota_set_boot_partition(part_);
    if (err != ESP_OK) {
      logLine("ota: set_boot_partition failed: %s\n", esp_err_to_name(err));
      return false;
    }
    return true;
  }

  void abort() override {
    if (open_) {
      esp_ota_abort(handle_);
      open_ = false;
    }
  }

 private:
  const esp_partition_t* part_ = nullptr;
  esp_ota_handle_t handle_ = 0;
  bool open_ = false;
};

EspOtaSink gSink;
pad::OtaSession* gSession = nullptr;
uint32_t gSlotSize = 0;
NimBLEService* gService = nullptr;
NimBLECharacteristic* gControl = nullptr;
bool gWriterRuns = false;
SubscriberSet gControlSubs;
RingbufHandle_t gRing = nullptr;
QueueHandle_t gDisconnects = nullptr;
volatile bool gActive = false;

// Host task state for BUSY: after a data write is dropped, later in-flight
// writes from that link are dropped silently until the phone resends the
// dropped offset, so they do not each cost an ERR_BAD_OFFSET.
bool gDropping = false;
uint16_t gDropConn = BLE_HS_CONN_HANDLE_NONE;
uint32_t gDropOffset = 0;
uint32_t gQueuedEnd = 0;  // offset just past the last data write queued

uint32_t readU32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

const char* statusName(pad::OtaStatus s) {
  switch (s) {
    case pad::OtaStatus::Ready: return "READY";
    case pad::OtaStatus::Progress: return "PROGRESS";
    case pad::OtaStatus::Ok: return "OK";
    case pad::OtaStatus::ErrNotBonded: return "ERR_NOT_BONDED";
    case pad::OtaStatus::ErrSize: return "ERR_SIZE";
    case pad::OtaStatus::ErrBadOffset: return "ERR_BAD_OFFSET";
    case pad::OtaStatus::ErrOverflow: return "ERR_OVERFLOW";
    case pad::OtaStatus::ErrHash: return "ERR_HASH";
    case pad::OtaStatus::ErrFlash: return "ERR_FLASH";
    case pad::OtaStatus::ErrTimeout: return "ERR_TIMEOUT";
    case pad::OtaStatus::ErrState: return "ERR_STATE";
    case pad::OtaStatus::Busy: return "BUSY";
  }
  return "?";
}

// Status notify to one connection, if it subscribed. Safe from any task.
// A notify only fails when the host is out of buffers; they free up as
// packets go out, so the writer task retries. The host task (fromHost) must
// not wait on itself, so it tries once.
void sendStatus(uint16_t conn, const pad::OtaReply& r, bool fromHost = false) {
  if (!r.send || conn == BLE_HS_CONN_HANDLE_NONE || gControl == nullptr) return;
  if (!gControlSubs.contains(conn)) return;
  uint8_t buf[pad::kOtaStatusSize];
  pad::encodeOtaStatus(r, buf);
  const int tries = fromHost ? 1 : 20;
  for (int i = 0; i < tries; i++) {
    if (gControl->notify(buf, sizeof(buf), conn)) return;
    if (i + 1 < tries) vTaskDelay(pdMS_TO_TICKS(5));
  }
}

bool enqueue(ItemKind kind, uint16_t conn, uint8_t flags, const uint8_t* data, size_t len, TickType_t wait) {
  if (len > 0xFFFF) return false;
  void* slot = nullptr;
  const size_t total = sizeof(ItemHeader) + len;
  if (xRingbufferSendAcquire(gRing, &slot, total, wait) != pdTRUE || slot == nullptr) return false;
  ItemHeader h{kind, flags, conn, static_cast<uint16_t>(len)};
  memcpy(slot, &h, sizeof(h));
  if (len > 0) memcpy(static_cast<uint8_t*>(slot) + sizeof(h), data, len);
  xRingbufferSendComplete(gRing, slot);
  return true;
}

// Bonded means bonded AND accepted by the pad's pairing check: a peer the
// pad rejected keeps an encrypted, bonded link until its disconnect
// completes, and writes it already sent are still delivered meanwhile.
uint8_t linkFlags(const NimBLEConnInfo& info) {
  const bool trusted = ble::isTrusted(info.getConnHandle());
  return (info.isEncrypted() ? kEncrypted : 0) | (info.isBonded() && trusted ? kBonded : 0);
}

class ControlCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* chr, NimBLEConnInfo& info) override {
    const NimBLEAttValue v = chr->getValue();
    const uint16_t conn = info.getConnHandle();
    if (conn == gDropConn) gDropping = false;  // a control write restarts the data flow
    // Control writes are rare and the queue is nearly always empty when
    // they come, so waiting a moment here is fine.
    if (!enqueue(ItemKind::Control, conn, linkFlags(info), v.data(), v.size(), pdMS_TO_TICKS(20))) {
      sendStatus(conn, pad::OtaReply{true, pad::OtaStatus::Busy, gQueuedEnd}, true);
    } else if (v.size() > 0 && v.data()[0] == static_cast<uint8_t>(pad::OtaOpcode::Begin)) {
      gQueuedEnd = 0;
    }
  }

  void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo& info, uint16_t subValue) override {
    gControlSubs.set(info.getConnHandle(), (subValue & 0x0001) != 0);
  }
};

class DataCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* chr, NimBLEConnInfo& info) override {
    // WRITE_ENC already refuses unencrypted writes; checked again here.
    if (!info.isEncrypted()) return;
    const NimBLEAttValue v = chr->getValue();
    const uint16_t conn = info.getConnHandle();
    const bool hasOffset = v.size() >= pad::kOtaDataHeader;
    const uint32_t offset = hasOffset ? readU32(v.data()) : 0;

    if (gDropping && conn == gDropConn && hasOffset) {
      if (offset != gDropOffset) return;  // still in flight from before BUSY
      gDropping = false;
    }
    if (enqueue(ItemKind::Data, conn, linkFlags(info), v.data(), v.size(), 0)) {
      if (hasOffset) gQueuedEnd = offset + static_cast<uint32_t>(v.size() - pad::kOtaDataHeader);
      return;
    }
    if (!hasOffset) return;
    gDropping = true;
    gDropConn = conn;
    gDropOffset = offset;
    sendStatus(conn, pad::OtaReply{true, pad::OtaStatus::Busy, offset}, true);
  }
};

// --- writer task: the only caller of gSession and gSink -------------------

uint16_t gOwner = BLE_HS_CONN_HANDLE_NONE;  // link that sent the BEGIN
bool gDataErrorSent = false;  // one ERR_STATE per burst of stray data writes
uint32_t gRebootAtMs = 0;
bool gRebootPending = false;
uint32_t gLastLoggedKb = 0;

void logReply(const char* what, const pad::OtaReply& r) {
  if (!r.send) return;
  if (r.code == pad::OtaStatus::Progress) {
    const uint32_t kb = r.value / 1024;
    if (kb < gLastLoggedKb + 64 && r.value != gSession->expectedSize()) return;
    gLastLoggedKb = kb;
    logLine("ota: %lu / %lu bytes\n", static_cast<unsigned long>(r.value),
            static_cast<unsigned long>(gSession->expectedSize()));
    return;
  }
  logLine("ota: %s -> %s %lu\n", what, statusName(r.code), static_cast<unsigned long>(r.value));
}

void handleControl(const ItemHeader& h, const uint8_t* data, uint32_t now) {
  gDataErrorSent = false;
  if (gSession->receiving() && h.conn != gOwner) {
    // Another client poking at a transfer it does not own.
    pad::OtaReply r{true, pad::OtaStatus::ErrState, gSession->received()};
    logReply("control from another client", r);
    sendStatus(h.conn, r);
    return;
  }
  const bool wasReceiving = gSession->receiving();
  const pad::OtaReply r =
      gSession->onControl(now, data, h.len, (h.flags & kEncrypted) != 0, (h.flags & kBonded) != 0);
  const bool isBegin = h.len > 0 && data[0] == static_cast<uint8_t>(pad::OtaOpcode::Begin);
  if (gSession->receiving() && !wasReceiving) {
    gLastLoggedKb = 0;
    logLine("ota: receiving %lu bytes\n", static_cast<unsigned long>(gSession->expectedSize()));
  }
  logReply(isBegin ? "BEGIN" : "control", r);
  gOwner = (gSession->receiving() || gSession->state() == pad::OtaState::Done) ? h.conn : BLE_HS_CONN_HANDLE_NONE;
  sendStatus(h.conn, r);
  if (gSession->state() == pad::OtaState::Done && !gRebootPending) {
    gRebootPending = true;
    gRebootAtMs = millis() + OTA_REBOOT_DELAY_MS;
    logLine("ota: image verified, restarting in %d ms\n", OTA_REBOOT_DELAY_MS);
  }
}

void handleData(const ItemHeader& h, const uint8_t* data, uint32_t now) {
  if (gSession->receiving()) {
    if (h.conn != gOwner) return;
    const pad::OtaReply r = gSession->onData(now, data, h.len);
    logReply("DATA", r);
    if (!gSession->receiving()) gOwner = BLE_HS_CONN_HANDLE_NONE;
    sendStatus(h.conn, r);
    return;
  }
  if (gSession->state() == pad::OtaState::Done || gDataErrorSent) return;
  gDataErrorSent = true;
  const pad::OtaReply r = gSession->onData(now, data, h.len);
  logReply("DATA while idle", r);
  sendStatus(h.conn, r);
}

void writerTask(void*) {
  for (;;) {
    size_t size = 0;
    auto* item = static_cast<uint8_t*>(xRingbufferReceive(gRing, &size, pdMS_TO_TICKS(50)));

    uint16_t dropped;
    while (xQueueReceive(gDisconnects, &dropped, 0) == pdTRUE) {
      gControlSubs.remove(dropped);
      if (dropped == gOwner && gSession->receiving()) {
        gSession->onDisconnect();
        gOwner = BLE_HS_CONN_HANDLE_NONE;
        logLine("ota: link dropped, transfer aborted\n");
      }
    }

    if (item != nullptr) {
      ItemHeader h;
      memcpy(&h, item, sizeof(h));
      const uint8_t* payload = item + sizeof(h);
      if (size >= sizeof(h) + h.len) {
        if (h.kind == ItemKind::Control) {
          handleControl(h, payload, millis());
        } else {
          handleData(h, payload, millis());
        }
      }
      vRingbufferReturnItem(gRing, item);
    }

    const pad::OtaReply t = gSession->tick(millis());
    if (t.send) {
      logReply("timeout", t);
      sendStatus(gOwner, t);
      gOwner = BLE_HS_CONN_HANDLE_NONE;
    }
    gActive = gSession->receiving() || gRebootPending;

    if (gRebootPending && static_cast<int32_t>(millis() - gRebootAtMs) >= 0) {
      logLine("ota: restarting into the new firmware\n");
      vTaskDelay(pdMS_TO_TICKS(50));  // let the log line out
      esp_restart();
    }
  }
}

}  // namespace

void markRunningAppValid() {
  const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
  if (err != ESP_OK) logLine("ota: mark valid: %s\n", esp_err_to_name(err));
}

void attach(NimBLEServer* server) {
  const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
  gSlotSize = next != nullptr ? next->size : 0;
  static pad::OtaSession session(gSink, pad::OtaConfig{gSlotSize, OTA_TIMEOUT_MS, OTA_PROGRESS_EVERY});
  gSession = &session;

  gRing = xRingbufferCreate(OTA_QUEUE_BYTES, RINGBUF_TYPE_NOSPLIT);
  gDisconnects = xQueueCreate(8, sizeof(uint16_t));

  NimBLEService* svc = server->createService(kServiceUuid);
  gService = svc;
  // READ_ENC on the control characteristic makes NimBLE start pairing when
  // an unencrypted client subscribes to its status notifies.
  gControl = svc->createCharacteristic(kControlUuid, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC |
                                                         NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC |
                                                         NIMBLE_PROPERTY::NOTIFY);
  gControl->setCallbacks(new ControlCallbacks());
  NimBLECharacteristic* data =
      svc->createCharacteristic(kDataUuid, NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::WRITE_ENC);
  data->setCallbacks(new DataCallbacks());
  svc->start();

  // Core 0 with the NimBLE host, below its priority; the touch loop runs on
  // core 1. Flash erase and write stall both cores briefly either way.
  gWriterRuns = xTaskCreatePinnedToCore(writerTask, "ota_writer", 6144, nullptr, 3, nullptr, 0) == pdPASS;
  logLine("ota: update slot %lu bytes\n", static_cast<unsigned long>(gSlotSize));
}

bool ready() {
  // NimBLEServer::start() returns nothing; it fills the service's handle only
  // once every service has registered.
  return gRing != nullptr && gDisconnects != nullptr && gWriterRuns && gService != nullptr &&
         gService->getHandle() != 0;
}

void onDisconnect(uint16_t connHandle) {
  if (connHandle == gDropConn) {
    gDropping = false;
    gDropConn = BLE_HS_CONN_HANDLE_NONE;
  }
  if (gDisconnects != nullptr) xQueueSend(gDisconnects, &connHandle, 0);
}

bool active() { return gActive; }

uint32_t slotSize() { return gSlotSize; }

}  // namespace ota
