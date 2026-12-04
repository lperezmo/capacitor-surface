// Pins, thresholds and timings. Every knob can be overridden from
// platformio.ini build_flags (for example -DTOUCH_ON_THRESHOLD=0.12f) without
// editing this file. The logic that uses them lives in lib/pad_logic and is
// tested on the PC; these are only the values handed to it.
//
// Board: a classic ESP32 38-pin DevKitC (esp32dev). Classic ESP32 touch:
// touchRead() DROPS when a finger is near a strip.
#pragma once

// ---------------------------------------------------------------- pins ----
// Row strips, index 0..4. Row 0 is the far edge, toward the knee ("up").
// GPIO 4 (T0), 13 (T4), 14 (T6), 27 (T7), 32 (T9).
#ifndef PIN_ROW0
#define PIN_ROW0 4
#endif
#ifndef PIN_ROW1
#define PIN_ROW1 13
#endif
#ifndef PIN_ROW2
#define PIN_ROW2 14
#endif
#ifndef PIN_ROW3
#define PIN_ROW3 27
#endif
#ifndef PIN_ROW4
#define PIN_ROW4 32
#endif

// Column strips, index 0..4. Column 0 is the left edge as the driver looks
// down at the right thigh. GPIO 33 (T8), 15 (T3), 2 (T2), 0 (T1), 12 (T5).
//
// GPIO 0, 2, 12 and 15 are boot strapping pins. Bare foil does not pull them
// either way, but if the board will not boot or flash, unplug the grid and
// try again. GPIO 2 drives the onboard LED on some DevKitC clones, which can
// offset that channel (calibration absorbs a steady offset). GPIO 12 high at
// power-up would select 1.8 V flash; the foil does not pull it high.
#ifndef PIN_COL0
#define PIN_COL0 33
#endif
#ifndef PIN_COL1
#define PIN_COL1 15
#endif
#ifndef PIN_COL2
#define PIN_COL2 2
#endif
#ifndef PIN_COL3
#define PIN_COL3 0
#endif
#ifndef PIN_COL4
#define PIN_COL4 12
#endif

// ------------------------------------------------------------ mounting ----
// For a pad mounted another way round. SWAP_XY is applied first, then the
// flips. 1 = on, 0 = off.
#ifndef FLIP_X
#define FLIP_X 0  // mirror left/right
#endif
#ifndef FLIP_Y
#define FLIP_Y 0  // mirror up/down
#endif
#ifndef SWAP_XY
#define SWAP_XY 0  // rows become x, columns become y
#endif

// ------------------------------------------------------------ sampling ----
// Time between two readings of all ten strips.
#ifndef SAMPLE_PERIOD_MS
#define SAMPLE_PERIOD_MS 20
#endif
// Hardware touch measurement time per strip, in ms (classic ESP32, passed
// to touchSetConfig() before the first touchRead()). The pad scans the ten
// strips one after another, so one full scan takes about 10 x this.
// touchRead() returns the driver's filtered value of the latest scans, and
// a scan must finish well inside SAMPLE_PERIOD_MS: otherwise consecutive
// loop reads see the same scan and the 2-sample debounce passes on a
// single glitch. The Arduino core's default is 5 ms per strip (about 50 ms
// per scan, longer than the 20 ms loop). 1 ms gives a 10 ms scan, two
// fresh scans per sample, and about twice the counts of the old 0x1000
// measure cycles. Longer gives larger, steadier counts but a slower scan;
// main.cpp checks it against SAMPLE_PERIOD_MS at compile time.
#ifndef TOUCH_MEASURE_MS
#define TOUCH_MEASURE_MS 1.0f
#endif
// Frames averaged (median) into the baselines at power-up. Keep hands off
// the pad for SAMPLE_PERIOD_MS * CALIBRATION_FRAMES after plugging in.
#ifndef CALIBRATION_FRAMES
#define CALIBRATION_FRAMES 32
#endif

// --------------------------------------------------------------- touch ----
// Relative drop (0.10 = 10 percent below baseline) on the strongest row AND
// the strongest column that starts a touch.
#ifndef TOUCH_ON_THRESHOLD
#define TOUCH_ON_THRESHOLD 0.10f
#endif
// Relative drop below which a touch ends (hysteresis, keep below ON).
#ifndef TOUCH_OFF_THRESHOLD
#define TOUCH_OFF_THRESHOLD 0.06f
#endif
// Strips at or above this fraction of the strongest strip on an axis count
// toward the position.
#ifndef TOUCH_CENTROID_FRACTION
#define TOUCH_CENTROID_FRACTION 0.40f
#endif
// How fast the baselines follow slow drift (temperature, humidity) while
// the pad is untouched. Per sample; 0.002 at 50 Hz is a time constant of
// about 10 s.
#ifndef TOUCH_BASELINE_ALPHA
#define TOUCH_BASELINE_ALPHA 0.002f
#endif
// Consecutive samples needed to confirm a touch and a release.
#ifndef TOUCH_DOWN_SAMPLES
#define TOUCH_DOWN_SAMPLES 2
#endif
#ifndef TOUCH_UP_SAMPLES
#define TOUCH_UP_SAMPLES 2
#endif
// Samples in a row that a channel must read clearly (more than the off
// threshold) ABOVE its baseline before the baseline snaps up to the lowest
// of them. Fixes a baseline learned with a hand on the pad, without letting
// one noise spike move it. 10 samples = 200 ms.
#ifndef TOUCH_SNAP_SAMPLES
#define TOUCH_SNAP_SAMPLES 10
#endif
// A fingertip lights one to three strips per axis. More strips than this at
// or above the on threshold on either axis is a palm, a forearm, the thigh
// tensing or the pad settling back onto the leg: it never starts a stroke,
// and it cancels one in progress (no gesture).
#ifndef TOUCH_MAX_ACTIVE_PER_AXIS
#define TOUCH_MAX_ACTIVE_PER_AXIS 3
#endif
// A touch longer than this is not a finger (wet bag, a hand resting): the
// pad re-baselines and the stroke ends with no gesture.
#ifndef STUCK_MS
#define STUCK_MS 8000
#endif

// ------------------------------------------------------------ gestures ----
// Shorter strokes are noise.
#ifndef GESTURE_MIN_STROKE_MS
#define GESTURE_MIN_STROKE_MS 30
#endif
// Tap: shorter than this and never farther than TAP_MAX_MOVE from where it
// started (1.0 = pad size). Distance from the start, not path length, so
// position jitter does not turn a tap into a scribble.
#ifndef TAP_MAX_MS
#define TAP_MAX_MS 300
#endif
#ifndef TAP_MAX_MOVE
#define TAP_MAX_MOVE 0.15f
#endif
// Swipe: the main direction moves more than SWIPE_MIN_DISPLACEMENT, at
// least SWIPE_MIN_RATIO times the cross direction, within SWIPE_MAX_MS, on
// a path no longer than SWIPE_MAX_PATH_RATIO times the straight line.
#ifndef SWIPE_MIN_DISPLACEMENT
#define SWIPE_MIN_DISPLACEMENT 0.35f
#endif
#ifndef SWIPE_MIN_RATIO
#define SWIPE_MIN_RATIO 2.0f
#endif
#ifndef SWIPE_MAX_MS
#define SWIPE_MAX_MS 900
#endif
#ifndef SWIPE_MAX_PATH_RATIO
#define SWIPE_MAX_PATH_RATIO 1.6f
#endif
// A long stroke that never got farther than this from where it started is
// a resting finger: no gesture.
#ifndef HOLD_MAX_MOVE
#define HOLD_MAX_MOVE 0.15f
#endif
// A longer or more complex stroke with at least this much path is a
// scribble (handwriting for the phone, no media key).
#ifndef SCRIBBLE_MIN_PATH
#define SCRIBBLE_MIN_PATH 0.20f
#endif
// Least time between two media keys. A key gesture inside it is still
// streamed to the phone but sends no key.
#ifndef KEY_COOLDOWN_MS
#define KEY_COOLDOWN_MS 250
#endif
// Writing window: after a scribble, a stroke that starts less than this
// after the previous stroke ended sends no media key, so a dot, an l or the
// bar of a t in the middle of a word stays handwriting. Every stroke keeps
// the window open; a pause this long closes it. 0 turns it off.
#ifndef WRITING_HOLD_MS
#define WRITING_HOLD_MS 1500
#endif

// ----------------------------------------------------------- Bluetooth ----
// Name the phone shows when pairing.
#ifndef BLE_DEVICE_NAME
#define BLE_DEVICE_NAME "Capacitor Surface"
#endif
// New phones can pair only during this long after power-up (car USB power
// cycles the pad on every drive), or at any time while no phone is paired.
// Already paired phones reconnect at any time.
#ifndef PAIRING_WINDOW_MS
#define PAIRING_WINDOW_MS 120000UL
#endif
// Clients connected at once: the phone, plus a laptop for an update.
#ifndef BLE_MAX_CLIENTS
#define BLE_MAX_CLIENTS 2
#endif
// How long a media key is held down between press and release reports.
#ifndef KEY_PRESS_MS
#define KEY_PRESS_MS 20
#endif
// Transmit power in dBm (ESP32: -12 to +9). The phone sits about a metre
// away, so a low setting is plenty and keeps the pad quiet.
#ifndef BLE_TX_POWER_DBM
#define BLE_TX_POWER_DBM 3
#endif

// ----------------------------------------------------- Bluetooth update ----
// A transfer with no accepted write for this long is aborted.
#ifndef OTA_TIMEOUT_MS
#define OTA_TIMEOUT_MS 15000
#endif
// PROGRESS notify every this many bytes.
#ifndef OTA_PROGRESS_EVERY
#define OTA_PROGRESS_EVERY 4096
#endif
// Bytes of queued OTA writes between the Bluetooth callback and the flash
// writer task. The phone keeps at most 8 KB in flight, so 16 KB leaves room
// for per-write overhead. A write that does not fit is answered with BUSY.
#ifndef OTA_QUEUE_BYTES
#define OTA_QUEUE_BYTES 16384
#endif
// Delay between the OK notify and the restart into the new firmware.
#ifndef OTA_REBOOT_DELAY_MS
#define OTA_REBOOT_DELAY_MS 1000
#endif

// --------------------------------------------------------------- serial ----
#ifndef SERIAL_BAUD
#define SERIAL_BAUD 115200
#endif
// With delta streaming on ('d'), print every Nth frame (5 = 10 lines/s).
#ifndef DELTA_PRINT_EVERY
#define DELTA_PRINT_EVERY 5
#endif
