#include "StrokeEncoder.h"

namespace pad {

uint8_t StrokeEncoder::quantize(float v) {
  if (!(v > 0)) return 0;  // also catches NaN
  if (v >= 1) return 255;
  return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

StrokePacket StrokeEncoder::begin(uint32_t t0Ms) {
  id_ = started_ ? static_cast<uint8_t>(id_ + 1) : 0;
  started_ = true;
  active_ = true;
  prevMs_ = t0Ms;
  count_ = 0;
  StrokePacket p;
  p.data[0] = static_cast<uint8_t>(StrokePacketType::Start);
  p.data[1] = id_;
  p.data[2] = static_cast<uint8_t>(t0Ms);
  p.data[3] = static_cast<uint8_t>(t0Ms >> 8);
  p.data[4] = static_cast<uint8_t>(t0Ms >> 16);
  p.data[5] = static_cast<uint8_t>(t0Ms >> 24);
  p.len = 6;
  return p;
}

void StrokeEncoder::flush(StrokePacket& out) {
  out = StrokePacket();
  out.data[0] = static_cast<uint8_t>(StrokePacketType::Points);
  out.data[1] = id_;
  out.data[2] = count_;
  for (size_t i = 0; i < count_ * 3u; i++) out.data[3 + i] = points_[i];
  out.len = static_cast<uint8_t>(3 + count_ * 3);
  count_ = 0;
}

bool StrokeEncoder::add(const StrokePoint& p, StrokePacket& out) {
  if (!active_) return false;
  const uint32_t dt = p.tMs - prevMs_;
  // A point stamped before the previous one (should not happen) counts as 0.
  const uint8_t dt8 = dt > 0x7FFFFFFFu ? 0 : (dt > 255 ? 255 : static_cast<uint8_t>(dt));
  prevMs_ = p.tMs;
  uint8_t* slot = points_ + count_ * 3;
  slot[0] = quantize(p.x);
  slot[1] = quantize(p.y);
  slot[2] = dt8;
  count_++;
  if (count_ < kMaxPointsPerPacket) return false;
  flush(out);
  return true;
}

size_t StrokeEncoder::end(Gesture g, StrokePacket out[2]) {
  if (!active_) return 0;
  active_ = false;
  size_t n = 0;
  if (count_ > 0) flush(out[n++]);
  StrokePacket& e = out[n++];
  e = StrokePacket();
  e.data[0] = static_cast<uint8_t>(StrokePacketType::End);
  e.data[1] = id_;
  e.data[2] = static_cast<uint8_t>(g);
  e.len = 3;
  return n;
}

}  // namespace pad
