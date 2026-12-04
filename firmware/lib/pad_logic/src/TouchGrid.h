// Turns raw touch readings from the 5 row and 5 column foil strips into
// touch-down, move and release events with a normalised position.
//
// Signal model (classic ESP32: touchRead() DROPS when a finger is near):
//   delta = max(0, baseline - raw) / baseline
// per channel, so long and short strips behave alike. A touch needs both the
// strongest row AND the strongest column above onThreshold for downSamples
// samples in a row; it ends when either axis stays below offThreshold for
// upSamples samples (hysteresis plus debounce). A row with no column (or a
// column with no row) is a leg or hand resting across the strips, never a
// touch.
//
// Position is a weighted centroid per axis over the channels at or above
// centroidFraction of that axis's strongest channel: x from the columns, y
// from the rows, 0..1, then the Orientation (swap first, then the flips).
//
// Baselines come from calibrate() at boot (median per channel) and then
// follow raw with a slow EMA, only while no touch is in progress. A quiet
// channel (delta below offThreshold) always follows. A channel in the dead
// band (delta between offThreshold and onThreshold) follows too, but only
// while nothing on the pad is at or above onThreshold: that is how a
// baseline that ended up too high comes back down. A finger or a resting leg
// (at or above onThreshold) is never learned as the new normal.
//
// Snap-up: a channel that reads more than offThreshold ABOVE its baseline
// for snapSamples samples in a row (and not mid-touch) moves its baseline up
// to the lowest reading of that run. It was learned with something on the
// pad (a hand at boot, the stuck guard), and touches would go unseen until
// the slow EMA caught up. One noisy sample does not move it.
//
// Wide contact: a fingertip lights one to three strips per axis; a palm, a
// forearm, the thigh muscle tensing or the pad settling back onto the leg
// lights most of them at once. A frame with more than maxActivePerAxis
// strips at or above onThreshold on either axis never starts a stroke, and
// downSamples such frames in a row during a stroke end it with Cancel (no
// gesture).
//
// Stuck guard: a touch that lasts stuckMs is not a finger (wet bag, folded
// foil, a hand left on the pad). The grid re-baselines from the current
// readings and ends the stroke with TouchEvent::Cancel, which means "no
// gesture". A single-axis activation that lasts stuckMs is re-baselined the
// same way (no event: there was no stroke).
#pragma once

#include "PadTypes.h"

namespace pad {

// One reading of all ten channels, rows 0..4 then cols 0..4 (see
// rowChannel()/colChannel()). Values are touchRead() counts.
struct RawFrame {
  uint32_t ch[kChannels] = {};
};

// For mountings other than the default (row 0 toward the knee, col 0 on the
// left as the driver looks down). swapXY is applied first, then the flips.
struct Orientation {
  bool flipX = false;   // mirror left/right
  bool flipY = false;   // mirror up/down
  bool swapXY = false;  // rows become x, columns become y
};

struct TouchConfig {
  float onThreshold = 0.10f;       // relative drop that starts a touch
  float offThreshold = 0.06f;      // relative drop below which it ends
  float centroidFraction = 0.40f;  // channels >= this x axis max count
  float baselineAlpha = 0.002f;    // EMA weight per sample while quiet
  uint8_t downSamples = 2;         // consecutive samples to confirm down
  uint8_t upSamples = 2;           // consecutive samples to confirm release
  uint32_t stuckMs = 8000;         // longest believable touch
  uint8_t snapSamples = 10;        // samples clearly above baseline to snap it up
  uint8_t maxActivePerAxis = 3;    // more strips than this on an axis: not a finger
  Orientation orientation;
};

enum class TouchEvent : uint8_t {
  None = 0,  // nothing new (idle, or debouncing)
  Down,      // stroke starts: point is the first position
  Move,      // stroke continues: point is the new position
  Up,        // stroke ends normally: point is the last position, tMs the lift
  Cancel,    // stroke ended without a gesture: classify nothing
};

// Why a stroke ended with Cancel.
enum class CancelReason : uint8_t {
  None = 0,
  Stuck,        // held for stuckMs: re-baselined
  WideContact,  // too many strips at once: a palm, a leg, the pad settling
};

struct TouchFrame {
  TouchEvent event = TouchEvent::None;
  bool touching = false;  // a stroke is in progress after this sample
  StrokePoint point;      // valid for Down, Move, Up and Cancel
  CancelReason cancelReason = CancelReason::None;  // set with Cancel
};

class TouchGrid {
 public:
  // Most frames calibrate() looks at; extra frames are ignored.
  static constexpr size_t kMaxCalibrationFrames = 64;

  explicit TouchGrid(const TouchConfig& cfg = TouchConfig());

  // Sets every baseline to the per-channel median of the frames. Take them
  // at boot with nobody touching the pad (e.g. 32 frames 20 ms apart). Ends
  // any stroke in progress without an event. n == 0 does nothing.
  void calibrate(const RawFrame* frames, size_t n);

  // Baselines = the last frame passed to update() (the serial 'c' command
  // and the stuck guard). Ends any stroke in progress without an event.
  void rebaseline();

  // Feed one frame (about every 20 ms). If calibrate() was never called the
  // first frame becomes the baseline.
  TouchFrame update(uint32_t nowMs, const RawFrame& raw);

  bool calibrated() const { return calibrated_; }
  bool touching() const { return touching_; }
  float delta(size_t ch) const { return ch < kChannels ? delta_[ch] : 0; }
  float baseline(size_t ch) const { return ch < kChannels ? base_[ch] : 0; }
  uint32_t raw(size_t ch) const { return ch < kChannels ? last_.ch[ch] : 0; }
  float rowMax() const { return rowMax_; }
  float colMax() const { return colMax_; }
  // Strips at or above onThreshold on each axis in the last frame.
  uint8_t rowActive() const { return rowActive_; }
  uint8_t colActive() const { return colActive_; }
  // How many times the stuck guard re-baselined (for logging).
  uint32_t stuckCount() const { return stuckCount_; }
  const TouchConfig& config() const { return cfg_; }

 private:
  void setBaseline(const RawFrame& raw);
  void computeDeltas(const RawFrame& raw);
  StrokePoint position(uint32_t tMs) const;
  void endStrokeSilently();
  void resetSnap();
  void trackBaseline(const RawFrame& raw);

  TouchConfig cfg_;
  bool calibrated_ = false;
  float base_[kChannels] = {};
  float delta_[kChannels] = {};
  RawFrame last_;
  float rowMax_ = 0, colMax_ = 0;
  uint8_t rowActive_ = 0, colActive_ = 0;
  uint8_t snapCount_[kChannels] = {};  // samples in a row clearly above baseline
  float snapMin_[kChannels] = {};      // lowest reading of that run

  bool touching_ = false;
  uint8_t onCount_ = 0;
  uint32_t onSinceMs_ = 0;
  uint8_t offCount_ = 0;
  uint32_t offSinceMs_ = 0;
  uint32_t touchStartMs_ = 0;
  uint8_t wideCount_ = 0;  // wide-contact samples in a row during a stroke
  StrokePoint lastPoint_;

  bool active_ = false;  // some channel above onThreshold while not touching
  uint32_t activeSinceMs_ = 0;
  uint32_t stuckCount_ = 0;
};

}  // namespace pad
