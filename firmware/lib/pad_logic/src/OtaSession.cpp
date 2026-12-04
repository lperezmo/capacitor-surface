#include "OtaSession.h"

#include <string.h>

namespace pad {

namespace {

uint32_t readU32(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

}  // namespace

size_t encodeOtaStatus(const OtaReply& r, uint8_t out[kOtaStatusSize]) {
  out[0] = static_cast<uint8_t>(r.code);
  out[1] = static_cast<uint8_t>(r.value);
  out[2] = static_cast<uint8_t>(r.value >> 8);
  out[3] = static_cast<uint8_t>(r.value >> 16);
  out[4] = static_cast<uint8_t>(r.value >> 24);
  return kOtaStatusSize;
}

OtaSession::OtaSession(OtaSink& sink, const OtaConfig& cfg) : sink_(sink), cfg_(cfg) {
  if (cfg_.progressEvery == 0) cfg_.progressEvery = 4096;
}

OtaReply OtaSession::reply(OtaStatus code, uint32_t value) {
  OtaReply r;
  r.send = true;
  r.code = code;
  r.value = value;
  return r;
}

OtaReply OtaSession::busyReply() const { return reply(OtaStatus::Busy, received_); }

OtaReply OtaSession::fail(OtaStatus code, uint32_t value) {
  if (state_ == OtaState::Receiving) sink_.abort();
  state_ = OtaState::Idle;
  size_ = 0;
  received_ = 0;
  badOffsetReported_ = false;
  startPending_ = false;
  sha_.reset();
  return reply(code, value);
}

OtaReply OtaSession::onControl(uint32_t nowMs, const uint8_t* data, size_t len, bool encrypted, bool bonded) {
  if (data == nullptr || len == 0) return reply(OtaStatus::ErrState, received_);
  switch (static_cast<OtaOpcode>(data[0])) {
    case OtaOpcode::Begin:
      return begin(nowMs, data, len, encrypted, bonded);
    case OtaOpcode::End:
      if (len != 1 || state_ != OtaState::Receiving) return reply(OtaStatus::ErrState, received_);
      lastActivityMs_ = nowMs;
      startPending_ = false;
      return end();
    case OtaOpcode::Abort:
      if (state_ == OtaState::Done) return reply(OtaStatus::ErrState, size_);
      fail(OtaStatus::Ready, 0);
      return reply(OtaStatus::Ready, cfg_.slotSize);
  }
  return reply(OtaStatus::ErrState, received_);
}

OtaReply OtaSession::begin(uint32_t nowMs, const uint8_t* data, size_t len, bool encrypted, bool bonded) {
  if (state_ == OtaState::Done) return reply(OtaStatus::ErrState, size_);
  // A malformed write never touches a transfer in progress; only a
  // well-formed second BEGIN aborts it.
  if (len != kOtaBeginSize) return reply(OtaStatus::ErrState, received_);
  if (state_ == OtaState::Receiving) return fail(OtaStatus::ErrState, received_);
  if (!encrypted || !bonded) return reply(OtaStatus::ErrNotBonded, 0);
  const uint32_t size = readU32(data + 1);
  if (size == 0 || size > cfg_.slotSize) return reply(OtaStatus::ErrSize, cfg_.slotSize);
  if (!sink_.begin(size)) {
    // The sink may have half-opened the slot: let it clean up.
    sink_.abort();
    return reply(OtaStatus::ErrFlash, 0);
  }
  memcpy(expectedHash_, data + 5, Sha256::kDigestSize);
  sha_.reset();
  size_ = size;
  received_ = 0;
  badOffsetReported_ = false;
  lastActivityMs_ = nowMs;
  // nowMs was taken before sink_.begin() erased the slot, which can take
  // seconds: the timeout starts at the next tick() instead.
  startPending_ = true;
  state_ = OtaState::Receiving;
  return reply(OtaStatus::Ready, cfg_.slotSize);
}

OtaReply OtaSession::onData(uint32_t nowMs, const uint8_t* data, size_t len) {
  if (state_ != OtaState::Receiving) return reply(OtaStatus::ErrState, received_);
  if (data == nullptr || len < kOtaDataHeader) return reply(OtaStatus::ErrState, received_);
  const uint32_t offset = readU32(data);
  const uint8_t* payload = data + kOtaDataHeader;
  const uint32_t n = static_cast<uint32_t>(len - kOtaDataHeader);

  if (offset != received_) {
    if (badOffsetReported_) return OtaReply();
    badOffsetReported_ = true;
    return reply(OtaStatus::ErrBadOffset, received_);
  }
  if (n > size_ - received_) return fail(OtaStatus::ErrOverflow, received_);
  lastActivityMs_ = nowMs;
  startPending_ = false;
  badOffsetReported_ = false;
  if (n == 0) return OtaReply();
  if (!sink_.write(payload, n)) return fail(OtaStatus::ErrFlash, received_);
  sha_.update(payload, n);
  const uint32_t before = received_;
  received_ += n;
  if (received_ == size_ || received_ / cfg_.progressEvery != before / cfg_.progressEvery) {
    return reply(OtaStatus::Progress, received_);
  }
  return OtaReply();
}

OtaReply OtaSession::end() {
  if (received_ != size_) return reply(OtaStatus::ErrBadOffset, received_);
  uint8_t digest[Sha256::kDigestSize];
  sha_.finish(digest);
  if (memcmp(digest, expectedHash_, sizeof digest) != 0) return fail(OtaStatus::ErrHash, received_);
  if (!sink_.finish()) return fail(OtaStatus::ErrFlash, received_);
  state_ = OtaState::Done;
  return reply(OtaStatus::Ok, size_);
}

OtaReply OtaSession::tick(uint32_t nowMs) {
  if (state_ != OtaState::Receiving) return OtaReply();
  if (startPending_) {
    // First tick after BEGIN finished (and READY went out): start the clock.
    startPending_ = false;
    lastActivityMs_ = nowMs;
    return OtaReply();
  }
  if (nowMs - lastActivityMs_ < cfg_.timeoutMs) return OtaReply();
  return fail(OtaStatus::ErrTimeout, received_);
}

void OtaSession::onDisconnect() {
  if (state_ == OtaState::Receiving) fail(OtaStatus::ErrState, 0);
}

}  // namespace pad
