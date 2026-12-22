// Capacitor Surface: reads the 5x5 foil grid every 20 ms, turns strokes into
// media keys and stroke packets, and hands them to the Bluetooth side.
//
// Thin on purpose: every decision (touch, gesture, packet format, OTA rules,
// pairing window) is in lib/pad_logic and tested on the PC. The touch loop
// never waits on Bluetooth: packets go on a queue (ble.cpp) and serial
// output is dropped rather than waited for (log.cpp).
//
// Serial at 115200: 'd' toggles the delta stream for tuning, 'c'
// re-baselines, 's' prints status, 'x' forgets every paired phone, 'h' help.
#include <Arduino.h>
#include <stdarg.h>
#include <stdio.h>

#include "PadLogic.h"
#include "ble.h"
#include "config.h"
#include "log.h"
#include "ota.h"

// A Bluetooth update boots "pending verify". Arduino would confirm it before
// setup() runs; deferring lets setup() confirm it only once Bluetooth is up,
// so an image that crashes during start-up is rolled back on the next reset.
extern "C" bool verifyRollbackLater() { return true; }

namespace {

// Channel order of pad_logic: rows 0..4, then columns 0..4.
const uint8_t kPins[pad::kChannels] = {
    PIN_ROW0, PIN_ROW1, PIN_ROW2, PIN_ROW3, PIN_ROW4, PIN_COL0, PIN_COL1, PIN_COL2, PIN_COL3, PIN_COL4,
};

pad::TouchConfig makeTouchConfig() {
  pad::TouchConfig c;
  c.onThreshold = TOUCH_ON_THRESHOLD;
  c.offThreshold = TOUCH_OFF_THRESHOLD;
  c.centroidFraction = TOUCH_CENTROID_FRACTION;
  c.baselineAlpha = TOUCH_BASELINE_ALPHA;
  c.downSamples = TOUCH_DOWN_SAMPLES;
  c.upSamples = TOUCH_UP_SAMPLES;
  c.stuckMs = STUCK_MS;
  c.snapSamples = TOUCH_SNAP_SAMPLES;
  c.maxActivePerAxis = TOUCH_MAX_ACTIVE_PER_AXIS;
  c.orientation.flipX = FLIP_X != 0;
  c.orientation.flipY = FLIP_Y != 0;
  c.orientation.swapXY = SWAP_XY != 0;
  return c;
}

pad::GestureConfig makeGestureConfig() {
  pad::GestureConfig c;
  c.minStrokeMs = GESTURE_MIN_STROKE_MS;
  c.tapMaxMs = TAP_MAX_MS;
  c.tapMaxMove = TAP_MAX_MOVE;
  c.swipeMinDisplacement = SWIPE_MIN_DISPLACEMENT;
  c.swipeMinRatio = SWIPE_MIN_RATIO;
  c.swipeMaxMs = SWIPE_MAX_MS;
  c.swipeMaxPathRatio = SWIPE_MAX_PATH_RATIO;
  c.holdMaxMove = HOLD_MAX_MOVE;
  c.scribbleMinPath = SCRIBBLE_MIN_PATH;
  c.keyCooldownMs = KEY_COOLDOWN_MS;
  c.writingHoldMs = WRITING_HOLD_MS;
  return c;
}

pad::TouchGrid gGrid(makeTouchConfig());
pad::GestureClassifier gClassifier(makeGestureConfig());
pad::StrokeEncoder gEncoder;

bool gStreamDeltas = false;
uint32_t gFrames = 0;
uint32_t gDroppedPackets = 0;
uint32_t gLastStuckCount = 0;

// touchRead() returns the driver's filtered value of the latest hardware
// scans, and a scan measures the ten pads one after another. It has to
// finish well inside one sample period (two scans per sample here), or two
// loop reads can see the same scan and the 2-sample debounce would pass on
// a single glitch.
static_assert(pad::kChannels * TOUCH_MEASURE_MS * 2.0f <= SAMPLE_PERIOD_MS,
              "TOUCH_MEASURE_MS x 10 strips must be at most half of SAMPLE_PERIOD_MS");

void readFrame(pad::RawFrame& f) {
  for (size_t i = 0; i < pad::kChannels; i++) f.ch[i] = touchRead(kPins[i]);
}

// Appends printf output to line at *n, never past its end.
void append(char* line, size_t size, int* n, const char* fmt, ...) __attribute__((format(printf, 4, 5)));
void append(char* line, size_t size, int* n, const char* fmt, ...) {
  if (*n < 0 || static_cast<size_t>(*n) >= size) return;
  va_list ap;
  va_start(ap, fmt);
  const int k = vsnprintf(line + *n, size - static_cast<size_t>(*n), fmt, ap);
  va_end(ap);
  if (k > 0) *n += k;
}

void printBaselines(const char* why) {
  char line[160];
  int n = 0;
  append(line, sizeof(line), &n, "%s baselines rows", why);
  for (size_t i = 0; i < pad::kChannels; i++) {
    if (i == pad::kRows) append(line, sizeof(line), &n, " | cols");
    append(line, sizeof(line), &n, " %u", static_cast<unsigned>(gGrid.baseline(i) + 0.5f));
  }
  logLine("%s\n", line);
}

// Deltas in percent below baseline, rows | cols, plus the touch position.
void printDeltas(const pad::TouchFrame& f) {
  char line[160];
  int n = 0;
  append(line, sizeof(line), &n, "d");
  for (size_t i = 0; i < pad::kChannels; i++) {
    if (i == pad::kRows) append(line, sizeof(line), &n, " |");
    append(line, sizeof(line), &n, " %2d", static_cast<int>(gGrid.delta(i) * 100.0f + 0.5f));
  }
  if (f.touching) {
    append(line, sizeof(line), &n, "  touch x=%.2f y=%.2f", static_cast<double>(f.point.x),
           static_cast<double>(f.point.y));
  } else {
    append(line, sizeof(line), &n, "  -");
  }
  logLine("%s\n", line);
}

void sendPacket(const pad::StrokePacket& p) {
  if (!ble::sendStroke(p)) gDroppedPackets++;
}

void endStroke(pad::Gesture g) {
  pad::StrokePacket out[2];
  const size_t n = gEncoder.end(g, out);
  for (size_t i = 0; i < n; i++) sendPacket(out[i]);
}

void handleTouch(const pad::TouchFrame& f) {
  pad::StrokePacket packet;
  switch (f.event) {
    case pad::TouchEvent::None:
      break;
    case pad::TouchEvent::Down:
      gClassifier.begin(f.point);
      sendPacket(gEncoder.begin(f.point.tMs));
      if (gEncoder.add(f.point, packet)) sendPacket(packet);
      break;
    case pad::TouchEvent::Move:
      gClassifier.add(f.point);
      if (gEncoder.add(f.point, packet)) sendPacket(packet);
      break;
    case pad::TouchEvent::Up: {
      // Up carries the last position (already added) and the lift time.
      const pad::GestureResult r = gClassifier.end(f.point.tMs);
      // The key first: it is what the driver is waiting for.
      if (r.sendKey && !ble::sendKey(pad::consumerUsage(r.gesture))) gDroppedPackets++;
      endStroke(r.gesture);
      const pad::StrokeStats& s = gClassifier.stats();
      const char* note = "";
      if (r.sendKey) {
        note = " -> key";
      } else if (r.writing) {
        note = " (writing, no key)";
      } else if (pad::isKeyGesture(r.gesture)) {
        note = " (cooldown, no key)";
      }
      logLine("gesture %s%s (%lu ms, path %.2f, moved %.2f)\n", pad::gestureName(r.gesture), note,
              static_cast<unsigned long>(s.durationMs), static_cast<double>(s.path),
              static_cast<double>(s.maxExcursion));
      break;
    }
    case pad::TouchEvent::Cancel:
      gClassifier.cancel();
      endStroke(pad::Gesture::None);
      if (f.cancelReason == pad::CancelReason::WideContact) {
        logLine("stroke cancelled: too many strips at once (palm, leg or the pad shifting)\n");
      } else {
        logLine("stroke cancelled: touch held past %lu ms, re-baselined\n", static_cast<unsigned long>(STUCK_MS));
      }
      break;
  }
}

void printHelp() {
  logLine("commands: d = toggle delta stream, c = re-baseline, s = status, x = forget paired phones, h = help\n");
}

void handleSerial() {
  while (Serial.available() > 0) {
    switch (Serial.read()) {
      case 'd':
        gStreamDeltas = !gStreamDeltas;
        logLine("delta stream %s\n", gStreamDeltas ? "on (percent below baseline: rows | cols)" : "off");
        break;
      case 'c':
        // Ends any stroke without a gesture.
        gGrid.rebaseline();
        gClassifier.cancel();
        if (gEncoder.active()) endStroke(pad::Gesture::None);
        printBaselines("re-baselined:");
        break;
      case 's':
        ble::printStatus();
        logLine("touch: %s, stuck re-baselines %lu, dropped packets %lu\n", gGrid.touching() ? "touching" : "idle",
                static_cast<unsigned long>(gGrid.stuckCount()), static_cast<unsigned long>(gDroppedPackets));
        printBaselines("current");
        break;
      case 'x':
        ble::forgetBonds();
        break;
      case 'h':
      case '?':
        printHelp();
        break;
      default:
        break;  // newlines from the monitor and anything else
    }
  }
}

void calibrate() {
  constexpr size_t kFrames = CALIBRATION_FRAMES < pad::TouchGrid::kMaxCalibrationFrames
                                 ? CALIBRATION_FRAMES
                                 : pad::TouchGrid::kMaxCalibrationFrames;
  static pad::RawFrame frames[kFrames];
  for (size_t i = 0; i < kFrames; i++) {
    readFrame(frames[i]);
    delay(SAMPLE_PERIOD_MS);
  }
  gGrid.calibrate(frames, kFrames);
}

}  // namespace

void setup() {
  logBegin(SERIAL_BAUD);
  delay(50);
  logLine("\nCapacitor Surface starting\n");

  const bool bluetoothUp = ble::begin();

  // Before the first touchRead(): the core's default (5 ms per pad, about
  // 50 ms per scan) is slower than the sample period (see config.h). The
  // voltage limits are the core's defaults.
  touchSetConfig(TOUCH_MEASURE_MS, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_1V7);

  logLine("calibrating, keep hands off the pad\n");
  calibrate();
  printBaselines("boot");
  gLastStuckCount = gGrid.stuckCount();

  if (bluetoothUp) {
    // Bluetooth is up and the touch grid reads: keep this image.
    ota::markRunningAppValid();
  } else {
    // This image could not be replaced over the air. Left unconfirmed, a
    // fresh update is rolled back on the next reset; an image confirmed on an
    // earlier boot stays.
    logLine("ota: Bluetooth or its update service did not start; a new update rolls back on the next reset\n");
  }
  printHelp();
}

void loop() {
  static TickType_t wake = xTaskGetTickCount();
  vTaskDelayUntil(&wake, pdMS_TO_TICKS(SAMPLE_PERIOD_MS));

  handleSerial();

  pad::RawFrame raw;
  readFrame(raw);
  const pad::TouchFrame f = gGrid.update(millis(), raw);
  handleTouch(f);

  // The single-axis stuck guard re-baselines without an event.
  if (gGrid.stuckCount() != gLastStuckCount) {
    if (f.event != pad::TouchEvent::Cancel) {
      logLine("one-axis touch held past %lu ms (leg or hand resting), re-baselined\n",
              static_cast<unsigned long>(STUCK_MS));
    }
    gLastStuckCount = gGrid.stuckCount();
  }

  gFrames++;
  if (gStreamDeltas && gFrames % DELTA_PRINT_EVERY == 0) printDeltas(f);
}
