// Types shared by the pad logic: grid size, stroke points and gestures.
//
// Everything in pad_logic is plain C++17 with no Arduino, ESP-IDF, FreeRTOS
// or NimBLE code, so it builds and runs on the PC (`pio test -e native`) as
// well as on the ESP32.
//
// Coordinates are normalised to 0..1 after the mounting flips: x = 0 is the
// left edge and x = 1 the right edge as the driver looks down at the pad;
// y = 0 is the far edge (toward the knee, "up") and y = 1 the near edge.
// Times are millis() values; intervals are computed as `now - start`, which
// stays correct across the 49-day wrap.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pad {

constexpr size_t kRows = 5;
constexpr size_t kCols = 5;
// Channel order everywhere: rows 0..4 first, then cols 0..4.
constexpr size_t kChannels = kRows + kCols;
constexpr size_t rowChannel(size_t row) { return row; }
constexpr size_t colChannel(size_t col) { return kRows + col; }

// One position sample of a stroke.
struct StrokePoint {
  uint32_t tMs = 0;
  float x = 0;  // 0 left .. 1 right
  float y = 0;  // 0 up (knee) .. 1 down (hip)
};

// Gesture codes. The numeric values are the wire codes in the stroke END
// packet (docs/ble-protocol.md), so do not renumber them.
enum class Gesture : uint8_t {
  None = 0,
  Tap = 1,
  SwipeRight = 2,
  SwipeLeft = 3,
  SwipeUp = 4,
  SwipeDown = 5,
  Scribble = 6,
};

}  // namespace pad
