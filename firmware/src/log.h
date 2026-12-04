// Serial logging that never blocks. A line that does not fit in the UART
// transmit buffer is dropped, so a busy serial monitor (or none at all) can
// never stall the touch loop or a Bluetooth callback.
#pragma once

#include <stddef.h>

// Call once from setup(), before anything logs.
void logBegin(unsigned long baud);

// printf-style; adds nothing (put the newline in fmt). Lines longer than
// 255 characters are cut.
void logLine(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
