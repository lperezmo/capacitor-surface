#include "log.h"

#include <Arduino.h>
#include <stdarg.h>
#include <stdio.h>

namespace {
// Big enough that the 10 lines/s delta stream and the occasional event line
// never fill it at 115200 baud.
constexpr size_t kTxBuffer = 4096;
// Slack kept free: availableForWrite() can over-report by up to the
// hardware FIFO when the ring is exactly full.
constexpr size_t kSlack = 160;
}  // namespace

void logBegin(unsigned long baud) {
  Serial.setTxBufferSize(kTxBuffer);
  Serial.begin(baud);
}

void logLine(const char* fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n <= 0) return;
  size_t len = static_cast<size_t>(n) < sizeof(buf) ? static_cast<size_t>(n) : sizeof(buf) - 1;
  if (static_cast<size_t>(Serial.availableForWrite()) < len + kSlack) return;
  Serial.write(reinterpret_cast<const uint8_t*>(buf), len);
}
