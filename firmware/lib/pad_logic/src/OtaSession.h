// Firmware update over Bluetooth: the protocol state machine, with no flash
// or BLE code. The platform implements OtaSink (esp_ota_* on the ESP32, a
// fake in the tests) and sends each OtaReply as a status notify on the OTA
// control characteristic (docs/ble-protocol.md).
//
// Control writes: BEGIN [0x01][size u32][sha256 32 bytes], END [0x02],
// ABORT [0x03]. Data writes: [offset u32][payload]. Status notify:
// [code u8][value u32], little endian (encodeOtaStatus()).
//
// Rules:
//  - BEGIN only on an encrypted AND bonded link (ERR_NOT_BONDED), with
//    0 < size <= slotSize (ERR_SIZE, value = slot size). sink.begin() false
//    is ERR_FLASH. Success replies READY (value = slot size).
//  - DATA offset must equal the bytes received so far. Otherwise
//    ERR_BAD_OFFSET (value = the expected offset) and the session keeps
//    receiving, so the phone resumes from there. Repeats of the same
//    mismatch are not re-reported until data is accepted again, so a burst
//    of in-flight packets costs one notify.
//  - Bytes past the announced size: ERR_OVERFLOW (failure).
//  - Accepted data goes to the running SHA-256 and sink.write() (false is
//    ERR_FLASH). PROGRESS (value = bytes received) whenever the count
//    crosses a multiple of progressEvery, and once more when it reaches size.
//  - END before every byte arrived: ERR_BAD_OFFSET (value = bytes received),
//    still receiving. END with a different SHA-256: ERR_HASH (failure). Only
//    then sink.finish() (it sets the boot partition): false is ERR_FLASH,
//    true replies OK (value = size) and the session is Done; the platform
//    reboots.
//  - ABORT any time while receiving: sink.abort(), replies READY (value =
//    slot size), meaning idle and ready for a new BEGIN. In Done it is too
//    late: ERR_STATE.
//  - A second BEGIN while receiving, DATA or END while not receiving, an
//    unknown opcode or a malformed write: ERR_STATE. A well-formed second
//    BEGIN also aborts the transfer in progress; a malformed write (a BEGIN
//    of the wrong length included) never does.
//  - No accepted write for timeoutMs while receiving: tick() aborts with
//    ERR_TIMEOUT (value = bytes received). The clock starts at the first
//    tick() after BEGIN, not at BEGIN's nowMs, because sink.begin() erases
//    the slot first and that can take seconds. onDisconnect() aborts
//    silently.
//  - Every failure calls sink.abort() exactly once and returns to Idle, so
//    the running firmware stays the boot image.
//
// BUSY is the platform's: when its write queue is full it drops the DATA
// write and notifies busyReply() (or its own count of queued bytes).
//
// Not thread safe: drive every call from one task (the OTA writer task),
// since sink.begin() erases flash and must not run in the BLE host callback.
#pragma once

#include "PadTypes.h"
#include "Sha256.h"

namespace pad {

class OtaSink {
 public:
  virtual ~OtaSink() = default;
  // Prepare to receive size bytes (esp_ota_begin on the next app slot).
  virtual bool begin(uint32_t size) = 0;
  virtual bool write(const uint8_t* data, size_t len) = 0;
  // Validate the image and make it the boot partition. Called only after
  // the size and SHA-256 match.
  virtual bool finish() = 0;
  // Drop the partial image; the running firmware stays the boot image.
  // Must be safe to call after a begin() or finish() that returned false.
  virtual void abort() = 0;
};

enum class OtaStatus : uint8_t {
  Ready = 0x00,
  Progress = 0x01,
  Ok = 0x02,
  ErrNotBonded = 0x10,
  ErrSize = 0x11,
  ErrBadOffset = 0x12,
  ErrOverflow = 0x13,
  ErrHash = 0x14,
  ErrFlash = 0x15,
  ErrTimeout = 0x16,
  ErrState = 0x17,
  Busy = 0x18,
};

enum class OtaOpcode : uint8_t { Begin = 0x01, End = 0x02, Abort = 0x03 };

constexpr size_t kOtaBeginSize = 1 + 4 + Sha256::kDigestSize;  // 37
constexpr size_t kOtaDataHeader = 4;
constexpr size_t kOtaStatusSize = 5;

// What to notify, if anything.
struct OtaReply {
  bool send = false;
  OtaStatus code = OtaStatus::Ready;
  uint32_t value = 0;
};

// [code u8][value u32 LE] into out; returns kOtaStatusSize.
size_t encodeOtaStatus(const OtaReply& r, uint8_t out[kOtaStatusSize]);

struct OtaConfig {
  uint32_t slotSize = 0;  // size of the OTA app slot the sink writes into
  uint32_t timeoutMs = 15000;
  uint32_t progressEvery = 4096;
};

enum class OtaState : uint8_t { Idle, Receiving, Done };

class OtaSession {
 public:
  OtaSession(OtaSink& sink, const OtaConfig& cfg);

  // A write to the control characteristic. encrypted/bonded describe the
  // link it arrived on.
  OtaReply onControl(uint32_t nowMs, const uint8_t* data, size_t len, bool encrypted, bool bonded);
  // A write to the data characteristic.
  OtaReply onData(uint32_t nowMs, const uint8_t* data, size_t len);
  // Call regularly (e.g. every 100 ms) for the inactivity timeout.
  OtaReply tick(uint32_t nowMs);
  // The link dropped: abort any transfer, nothing to notify.
  void onDisconnect();

  // BUSY with the bytes received so far.
  OtaReply busyReply() const;

  OtaState state() const { return state_; }
  bool receiving() const { return state_ == OtaState::Receiving; }
  uint32_t received() const { return received_; }
  uint32_t expectedSize() const { return size_; }
  const OtaConfig& config() const { return cfg_; }

 private:
  OtaReply fail(OtaStatus code, uint32_t value);
  OtaReply begin(uint32_t nowMs, const uint8_t* data, size_t len, bool encrypted, bool bonded);
  OtaReply end();
  static OtaReply reply(OtaStatus code, uint32_t value);

  OtaSink& sink_;
  OtaConfig cfg_;
  OtaState state_ = OtaState::Idle;
  uint32_t size_ = 0;
  uint32_t received_ = 0;
  uint32_t lastActivityMs_ = 0;
  uint8_t expectedHash_[Sha256::kDigestSize] = {};
  Sha256 sha_;
  bool badOffsetReported_ = false;
  bool startPending_ = false;  // BEGIN done, timeout clock not started yet
};

}  // namespace pad
