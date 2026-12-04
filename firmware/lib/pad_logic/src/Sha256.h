// Small portable incremental SHA-256 (FIPS 180-4), used to check a firmware
// image received over Bluetooth before the boot partition changes.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pad {

class Sha256 {
 public:
  static constexpr size_t kDigestSize = 32;
  static constexpr size_t kBlockSize = 64;

  Sha256() { reset(); }

  void reset();
  void update(const uint8_t* data, size_t len);
  // Writes the digest and resets, ready for a new message.
  void finish(uint8_t out[kDigestSize]);

  // One-shot convenience.
  static void hash(const uint8_t* data, size_t len, uint8_t out[kDigestSize]);

 private:
  void block(const uint8_t* p);

  uint32_t h_[8];
  uint8_t buf_[kBlockSize];
  size_t bufLen_;
  uint64_t totalLen_;  // bytes
};

}  // namespace pad
