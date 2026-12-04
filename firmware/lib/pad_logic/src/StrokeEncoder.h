// Packs stroke points into BLE notify packets for the stroke characteristic
// (docs/ble-protocol.md). Every packet is at most 20 bytes so it fits the
// default ATT MTU of 23. Multi-byte fields are little endian.
//
//   START  [0x01][stroke_id u8][t0 u32 ms]                       6 bytes
//   POINTS [0x02][stroke_id u8][count u8][count x (x, y, dt)]    3 + 3n bytes
//          n = 1..5; x, y = round(0..1 * 255); dt = ms since the previous
//          point (the first point: since t0), clamped to 255
//   END    [0x03][stroke_id u8][gesture u8]                       3 bytes
//
// Use: begin() on TouchEvent::Down, then add() for the down point and every
// Move point, then end() with the gesture on Up (Gesture::None on Cancel).
// The stroke id counts up by one per stroke and wraps 255 -> 0.
#pragma once

#include "PadTypes.h"

namespace pad {

enum class StrokePacketType : uint8_t { Start = 0x01, Points = 0x02, End = 0x03 };

struct StrokePacket {
  static constexpr size_t kMaxSize = 20;
  uint8_t len = 0;
  uint8_t data[kMaxSize] = {};
};

class StrokeEncoder {
 public:
  static constexpr size_t kMaxPointsPerPacket = 5;

  // Starts a new stroke (ending any unfinished one silently) and returns its
  // START packet.
  StrokePacket begin(uint32_t t0Ms);

  // Buffers a point. Returns true when that filled a POINTS packet, which is
  // then written to out. False (out untouched) otherwise or with no stroke.
  bool add(const StrokePoint& p, StrokePacket& out);

  // Ends the stroke: writes the POINTS packet for any buffered points, then
  // the END packet, into out[0..]. Returns how many packets it wrote (1 or
  // 2), or 0 with no stroke in progress.
  size_t end(Gesture g, StrokePacket out[2]);

  bool active() const { return active_; }
  // Id of the current (or last) stroke.
  uint8_t strokeId() const { return id_; }

  // 0..1 to 0..255, clamped and rounded.
  static uint8_t quantize(float v);

 private:
  void flush(StrokePacket& out);

  bool active_ = false;
  bool started_ = false;  // an id was handed out already
  uint8_t id_ = 0;
  uint32_t prevMs_ = 0;
  uint8_t count_ = 0;
  uint8_t points_[kMaxPointsPerPacket * 3] = {};
};

}  // namespace pad
