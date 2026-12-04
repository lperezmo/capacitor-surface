// Classifies one stroke (touch-down to release) into a gesture.
//
// Feed it begin() on TouchEvent::Down, add() on every Move and end() on Up
// (or cancel() on Cancel). It keeps running stats only, not the points.
// end() returns exactly one result per stroke, at release: never while the
// finger is held, and a second end() without a new begin() returns None.
//
// Classes, in the order they are tested (all thresholds in GestureConfig;
// distances are in normalised pad units, 1.0 = the full width or height):
//   None (too short)  duration < minStrokeMs
//   Tap               duration < tapMaxMs and maxExcursion < tapMaxMove
//   Swipe*            dominant displacement > swipeMinDisplacement,
//                     dominant/minor > swipeMinRatio,
//                     duration < swipeMaxMs,
//                     path/displacement < swipeMaxPathRatio
//   None (hold)       maxExcursion < holdMaxMove (long and stationary)
//   Scribble          path >= scribbleMinPath (handwriting and the rest)
//   None              anything else (short and noisy)
// y grows toward the driver, so a stroke toward the knee is SwipeUp.
//
// Tap and hold use maxExcursion, the farthest any point got from the first
// one, not the path length: position jitter adds to the path on every 50 Hz
// sample, so a jittery tap or a long still hold would otherwise read as a
// scribble. The path is still what measures a swipe's straightness and a
// scribble.
//
// Key cooldown: Tap and the swipes send a media key. A key gesture that
// ends less than keyCooldownMs after the previous key gesture ended is
// still reported (the phone may want it for handwriting) but with
// sendKey = false. Suppressed gestures restart the cooldown too, so a burst
// of noise taps sends at most one key.
//
// Writing window: after a Scribble the user is writing, and a dot, an l, a
// 1 or the bar of a t would otherwise classify as a tap or a swipe. A key
// gesture whose stroke starts less than writingHoldMs after the previous
// stroke ended, while writing, is reported with sendKey = false. Every
// stroke inside the window (keyed or not) keeps it open; a pause of
// writingHoldMs ends it. 0 turns the window off.
#pragma once

#include "PadTypes.h"

namespace pad {

struct GestureConfig {
  uint32_t minStrokeMs = 30;
  uint32_t tapMaxMs = 300;
  float tapMaxMove = 0.15f;  // largest distance from the first point
  float swipeMinDisplacement = 0.35f;
  float swipeMinRatio = 2.0f;
  uint32_t swipeMaxMs = 900;
  float swipeMaxPathRatio = 1.6f;
  float holdMaxMove = 0.15f;  // largest distance from the first point
  float scribbleMinPath = 0.20f;
  uint32_t keyCooldownMs = 250;
  uint32_t writingHoldMs = 1500;
};

// What the classifier measured for one stroke.
struct StrokeStats {
  StrokePoint first;
  StrokePoint last;
  uint32_t durationMs = 0;
  float path = 0;  // sum of the distances between consecutive points
  float dx = 0;    // last.x - first.x
  float dy = 0;    // last.y - first.y
  float maxExcursion = 0;  // largest distance of any point from first
  uint32_t points = 0;
};

struct GestureResult {
  Gesture gesture = Gesture::None;
  bool sendKey = false;  // true: send consumerUsage(gesture) now
  bool writing = false;  // a key gesture held back by the writing window
};

// Pure classification of finished stroke stats (no cooldown).
Gesture classify(const StrokeStats& s, const GestureConfig& cfg);

// Tap and the four swipes are the gestures that map to media keys.
bool isKeyGesture(Gesture g);

// HID consumer-control usage for a gesture, 0 when it sends no key:
// Tap 0xCD play/pause, SwipeRight 0xB5 next, SwipeLeft 0xB6 previous,
// SwipeUp 0xE9 volume up, SwipeDown 0xEA volume down.
uint16_t consumerUsage(Gesture g);

// Short lowercase name for logs: "none", "tap", "right", "left", "up",
// "down", "scribble".
const char* gestureName(Gesture g);

class GestureClassifier {
 public:
  explicit GestureClassifier(const GestureConfig& cfg = GestureConfig());

  // Starts a stroke at its first point. Restarts if one was in progress.
  void begin(const StrokePoint& p);
  // Adds a point to the stroke in progress; ignored when there is none.
  void add(const StrokePoint& p);
  // Ends the stroke at liftMs (TouchFrame::point.tMs of the Up event) and
  // classifies it. Returns None without a stroke in progress.
  GestureResult end(uint32_t liftMs);
  // Drops the stroke in progress with no result (TouchEvent::Cancel).
  void cancel();

  bool active() const { return active_; }
  const StrokeStats& stats() const { return stats_; }
  const GestureConfig& config() const { return cfg_; }

 private:
  GestureConfig cfg_;
  bool active_ = false;
  StrokeStats stats_;
  bool haveKey_ = false;
  uint32_t lastKeyMs_ = 0;
  bool writing_ = false;  // a Scribble started the writing window
  uint32_t lastStrokeEndMs_ = 0;
};

}  // namespace pad
