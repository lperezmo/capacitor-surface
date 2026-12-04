// Host tests for the pad logic: `pio test -e native` (no ESP32 needed).
#include <unity.h>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "PadLogic.h"

using namespace pad;

void setUp() {}
void tearDown() {}

namespace {

// ------------------------------------------------------------------ helpers

constexpr uint32_t kBase = 1000;  // untouched touchRead() count in the tests
constexpr uint32_t kStepMs = 20;  // sampling period of the firmware loop

// A frame from relative drops per channel (0 = untouched, 0.3 = 30 % drop).
RawFrame frameFrom(const float rows[kRows], const float cols[kCols], uint32_t base = kBase) {
  RawFrame f;
  for (size_t i = 0; i < kRows; i++) f.ch[rowChannel(i)] = static_cast<uint32_t>(std::lround(base * (1.0f - rows[i])));
  for (size_t i = 0; i < kCols; i++) f.ch[colChannel(i)] = static_cast<uint32_t>(std::lround(base * (1.0f - cols[i])));
  return f;
}

RawFrame idleFrame(uint32_t base = kBase) {
  RawFrame f;
  for (size_t i = 0; i < kChannels; i++) f.ch[i] = base;
  return f;
}

// A finger at a continuous pad position (0..1 per axis, unflipped): each
// strip within one pitch of the finger sees a share of the drop.
RawFrame fingerAt(float x, float y, float strength = 0.30f) {
  float rows[kRows], cols[kCols];
  for (size_t i = 0; i < kRows; i++) {
    rows[i] = strength * std::fmax(0.0f, 1.0f - std::fabs(y * (kRows - 1) - static_cast<float>(i)));
  }
  for (size_t i = 0; i < kCols; i++) {
    cols[i] = strength * std::fmax(0.0f, 1.0f - std::fabs(x * (kCols - 1) - static_cast<float>(i)));
  }
  return frameFrom(rows, cols);
}

// A finger right on one row strip and one column strip.
RawFrame fingerOn(size_t row, size_t col, float strength = 0.30f) {
  float rows[kRows] = {}, cols[kCols] = {};
  rows[row] = strength;
  cols[col] = strength;
  return frameFrom(rows, cols);
}

TouchGrid calibratedGrid(const TouchConfig& cfg = TouchConfig()) {
  TouchGrid g(cfg);
  RawFrame frames[8];
  for (auto& f : frames) f = idleFrame();
  g.calibrate(frames, 8);
  return g;
}

// Runs a grid sample by sample and records the events.
struct GridSim {
  TouchGrid grid;
  uint32_t now = 10000;
  std::vector<TouchFrame> events;  // only frames with an event

  explicit GridSim(const TouchConfig& cfg = TouchConfig()) : grid(calibratedGrid(cfg)) {}

  TouchFrame step(const RawFrame& f) {
    now += kStepMs;
    TouchFrame t = grid.update(now, f);
    if (t.event != TouchEvent::None) events.push_back(t);
    return t;
  }
  void hold(const RawFrame& f, uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += kStepMs) step(f);
  }
  int count(TouchEvent e) const {
    int n = 0;
    for (const auto& t : events) n += t.event == e;
    return n;
  }
};

void assertNear(float expected, float actual, float tol = 0.01f) { TEST_ASSERT_FLOAT_WITHIN(tol, expected, actual); }

// Drives TouchGrid and GestureClassifier the way main.cpp does.
struct Pipeline {
  GridSim sim;
  GestureClassifier gestures;
  std::vector<GestureResult> results;

  explicit Pipeline(const TouchConfig& cfg = TouchConfig()) : sim(cfg) {}

  void feed(const RawFrame& f) {
    TouchFrame t = sim.step(f);
    switch (t.event) {
      case TouchEvent::Down:
        gestures.begin(t.point);
        break;
      case TouchEvent::Move:
        gestures.add(t.point);
        break;
      case TouchEvent::Up:
        results.push_back(gestures.end(t.point.tMs));
        break;
      case TouchEvent::Cancel:
        gestures.cancel();
        break;
      case TouchEvent::None:
        break;
    }
  }
  // Finger slides from (x0,y0) to (x1,y1) over ms, then lifts.
  void slide(float x0, float y0, float x1, float y1, uint32_t ms) {
    const int steps = static_cast<int>(ms / kStepMs);
    for (int i = 0; i <= steps; i++) {
      const float f = static_cast<float>(i) / steps;
      feed(fingerAt(x0 + (x1 - x0) * f, y0 + (y1 - y0) * f));
    }
    for (int i = 0; i < 5; i++) feed(idleFrame());
  }
};


// =================================================================== TouchGrid

void test_calibrate_uses_median_per_channel() {
  TouchGrid g;
  RawFrame frames[5];
  const uint32_t values[5] = {1000, 1010, 990, 5000, 20};  // two outliers
  for (size_t i = 0; i < 5; i++) {
    frames[i] = idleFrame(values[i]);
    frames[i].ch[colChannel(4)] = 600 + static_cast<uint32_t>(i);  // 600..604
  }
  g.calibrate(frames, 5);
  TEST_ASSERT_TRUE(g.calibrated());
  assertNear(1000, g.baseline(rowChannel(0)), 0.001f);
  assertNear(602, g.baseline(colChannel(4)), 0.001f);
}

void test_calibrate_even_count_averages_middle_pair() {
  TouchGrid g;
  RawFrame frames[4] = {idleFrame(100), idleFrame(200), idleFrame(300), idleFrame(900)};
  g.calibrate(frames, 4);
  assertNear(250, g.baseline(0), 0.001f);
}

void test_calibrate_with_no_frames_does_nothing() {
  TouchGrid g;
  g.calibrate(nullptr, 0);
  TEST_ASSERT_FALSE(g.calibrated());
  RawFrame f = idleFrame();
  g.calibrate(&f, 0);
  TEST_ASSERT_FALSE(g.calibrated());
}

void test_first_frame_is_baseline_without_calibration() {
  TouchGrid g;
  TouchFrame t = g.update(0, idleFrame(700));
  TEST_ASSERT_TRUE(g.calibrated());
  TEST_ASSERT_EQUAL(TouchEvent::None, t.event);
  assertNear(700, g.baseline(3), 0.001f);
  assertNear(0, g.delta(3), 0.0001f);
}

void test_delta_is_relative_to_each_baseline() {
  // A long strip (baseline 1000) and a short one (baseline 250) dropping by
  // the same fraction give the same delta.
  TouchGrid g;
  RawFrame cal = idleFrame();
  cal.ch[colChannel(2)] = 250;
  g.calibrate(&cal, 1);
  RawFrame f = idleFrame();
  f.ch[rowChannel(1)] = 800;
  f.ch[colChannel(2)] = 200;
  g.update(0, f);
  assertNear(0.2f, g.delta(rowChannel(1)), 0.0001f);
  assertNear(0.2f, g.delta(colChannel(2)), 0.0001f);
  assertNear(0.2f, g.rowMax(), 0.0001f);
  assertNear(0.2f, g.colMax(), 0.0001f);
}

void test_raw_above_baseline_is_zero_delta() {
  TouchGrid g = calibratedGrid();
  RawFrame f = idleFrame(1030);
  g.update(0, f);
  for (size_t i = 0; i < kChannels; i++) assertNear(0, g.delta(i), 0.0001f);
}

void test_zero_baseline_channel_is_ignored() {
  TouchGrid g;
  RawFrame cal = idleFrame();
  cal.ch[rowChannel(0)] = 0;  // dead pin
  g.calibrate(&cal, 1);
  g.update(0, idleFrame());
  assertNear(0, g.delta(rowChannel(0)), 0.0001f);
}

void test_touch_down_needs_both_axes_and_debounce() {
  GridSim s;
  TouchFrame first = s.step(fingerOn(1, 3));
  TEST_ASSERT_EQUAL(TouchEvent::None, first.event);  // debouncing
  TEST_ASSERT_FALSE(first.touching);
  const uint32_t firstMs = s.now;
  TouchFrame second = s.step(fingerOn(1, 3));
  TEST_ASSERT_EQUAL(TouchEvent::Down, second.event);
  TEST_ASSERT_TRUE(second.touching);
  TEST_ASSERT_EQUAL_UINT32(firstMs, second.point.tMs);  // stroke starts at contact
  assertNear(0.75f, second.point.x);
  assertNear(0.25f, second.point.y);
  TEST_ASSERT_TRUE(s.grid.touching());
}

void test_single_noise_spike_is_not_a_touch() {
  GridSim s;
  s.step(fingerOn(2, 2));
  s.hold(idleFrame(), 200);
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Down));
}

void test_row_without_column_is_rejected() {
  GridSim s;
  float rows[kRows] = {0.4f, 0.4f, 0.4f, 0.4f, 0.4f};  // leg across all rows
  float cols[kCols] = {};
  s.hold(frameFrom(rows, cols), 2000);
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Down));
  TEST_ASSERT_FALSE(s.grid.touching());
}

void test_column_without_row_is_rejected() {
  GridSim s;
  float rows[kRows] = {};
  float cols[kCols] = {0, 0.5f, 0, 0, 0};
  s.hold(frameFrom(rows, cols), 2000);
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Down));
}

void test_weak_touch_below_on_threshold_is_ignored() {
  GridSim s;
  s.hold(fingerOn(2, 2, 0.08f), 1000);  // between off (0.06) and on (0.10)
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Down));
}

void test_centroid_between_strips() {
  GridSim s;
  float rows[kRows] = {0, 0, 0.3f, 0.3f, 0};
  float cols[kCols] = {0, 0, 0.3f, 0.3f, 0};
  s.hold(frameFrom(rows, cols), 60);
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Down));
  assertNear(0.625f, s.events[0].point.x);
  assertNear(0.625f, s.events[0].point.y);
}

void test_centroid_weights_by_delta() {
  GridSim s;
  float rows[kRows] = {0.3f, 0, 0, 0, 0};
  float cols[kCols] = {0, 0.3f, 0.15f, 0, 0};  // 2/3 on col 1, 1/3 on col 2
  s.hold(frameFrom(rows, cols), 60);
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Down));
  assertNear((1.0f * 2 / 3 + 2.0f / 3) / 4.0f, s.events[0].point.x);
  assertNear(0.0f, s.events[0].point.y);
}

void test_centroid_ignores_channels_below_fraction() {
  GridSim s;
  float rows[kRows] = {0, 0, 0, 0, 0.3f};
  float cols[kCols] = {0.09f, 0, 0, 0, 0.3f};  // 0.09 < 0.4 * 0.3: crosstalk
  s.hold(frameFrom(rows, cols), 60);
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Down));
  assertNear(1.0f, s.events[0].point.x);
  assertNear(1.0f, s.events[0].point.y);
}

void test_move_reports_new_positions() {
  GridSim s;
  s.hold(fingerOn(2, 0), 60);
  s.step(fingerOn(2, 4));
  const TouchFrame& last = s.events.back();
  TEST_ASSERT_EQUAL(TouchEvent::Move, last.event);
  TEST_ASSERT_EQUAL_UINT32(s.now, last.point.tMs);
  assertNear(1.0f, last.point.x);
  assertNear(0.5f, last.point.y);
}

void test_hysteresis_keeps_touch_between_thresholds() {
  GridSim s;
  s.hold(fingerOn(2, 2), 60);
  s.hold(fingerOn(2, 2, 0.08f), 400);  // below on, above off
  TEST_ASSERT_TRUE(s.grid.touching());
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Up));
}

void test_release_below_off_threshold_after_debounce() {
  GridSim s;
  s.hold(fingerOn(1, 1), 100);
  TouchFrame a = s.step(fingerOn(1, 1, 0.03f));
  const uint32_t liftMs = s.now;
  TEST_ASSERT_EQUAL(TouchEvent::None, a.event);  // debouncing the release
  TEST_ASSERT_TRUE(a.touching);
  TouchFrame b = s.step(idleFrame());
  TEST_ASSERT_EQUAL(TouchEvent::Up, b.event);
  TEST_ASSERT_FALSE(b.touching);
  TEST_ASSERT_EQUAL_UINT32(liftMs, b.point.tMs);  // time of the lift, not of the confirm
  assertNear(0.25f, b.point.x);  // last real position
  assertNear(0.25f, b.point.y);
}

void test_release_glitch_shorter_than_debounce_keeps_stroke() {
  GridSim s;
  s.hold(fingerOn(1, 1), 100);
  s.step(idleFrame());  // one sample dip
  s.hold(fingerOn(1, 1), 100);
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Down));
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Up));
  TEST_ASSERT_TRUE(s.grid.touching());
}

void test_release_when_one_axis_drops() {
  GridSim s;
  s.hold(fingerOn(3, 3), 100);
  float rows[kRows] = {0, 0, 0, 0.3f, 0};
  float cols[kCols] = {};
  s.hold(frameFrom(rows, cols), 60);
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Up));
}

void test_stuck_touch_is_cancelled_and_rebaselined() {
  GridSim s;
  const RawFrame stuck = fingerOn(2, 2);
  s.hold(stuck, 7900);
  TEST_ASSERT_TRUE(s.grid.touching());
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Cancel));
  s.hold(stuck, 200);
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Cancel));
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Up));
  TEST_ASSERT_FALSE(s.grid.touching());
  TEST_ASSERT_EQUAL_UINT32(1, s.grid.stuckCount());
  assertNear(700, s.grid.baseline(rowChannel(2)), 0.5f);
  // The same reading is now the normal: no new stroke.
  s.hold(stuck, 2000);
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Down));
}

void test_after_stuck_release_touches_work_again() {
  GridSim s;
  s.hold(fingerOn(2, 2), 8200);  // stuck, re-baselined low
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Cancel));
  s.hold(idleFrame(), 300);  // hand lifted: raw well above the stale baseline
  assertNear(kBase, s.grid.baseline(rowChannel(2)), 0.5f);
  s.hold(fingerOn(0, 4), 100);
  TEST_ASSERT_EQUAL(2, s.count(TouchEvent::Down));
}

void test_single_axis_activation_rebaselines_after_stuck_time() {
  GridSim s;
  float rows[kRows] = {0, 0.4f, 0.4f, 0, 0};
  float cols[kCols] = {};
  const RawFrame leg = frameFrom(rows, cols);
  s.hold(leg, 7900);
  TEST_ASSERT_EQUAL_UINT32(0, s.grid.stuckCount());
  s.hold(leg, 200);
  TEST_ASSERT_EQUAL_UINT32(1, s.grid.stuckCount());
  assertNear(0, s.grid.delta(rowChannel(1)), 0.0001f);
  TEST_ASSERT_EQUAL(0, (int)s.events.size());  // no stroke, no event
}

void test_baseline_tracks_slow_drift_while_idle() {
  GridSim s;
  // Raw creeps down 10 % over 60 s (humidity, warming leg): never a touch.
  for (int i = 0; i <= 3000; i++) {
    const uint32_t v = kBase - static_cast<uint32_t>(100.0f * i / 3000.0f);
    s.step(idleFrame(v));
  }
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Down));
  assertNear(900, s.grid.baseline(0), 25);
  s.hold(fingerOn(4, 0), 100);  // a real touch still registers
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Down));
}

void test_baseline_frozen_during_touch() {
  GridSim s;
  s.hold(fingerOn(2, 2), 5000);
  TEST_ASSERT_TRUE(s.grid.touching());
  assertNear(kBase, s.grid.baseline(rowChannel(2)), 0.001f);
  assertNear(kBase, s.grid.baseline(rowChannel(0)), 0.001f);
}

void test_baseline_not_learned_from_resting_axis() {
  GridSim s;
  float rows[kRows] = {0.2f, 0, 0, 0, 0};
  float cols[kCols] = {};
  s.hold(frameFrom(rows, cols), 3000);  // shorter than the stuck guard
  assertNear(kBase, s.grid.baseline(rowChannel(0)), 0.001f);
}

void test_rebaseline_uses_last_frame() {
  GridSim s;
  s.step(idleFrame(800));
  s.grid.rebaseline();
  assertNear(800, s.grid.baseline(5), 0.001f);
  s.hold(fingerOn(1, 1), 60);
  s.grid.rebaseline();
  TEST_ASSERT_FALSE(s.grid.touching());
}

void test_calibrate_during_touch_ends_stroke_silently() {
  GridSim s;
  s.hold(fingerOn(1, 1), 100);
  TEST_ASSERT_TRUE(s.grid.touching());
  RawFrame f = idleFrame();
  s.grid.calibrate(&f, 1);
  TEST_ASSERT_FALSE(s.grid.touching());
  s.hold(idleFrame(), 100);
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Up));
}

// One +7 % common-mode glitch (car USB noise) on an idle pad.
void test_one_glitch_sample_does_not_snap_baseline() {
  Pipeline p;
  p.feed(idleFrame(1070));
  for (uint32_t t = 0; t < 10000; t += kStepMs) p.feed(idleFrame());
  for (size_t i = 0; i < kChannels; i++) {
    assertNear(kBase, p.sim.grid.baseline(i), kBase * 0.01f);
    TEST_ASSERT_TRUE(p.sim.grid.delta(i) < p.sim.grid.config().offThreshold);
  }
  // A short touch still starts and ends normally.
  for (uint32_t t = 0; t < 100; t += kStepMs) p.feed(fingerAt(0.5f, 0.5f));
  for (int i = 0; i < 5; i++) p.feed(idleFrame());
  TEST_ASSERT_EQUAL(1, p.sim.count(TouchEvent::Down));
  TEST_ASSERT_EQUAL(1, p.sim.count(TouchEvent::Up));
  TEST_ASSERT_EQUAL(0, p.sim.count(TouchEvent::Cancel));
  TEST_ASSERT_EQUAL(1, (int)p.results.size());
  TEST_ASSERT_EQUAL(Gesture::Tap, p.results[0].gesture);
}

// The same at realistic touchRead() counts, where one count is 3 %.
void test_one_count_spike_at_low_counts_does_not_snap() {
  constexpr uint32_t kLow = 30;
  TouchGrid g;
  RawFrame cal = idleFrame(kLow);
  g.calibrate(&cal, 1);
  uint32_t now = 0;
  g.update(now += kStepMs, idleFrame(kLow + 2));
  for (int i = 0; i < 3000; i++) g.update(now += kStepMs, idleFrame(kLow));
  for (size_t i = 0; i < kChannels; i++) {
    assertNear(kLow, g.baseline(i), kLow * 0.01f);
    TEST_ASSERT_TRUE(g.delta(i) < g.config().offThreshold);
  }
  float rows[kRows] = {0, 0, 0.3f, 0, 0};
  float cols[kCols] = {0, 0, 0.3f, 0, 0};
  int downs = 0, ups = 0;
  for (int i = 0; i < 5; i++) downs += g.update(now += kStepMs, frameFrom(rows, cols, kLow)).event == TouchEvent::Down;
  for (int i = 0; i < 5; i++) ups += g.update(now += kStepMs, idleFrame(kLow)).event == TouchEvent::Up;
  TEST_ASSERT_EQUAL(1, downs);
  TEST_ASSERT_EQUAL(1, ups);
}

void test_snap_up_needs_a_run_and_takes_its_lowest_value() {
  GridSim s;
  s.hold(idleFrame(1100), 100);  // 5 samples: not yet
  assertNear(kBase, s.grid.baseline(0), 1.0f);
  s.step(idleFrame());  // the run is broken
  for (int i = 0; i < 9; i++) s.step(idleFrame(i == 4 ? 1080 : 1100));
  assertNear(kBase, s.grid.baseline(0), 1.0f);
  s.step(idleFrame(1100));  // tenth in a row
  assertNear(1080, s.grid.baseline(0), 0.01f);
  TEST_ASSERT_EQUAL(0, s.count(TouchEvent::Down));
}

void test_baseline_left_high_recovers_through_dead_band() {
  Pipeline p;
  // Something raised the readings for real (the pad lifted off the leg):
  // the baselines snap up to 1070.
  for (int i = 0; i < 20; i++) p.feed(idleFrame(1070));
  assertNear(1070, p.sim.grid.baseline(0), 0.5f);
  // Back to 1000: a delta of 0.065, between off and on.
  for (uint32_t t = 0; t < 30000; t += kStepMs) p.feed(idleFrame());
  for (size_t i = 0; i < kChannels; i++) assertNear(kBase, p.sim.grid.baseline(i), kBase * 0.01f);
  for (uint32_t t = 0; t < 100; t += kStepMs) p.feed(fingerAt(0.25f, 0.75f));
  for (int i = 0; i < 5; i++) p.feed(idleFrame());
  TEST_ASSERT_EQUAL(1, p.sim.count(TouchEvent::Up));
  TEST_ASSERT_EQUAL(0, p.sim.count(TouchEvent::Cancel));
  TEST_ASSERT_EQUAL(Gesture::Tap, p.results.back().gesture);
}

void test_dead_band_does_not_learn_a_resting_leg() {
  GridSim s;
  // A leg at 0.3 on the rows (single axis, on) and the columns sagging into
  // the dead band: the columns must not drift while the rows are on.
  float rows[kRows] = {0.3f, 0.3f, 0.3f, 0.3f, 0.3f};
  float cols[kCols] = {0.08f, 0.08f, 0.08f, 0.08f, 0.08f};
  s.hold(frameFrom(rows, cols), 5000);
  assertNear(kBase, s.grid.baseline(colChannel(2)), 0.001f);
  assertNear(kBase, s.grid.baseline(rowChannel(2)), 0.001f);
}

// Thigh muscle tensing, a palm slapped flat, the pad settling on the leg.
void test_all_channels_dropping_is_not_a_touch() {
  Pipeline p;
  float all[kRows] = {0.2f, 0.2f, 0.2f, 0.2f, 0.2f};
  for (uint32_t t = 0; t < 200; t += kStepMs) p.feed(frameFrom(all, all));
  for (int i = 0; i < 5; i++) p.feed(idleFrame());
  TEST_ASSERT_EQUAL(0, p.sim.count(TouchEvent::Down));
  TEST_ASSERT_EQUAL(0, (int)p.results.size());
}

void test_palm_on_four_by_four_strips_is_not_a_touch() {
  Pipeline p;
  float rows[kRows] = {0, 0.25f, 0.3f, 0.3f, 0.25f};
  float cols[kCols] = {0.25f, 0.3f, 0.3f, 0.25f, 0};
  for (uint32_t t = 0; t < 150; t += kStepMs) p.feed(frameFrom(rows, cols));
  for (int i = 0; i < 5; i++) p.feed(idleFrame());
  TEST_ASSERT_EQUAL(0, p.sim.count(TouchEvent::Down));
  TEST_ASSERT_EQUAL(0, (int)p.results.size());
}

void test_three_strips_per_axis_is_still_a_finger() {
  GridSim s;
  float rows[kRows] = {0, 0.15f, 0.3f, 0.15f, 0};
  float cols[kCols] = {0, 0, 0.15f, 0.3f, 0.15f};
  s.hold(frameFrom(rows, cols), 60);
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Down));
  assertNear(0.75f, s.events[0].point.x);
  assertNear(0.5f, s.events[0].point.y);
}

void test_palm_spreading_after_touch_down_cancels_stroke() {
  Pipeline p;
  p.feed(fingerOn(2, 2));
  p.feed(fingerOn(2, 2));
  TEST_ASSERT_EQUAL(1, p.sim.count(TouchEvent::Down));
  float all[kRows] = {0.3f, 0.3f, 0.3f, 0.3f, 0.3f};
  p.feed(frameFrom(all, all));  // one wide sample is not enough
  TEST_ASSERT_TRUE(p.sim.grid.touching());
  p.feed(frameFrom(all, all));
  TEST_ASSERT_FALSE(p.sim.grid.touching());
  TEST_ASSERT_EQUAL(1, p.sim.count(TouchEvent::Cancel));
  TEST_ASSERT_EQUAL(CancelReason::WideContact, p.sim.events.back().cancelReason);
  for (int i = 0; i < 3; i++) p.feed(frameFrom(all, all));
  for (int i = 0; i < 5; i++) p.feed(idleFrame());
  TEST_ASSERT_EQUAL(1, p.sim.count(TouchEvent::Down));
  TEST_ASSERT_EQUAL(0, (int)p.results.size());
}

void test_stuck_cancel_reports_its_reason() {
  GridSim s;
  s.hold(fingerOn(2, 2), 8200);
  TEST_ASSERT_EQUAL(1, s.count(TouchEvent::Cancel));
  TEST_ASSERT_EQUAL(CancelReason::Stuck, s.events.back().cancelReason);
}

void test_orientation_flip_x() {
  TouchConfig cfg;
  cfg.orientation.flipX = true;
  GridSim s(cfg);
  s.hold(fingerOn(1, 0), 60);
  assertNear(1.0f, s.events[0].point.x);
  assertNear(0.25f, s.events[0].point.y);
}

void test_orientation_flip_y() {
  TouchConfig cfg;
  cfg.orientation.flipY = true;
  GridSim s(cfg);
  s.hold(fingerOn(1, 0), 60);
  assertNear(0.0f, s.events[0].point.x);
  assertNear(0.75f, s.events[0].point.y);
}

void test_orientation_swap_then_flip() {
  TouchConfig cfg;
  cfg.orientation.swapXY = true;
  GridSim a(cfg);
  a.hold(fingerOn(1, 4), 60);  // row 1 -> x, col 4 -> y
  assertNear(0.25f, a.events[0].point.x);
  assertNear(1.0f, a.events[0].point.y);

  cfg.orientation.flipX = true;  // swap first, then mirror the new x
  GridSim b(cfg);
  b.hold(fingerOn(1, 4), 60);
  assertNear(0.75f, b.events[0].point.x);
  assertNear(1.0f, b.events[0].point.y);
}

// ============================================================ GestureClassifier

// A straight stroke from (x0,y0) to (x1,y1) in `steps` moves over durationMs.
GestureResult stroke(GestureClassifier& g, uint32_t t0, float x0, float y0, float x1, float y1,
                     uint32_t durationMs, int steps = 10) {
  g.begin({t0, x0, y0});
  for (int i = 1; i <= steps; i++) {
    const float f = static_cast<float>(i) / steps;
    g.add({t0 + durationMs * i / steps, x0 + (x1 - x0) * f, y0 + (y1 - y0) * f});
  }
  return g.end(t0 + durationMs);
}

GestureResult tapAt(GestureClassifier& g, uint32_t t0, uint32_t durationMs = 120) {
  return stroke(g, t0, 0.5f, 0.5f, 0.52f, 0.5f, durationMs, 3);
}

void test_tap() {
  GestureClassifier g;
  GestureResult r = tapAt(g, 1000);
  TEST_ASSERT_EQUAL(Gesture::Tap, r.gesture);
  TEST_ASSERT_TRUE(r.sendKey);
}

void test_single_point_tap() {
  GestureClassifier g;
  g.begin({1000, 0.3f, 0.3f});
  GestureResult r = g.end(1080);
  TEST_ASSERT_EQUAL(Gesture::Tap, r.gesture);
}

void test_too_short_is_none() {
  GestureClassifier g;
  g.begin({1000, 0.3f, 0.3f});
  GestureResult r = g.end(1010);
  TEST_ASSERT_EQUAL(Gesture::None, r.gesture);
  TEST_ASSERT_FALSE(r.sendKey);
}

void test_long_stationary_hold_is_none() {
  GestureClassifier g;
  GestureResult r = stroke(g, 1000, 0.5f, 0.5f, 0.55f, 0.52f, 2000, 50);
  TEST_ASSERT_EQUAL(Gesture::None, r.gesture);
  TEST_ASSERT_FALSE(r.sendKey);
}

void test_tap_that_moved_too_far_is_not_tap() {
  GestureClassifier g;
  GestureResult r = stroke(g, 1000, 0.5f, 0.5f, 0.5f, 0.68f, 200, 4);  // 0.18 path
  TEST_ASSERT_NOT_EQUAL(Gesture::Tap, r.gesture);
}

void test_swipe_right() {
  GestureClassifier g;
  GestureResult r = stroke(g, 1000, 0.1f, 0.5f, 0.9f, 0.55f, 300);
  TEST_ASSERT_EQUAL(Gesture::SwipeRight, r.gesture);
  TEST_ASSERT_TRUE(r.sendKey);
}

void test_swipe_left() {
  GestureClassifier g;
  TEST_ASSERT_EQUAL(Gesture::SwipeLeft, stroke(g, 1000, 0.9f, 0.4f, 0.2f, 0.4f, 300).gesture);
}

void test_swipe_up_is_toward_the_knee() {
  GestureClassifier g;
  TEST_ASSERT_EQUAL(Gesture::SwipeUp, stroke(g, 1000, 0.5f, 0.9f, 0.5f, 0.1f, 300).gesture);
}

void test_swipe_down() {
  GestureClassifier g;
  TEST_ASSERT_EQUAL(Gesture::SwipeDown, stroke(g, 1000, 0.45f, 0.1f, 0.5f, 0.8f, 300).gesture);
}

void test_short_swipe_is_not_a_swipe() {
  GestureClassifier g;
  GestureResult r = stroke(g, 1000, 0.4f, 0.5f, 0.7f, 0.5f, 300);  // 0.30 < 0.35
  TEST_ASSERT_EQUAL(Gesture::Scribble, r.gesture);
  TEST_ASSERT_FALSE(r.sendKey);
}

void test_diagonal_is_not_a_swipe() {
  GestureClassifier g;
  GestureResult r = stroke(g, 1000, 0.1f, 0.1f, 0.8f, 0.6f, 300);  // ratio 1.4
  TEST_ASSERT_EQUAL(Gesture::Scribble, r.gesture);
}

void test_slow_swipe_is_scribble() {
  GestureClassifier g;
  GestureResult r = stroke(g, 1000, 0.1f, 0.5f, 0.9f, 0.5f, 1200, 40);
  TEST_ASSERT_EQUAL(Gesture::Scribble, r.gesture);
  TEST_ASSERT_FALSE(r.sendKey);
}

void test_wiggly_stroke_is_scribble() {
  GestureClassifier g;
  // Zig-zags up and down while drifting right: big path, modest displacement.
  g.begin({1000, 0.1f, 0.5f});
  for (int i = 1; i <= 8; i++) g.add({1000u + 50u * i, 0.1f + 0.1f * i, (i % 2) ? 0.2f : 0.8f});
  g.add({1450, 0.9f, 0.5f});
  GestureResult r = g.end(1450);
  TEST_ASSERT_EQUAL(Gesture::Scribble, r.gesture);
}

void test_back_and_forth_is_not_a_swipe() {
  GestureClassifier g;
  g.begin({1000, 0.1f, 0.5f});
  g.add({1150, 0.9f, 0.5f});
  g.add({1300, 0.1f, 0.5f});
  g.add({1450, 0.6f, 0.5f});  // ends 0.5 right of start, path 2.1
  TEST_ASSERT_EQUAL(Gesture::Scribble, g.end(1450).gesture);
}

void test_short_noisy_stroke_is_none() {
  GestureClassifier g;
  // Longer than a tap, moved more than a hold allows, less than a scribble.
  GestureResult r = stroke(g, 1000, 0.5f, 0.5f, 0.5f, 0.68f, 500, 5);
  TEST_ASSERT_EQUAL(Gesture::None, r.gesture);
}

void test_handwriting_letter_is_scribble() {
  GestureClassifier g;
  // A loop like an "o", drawn in 700 ms.
  g.begin({1000, 0.5f, 0.2f});
  for (int i = 1; i <= 35; i++) {
    const float a = 6.2832f * i / 35.0f;
    g.add({1000u + 20u * i, 0.5f + 0.25f * std::sin(a), 0.5f - 0.3f * std::cos(a)});
  }
  GestureResult r = g.end(1700);
  TEST_ASSERT_EQUAL(Gesture::Scribble, r.gesture);
  TEST_ASSERT_FALSE(r.sendKey);
}

void test_result_only_once_per_stroke() {
  GestureClassifier g;
  TEST_ASSERT_EQUAL(Gesture::Tap, tapAt(g, 1000).gesture);
  GestureResult again = g.end(2000);
  TEST_ASSERT_EQUAL(Gesture::None, again.gesture);
  TEST_ASSERT_FALSE(again.sendKey);
  TEST_ASSERT_FALSE(g.active());
}

void test_end_without_stroke_is_none() {
  GestureClassifier g;
  TEST_ASSERT_EQUAL(Gesture::None, g.end(5000).gesture);
  g.add({5000, 0.5f, 0.5f});  // ignored without begin()
  TEST_ASSERT_FALSE(g.active());
}

void test_cancel_drops_stroke() {
  GestureClassifier g;
  g.begin({1000, 0.1f, 0.5f});
  g.add({1200, 0.9f, 0.5f});
  g.cancel();
  TEST_ASSERT_FALSE(g.active());
  TEST_ASSERT_EQUAL(Gesture::None, g.end(1300).gesture);
}

void test_begin_restarts_unfinished_stroke() {
  GestureClassifier g;
  g.begin({1000, 0.1f, 0.5f});
  g.add({1200, 0.9f, 0.5f});
  GestureResult r = tapAt(g, 5000);  // begin() again without end()
  TEST_ASSERT_EQUAL(Gesture::Tap, r.gesture);
}

void test_key_cooldown_suppresses_close_keys() {
  GestureClassifier g;
  GestureResult a = tapAt(g, 1000);  // ends at 1120
  GestureResult b = tapAt(g, 1200);  // ends at 1320: 200 ms later
  TEST_ASSERT_TRUE(a.sendKey);
  TEST_ASSERT_EQUAL(Gesture::Tap, b.gesture);  // still reported
  TEST_ASSERT_FALSE(b.sendKey);
  GestureResult c = tapAt(g, 1500);  // ends at 1620: 300 ms after b
  TEST_ASSERT_TRUE(c.sendKey);
}

void test_key_cooldown_restarts_on_suppressed_gestures() {
  GestureClassifier g;
  int keys = 0;
  // Noise taps every 200 ms for 3 s: one key at most.
  for (uint32_t t = 1000; t < 4000; t += 200) keys += tapAt(g, t, 100).sendKey;
  TEST_ASSERT_EQUAL(1, keys);
}

void test_cooldown_applies_across_gesture_types() {
  GestureClassifier g;
  TEST_ASSERT_TRUE(stroke(g, 1000, 0.1f, 0.5f, 0.9f, 0.5f, 300).sendKey);  // ends 1300
  GestureResult r = tapAt(g, 1400);  // ends 1520, 220 ms later
  TEST_ASSERT_EQUAL(Gesture::Tap, r.gesture);
  TEST_ASSERT_FALSE(r.sendKey);
}

void test_scribble_does_not_start_cooldown() {
  GestureConfig cfg;
  cfg.writingHoldMs = 0;  // only the cooldown here
  GestureClassifier g(cfg);
  TEST_ASSERT_EQUAL(Gesture::Scribble, stroke(g, 1000, 0.1f, 0.1f, 0.8f, 0.6f, 300).gesture);  // ends 1300
  TEST_ASSERT_TRUE(tapAt(g, 1320).sendKey);
}

// Centroid jitter: a fixed +/-0.015 zig-zag around a point, every sample.
void jitteryStill(GestureClassifier& g, uint32_t t0, uint32_t durationMs) {
  g.begin({t0, 0.5f, 0.5f});
  int i = 1;
  for (uint32_t t = kStepMs; t <= durationMs; t += kStepMs, i++) {
    const float jx = (i % 2) ? 0.015f : -0.015f;
    const float jy = ((i / 2) % 2) ? 0.015f : -0.015f;
    g.add({t0 + t, 0.5f + jx, 0.5f + jy});
  }
}

void test_jittery_tap_is_tap() {
  GestureClassifier g;
  jitteryStill(g, 1000, 250);
  GestureResult r = g.end(1250);
  TEST_ASSERT_TRUE(g.stats().path > 0.15f);  // the old path rule would miss it
  TEST_ASSERT_EQUAL(Gesture::Tap, r.gesture);
  TEST_ASSERT_TRUE(r.sendKey);
}

void test_jittery_hold_is_none() {
  GestureClassifier g;
  jitteryStill(g, 1000, 2000);
  GestureResult r = g.end(3000);
  TEST_ASSERT_TRUE(g.stats().path > 0.2f);
  TEST_ASSERT_TRUE(g.stats().maxExcursion < 0.05f);
  TEST_ASSERT_EQUAL(Gesture::None, r.gesture);
  TEST_ASSERT_FALSE(r.sendKey);
}

void test_max_excursion_is_farthest_point_from_start() {
  GestureClassifier g;
  g.begin({1000, 0.5f, 0.5f});
  g.add({1020, 0.8f, 0.5f});
  g.add({1040, 0.5f, 0.5f});  // back where it started
  g.end(1060);
  assertNear(0.3f, g.stats().maxExcursion, 0.001f);
  assertNear(0.6f, g.stats().path, 0.001f);
}

// A loop like an "o", drawn in 700 ms from t0; ends at t0 + 700.
GestureResult letterO(GestureClassifier& g, uint32_t t0) {
  g.begin({t0, 0.5f, 0.2f});
  for (int i = 1; i <= 35; i++) {
    const float a = 6.2832f * i / 35.0f;
    g.add({t0 + 20u * i, 0.5f + 0.25f * std::sin(a), 0.5f - 0.3f * std::cos(a)});
  }
  return g.end(t0 + 700);
}

void test_dot_after_scribble_sends_no_key() {
  GestureClassifier g;
  TEST_ASSERT_EQUAL(Gesture::Scribble, letterO(g, 1000).gesture);  // ends 1700
  GestureResult dot = tapAt(g, 2000);
  TEST_ASSERT_EQUAL(Gesture::Tap, dot.gesture);  // still reported to the phone
  TEST_ASSERT_FALSE(dot.sendKey);
  TEST_ASSERT_TRUE(dot.writing);
}

void test_straight_stroke_after_scribble_sends_no_key() {
  GestureClassifier g;
  letterO(g, 1000);  // ends 1700
  GestureResult l = stroke(g, 1900, 0.3f, 0.2f, 0.3f, 0.7f, 300);  // an "l"
  TEST_ASSERT_EQUAL(Gesture::SwipeDown, l.gesture);
  TEST_ASSERT_FALSE(l.sendKey);
  TEST_ASSERT_TRUE(l.writing);
}

void test_tap_after_writing_pause_sends_key() {
  GestureClassifier g;
  letterO(g, 1000);  // ends 1700
  GestureResult r = tapAt(g, 3700);  // 2 s later
  TEST_ASSERT_EQUAL(Gesture::Tap, r.gesture);
  TEST_ASSERT_TRUE(r.sendKey);
  TEST_ASSERT_FALSE(r.writing);
}

void test_writing_window_stays_open_while_writing() {
  GestureClassifier g;
  letterO(g, 1000);                                     // ends 1700
  stroke(g, 2500, 0.3f, 0.2f, 0.3f, 0.7f, 300);         // "l", ends 2800
  GestureResult dot = tapAt(g, 4000);                   // 1.2 s after the l
  TEST_ASSERT_FALSE(dot.sendKey);
  GestureResult later = tapAt(g, 6000);                 // pause: writing is over
  TEST_ASSERT_TRUE(later.sendKey);
}

void test_custom_config_thresholds() {
  GestureConfig cfg;
  cfg.tapMaxMs = 100;
  cfg.keyCooldownMs = 0;
  GestureClassifier g(cfg);
  TEST_ASSERT_EQUAL(Gesture::None, tapAt(g, 1000, 150).gesture);  // now a hold
  TEST_ASSERT_EQUAL(Gesture::Tap, tapAt(g, 2000, 80).gesture);
  TEST_ASSERT_TRUE(tapAt(g, 2090, 80).sendKey);  // no cooldown
}

void test_classify_pure_function() {
  GestureConfig cfg;
  StrokeStats s;
  s.points = 2;
  s.durationMs = 400;
  s.dx = 0.0f;
  s.dy = -0.5f;
  s.path = 0.5f;
  s.maxExcursion = 0.5f;
  TEST_ASSERT_EQUAL(Gesture::SwipeUp, classify(s, cfg));
  s.durationMs = 900;  // limit is exclusive
  TEST_ASSERT_EQUAL(Gesture::Scribble, classify(s, cfg));
  s.points = 0;
  TEST_ASSERT_EQUAL(Gesture::None, classify(s, cfg));
}

void test_gesture_wire_codes_usages_and_names() {
  TEST_ASSERT_EQUAL_UINT8(0, (uint8_t)Gesture::None);
  TEST_ASSERT_EQUAL_UINT8(1, (uint8_t)Gesture::Tap);
  TEST_ASSERT_EQUAL_UINT8(2, (uint8_t)Gesture::SwipeRight);
  TEST_ASSERT_EQUAL_UINT8(3, (uint8_t)Gesture::SwipeLeft);
  TEST_ASSERT_EQUAL_UINT8(4, (uint8_t)Gesture::SwipeUp);
  TEST_ASSERT_EQUAL_UINT8(5, (uint8_t)Gesture::SwipeDown);
  TEST_ASSERT_EQUAL_UINT8(6, (uint8_t)Gesture::Scribble);
  TEST_ASSERT_EQUAL_HEX16(0xCD, consumerUsage(Gesture::Tap));
  TEST_ASSERT_EQUAL_HEX16(0xB5, consumerUsage(Gesture::SwipeRight));
  TEST_ASSERT_EQUAL_HEX16(0xB6, consumerUsage(Gesture::SwipeLeft));
  TEST_ASSERT_EQUAL_HEX16(0xE9, consumerUsage(Gesture::SwipeUp));
  TEST_ASSERT_EQUAL_HEX16(0xEA, consumerUsage(Gesture::SwipeDown));
  TEST_ASSERT_EQUAL_HEX16(0, consumerUsage(Gesture::Scribble));
  TEST_ASSERT_EQUAL_HEX16(0, consumerUsage(Gesture::None));
  TEST_ASSERT_FALSE(isKeyGesture(Gesture::Scribble));
  TEST_ASSERT_FALSE(isKeyGesture(Gesture::None));
  TEST_ASSERT_TRUE(isKeyGesture(Gesture::SwipeDown));
  TEST_ASSERT_EQUAL_STRING("tap", gestureName(Gesture::Tap));
  TEST_ASSERT_EQUAL_STRING("scribble", gestureName(Gesture::Scribble));
  TEST_ASSERT_EQUAL_STRING("up", gestureName(Gesture::SwipeUp));
}

// ======================================================= grid + gesture, end to end

void test_end_to_end_swipe_right() {
  Pipeline p;
  p.slide(0.05f, 0.5f, 0.95f, 0.5f, 300);
  TEST_ASSERT_EQUAL(1, (int)p.results.size());
  TEST_ASSERT_EQUAL(Gesture::SwipeRight, p.results[0].gesture);
  TEST_ASSERT_TRUE(p.results[0].sendKey);
}

void test_end_to_end_swipe_up() {
  Pipeline p;
  p.slide(0.5f, 0.95f, 0.5f, 0.05f, 300);
  TEST_ASSERT_EQUAL(1, (int)p.results.size());
  TEST_ASSERT_EQUAL(Gesture::SwipeUp, p.results[0].gesture);
}

void test_end_to_end_flip_x_turns_right_into_left() {
  TouchConfig cfg;
  cfg.orientation.flipX = true;
  Pipeline p(cfg);
  p.slide(0.05f, 0.5f, 0.95f, 0.5f, 300);
  TEST_ASSERT_EQUAL(1, (int)p.results.size());
  TEST_ASSERT_EQUAL(Gesture::SwipeLeft, p.results[0].gesture);
}

void test_end_to_end_tap() {
  Pipeline p;
  p.slide(0.5f, 0.5f, 0.5f, 0.5f, 100);
  TEST_ASSERT_EQUAL(1, (int)p.results.size());
  TEST_ASSERT_EQUAL(Gesture::Tap, p.results[0].gesture);
  TEST_ASSERT_TRUE(p.results[0].sendKey);
}

void test_end_to_end_held_finger_sends_nothing() {
  Pipeline p;
  // Held for 3 s, then lifted: no result while held, None at release.
  for (uint32_t t = 0; t < 3000; t += kStepMs) {
    p.feed(fingerAt(0.5f, 0.5f));
    TEST_ASSERT_EQUAL(0, (int)p.results.size());
  }
  for (int i = 0; i < 5; i++) p.feed(idleFrame());
  TEST_ASSERT_EQUAL(1, (int)p.results.size());
  TEST_ASSERT_EQUAL(Gesture::None, p.results[0].gesture);
  TEST_ASSERT_FALSE(p.results[0].sendKey);
}

void test_end_to_end_stuck_finger_sends_nothing() {
  Pipeline p;
  for (uint32_t t = 0; t < 20000; t += kStepMs) p.feed(fingerAt(0.2f, 0.7f));
  for (int i = 0; i < 5; i++) p.feed(idleFrame());
  TEST_ASSERT_EQUAL(0, (int)p.results.size());
  TEST_ASSERT_EQUAL(1, p.sim.count(TouchEvent::Cancel));
}

void test_end_to_end_resting_leg_sends_nothing() {
  Pipeline p;
  float rows[kRows] = {0.3f, 0.3f, 0.3f, 0.3f, 0.3f};
  float cols[kCols] = {};
  for (uint32_t t = 0; t < 20000; t += kStepMs) p.feed(frameFrom(rows, cols));
  TEST_ASSERT_EQUAL(0, (int)p.results.size());
  TEST_ASSERT_EQUAL(0, p.sim.count(TouchEvent::Down));
}

// ================================================================ StrokeEncoder

uint32_t le32(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

void test_encoder_start_packet() {
  StrokeEncoder e;
  StrokePacket p = e.begin(0x12345678);
  TEST_ASSERT_EQUAL_UINT8(6, p.len);
  TEST_ASSERT_EQUAL_HEX8(0x01, p.data[0]);
  TEST_ASSERT_EQUAL_UINT8(0, p.data[1]);
  TEST_ASSERT_EQUAL_HEX32(0x12345678, le32(p.data + 2));
  TEST_ASSERT_EQUAL_HEX8(0x78, p.data[2]);  // little endian
  TEST_ASSERT_TRUE(e.active());
}

void test_encoder_full_points_packet() {
  StrokeEncoder e;
  e.begin(1000);
  StrokePacket out;
  const float xs[5] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
  for (int i = 0; i < 4; i++) TEST_ASSERT_FALSE(e.add({1000u + 20u * i, xs[i], 1.0f - xs[i]}, out));
  TEST_ASSERT_TRUE(e.add({1080 + 300, xs[4], 0.0f}, out));  // dt 300 -> 255
  TEST_ASSERT_EQUAL_UINT8(18, out.len);
  TEST_ASSERT_EQUAL_HEX8(0x02, out.data[0]);
  TEST_ASSERT_EQUAL_UINT8(0, out.data[1]);
  TEST_ASSERT_EQUAL_UINT8(5, out.data[2]);
  const uint8_t expected[15] = {0, 255, 0, 64, 191, 20, 128, 128, 20, 191, 64, 20, 255, 0, 255};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, out.data + 3, 15);
}

void test_encoder_first_dt_is_from_t0() {
  StrokeEncoder e;
  e.begin(5000);
  StrokePacket pk[2];
  StrokePacket out;
  e.add({5040, 0.5f, 0.5f}, out);
  TEST_ASSERT_EQUAL(2u, e.end(Gesture::Tap, pk));
  TEST_ASSERT_EQUAL_UINT8(1, pk[0].data[2]);
  TEST_ASSERT_EQUAL_UINT8(40, pk[0].data[5]);
}

void test_encoder_end_flushes_partial_then_end() {
  StrokeEncoder e;
  e.begin(0);
  StrokePacket out;
  int full = 0;
  for (uint32_t i = 0; i < 7; i++) full += e.add({i * 20, 0.1f, 0.2f}, out);
  TEST_ASSERT_EQUAL(1, full);
  StrokePacket pk[2];
  TEST_ASSERT_EQUAL(2u, e.end(Gesture::SwipeDown, pk));
  TEST_ASSERT_EQUAL_HEX8(0x02, pk[0].data[0]);
  TEST_ASSERT_EQUAL_UINT8(2, pk[0].data[2]);
  TEST_ASSERT_EQUAL_UINT8(9, pk[0].len);
  TEST_ASSERT_EQUAL_UINT8(3, pk[1].len);
  TEST_ASSERT_EQUAL_HEX8(0x03, pk[1].data[0]);
  TEST_ASSERT_EQUAL_UINT8(0, pk[1].data[1]);
  TEST_ASSERT_EQUAL_UINT8(5, pk[1].data[2]);  // SwipeDown
  TEST_ASSERT_FALSE(e.active());
}

void test_encoder_end_after_exact_packet_is_end_only() {
  StrokeEncoder e;
  e.begin(0);
  StrokePacket out;
  for (uint32_t i = 0; i < 5; i++) e.add({i * 20, 0.5f, 0.5f}, out);
  StrokePacket pk[2];
  TEST_ASSERT_EQUAL(1u, e.end(Gesture::Scribble, pk));
  TEST_ASSERT_EQUAL_HEX8(0x03, pk[0].data[0]);
  TEST_ASSERT_EQUAL_UINT8(6, pk[0].data[2]);
}

void test_encoder_packets_never_exceed_20_bytes() {
  StrokeEncoder e;
  StrokePacket p = e.begin(0);
  TEST_ASSERT_TRUE(p.len <= 20);
  StrokePacket out;
  size_t points = 0;
  for (uint32_t i = 0; i < 503; i++) {
    if (e.add({i * 20, (i % 100) / 100.0f, 0.5f}, out)) {
      TEST_ASSERT_TRUE(out.len <= 20);
      TEST_ASSERT_EQUAL_UINT8(3 + 3 * out.data[2], out.len);
      points += out.data[2];
    }
  }
  StrokePacket pk[2];
  const size_t n = e.end(Gesture::Scribble, pk);
  for (size_t i = 0; i < n; i++) {
    TEST_ASSERT_TRUE(pk[i].len <= 20);
    if (pk[i].data[0] == 0x02) points += pk[i].data[2];
  }
  TEST_ASSERT_EQUAL(503u, points);  // nothing lost
}

void test_encoder_stroke_ids_count_and_wrap() {
  StrokeEncoder e;
  StrokePacket pk[2];
  for (int i = 0; i < 256; i++) {
    StrokePacket s = e.begin(i);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(i), s.data[1]);
    e.end(Gesture::None, pk);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(i), pk[0].data[1]);
  }
  TEST_ASSERT_EQUAL_UINT8(0, e.begin(0).data[1]);  // after id 255 comes 0 again
}

void test_encoder_inactive_ignores_points_and_end() {
  StrokeEncoder e;
  StrokePacket out, pk[2];
  for (int i = 0; i < 10; i++) TEST_ASSERT_FALSE(e.add({0, 0.5f, 0.5f}, out));
  TEST_ASSERT_EQUAL(0u, e.end(Gesture::Tap, pk));
  e.begin(0);
  e.end(Gesture::Tap, pk);
  TEST_ASSERT_EQUAL(0u, e.end(Gesture::Tap, pk));  // no second END
}

void test_encoder_begin_drops_unfinished_points() {
  StrokeEncoder e;
  StrokePacket out, pk[2];
  e.begin(0);
  e.add({10, 0.1f, 0.1f}, out);
  e.begin(100);  // new stroke: old points gone
  TEST_ASSERT_EQUAL(1u, e.end(Gesture::None, pk));
  TEST_ASSERT_EQUAL_UINT8(1, pk[0].data[1]);
}

void test_encoder_dt_clamps_and_backwards_time() {
  StrokeEncoder e;
  e.begin(1000);
  StrokePacket out, pk[2];
  e.add({1000 + 255, 0, 0}, out);
  e.add({1000 + 255 + 256, 0, 0}, out);
  e.add({1000, 0, 0}, out);  // earlier than the previous point
  e.end(Gesture::None, pk);
  TEST_ASSERT_EQUAL_UINT8(255, pk[0].data[5]);
  TEST_ASSERT_EQUAL_UINT8(255, pk[0].data[8]);
  TEST_ASSERT_EQUAL_UINT8(0, pk[0].data[11]);
}

void test_encoder_quantize() {
  TEST_ASSERT_EQUAL_UINT8(0, StrokeEncoder::quantize(0));
  TEST_ASSERT_EQUAL_UINT8(0, StrokeEncoder::quantize(-0.5f));
  TEST_ASSERT_EQUAL_UINT8(255, StrokeEncoder::quantize(1));
  TEST_ASSERT_EQUAL_UINT8(255, StrokeEncoder::quantize(7));
  TEST_ASSERT_EQUAL_UINT8(128, StrokeEncoder::quantize(0.5f));
  TEST_ASSERT_EQUAL_UINT8(0, StrokeEncoder::quantize(NAN));
  TEST_ASSERT_EQUAL_UINT8(3, StrokeEncoder::quantize(0.01f));
}

// ====================================================================== Sha256

std::string hex(const uint8_t* d, size_t n) {
  static const char* k = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; i++) {
    s += k[d[i] >> 4];
    s += k[d[i] & 15];
  }
  return s;
}

std::string sha(const std::string& m) {
  uint8_t d[32];
  Sha256::hash(reinterpret_cast<const uint8_t*>(m.data()), m.size(), d);
  return hex(d, 32);
}

void test_sha256_empty() {
  TEST_ASSERT_EQUAL_STRING("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", sha("").c_str());
}

void test_sha256_abc() {
  TEST_ASSERT_EQUAL_STRING("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", sha("abc").c_str());
}

void test_sha256_448_bits() {
  TEST_ASSERT_EQUAL_STRING("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
                           sha("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq").c_str());
}

void test_sha256_896_bits() {
  TEST_ASSERT_EQUAL_STRING(
      "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1",
      sha("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrst"
          "nopqrstu")
          .c_str());
}

void test_sha256_million_a_incremental() {
  Sha256 s;
  uint8_t chunk[1000];
  memset(chunk, 'a', sizeof chunk);
  for (int i = 0; i < 1000; i++) s.update(chunk, sizeof chunk);
  uint8_t d[32];
  s.finish(d);
  TEST_ASSERT_EQUAL_STRING("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", hex(d, 32).c_str());
}

void test_sha256_any_split_matches_one_shot() {
  std::vector<uint8_t> msg(1000);
  for (size_t i = 0; i < msg.size(); i++) msg[i] = static_cast<uint8_t>(i * 7 + 3);
  uint8_t ref[32];
  Sha256::hash(msg.data(), msg.size(), ref);
  const size_t splits[] = {1, 3, 55, 56, 63, 64, 65, 127, 200, 999};
  for (size_t split : splits) {
    Sha256 s;
    for (size_t off = 0; off < msg.size(); off += split) {
      const size_t n = std::min(split, msg.size() - off);
      s.update(msg.data() + off, n);
    }
    uint8_t d[32];
    s.finish(d);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(ref, d, 32);
  }
}

void test_sha256_reusable_after_finish() {
  Sha256 s;
  uint8_t d[32];
  s.update(reinterpret_cast<const uint8_t*>("xyz"), 3);
  s.finish(d);
  s.update(reinterpret_cast<const uint8_t*>("abc"), 3);
  s.finish(d);
  TEST_ASSERT_EQUAL_STRING("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", hex(d, 32).c_str());
}

// ================================================================== OtaSession

struct FakeSink : OtaSink {
  bool failBegin = false, failWrite = false, failFinish = false;
  int begins = 0, finishes = 0, aborts = 0;
  uint32_t beginSize = 0;
  std::vector<uint8_t> data;
  uint32_t* clock = nullptr;  // advanced by beginTakesMs in begin() (the erase)
  uint32_t beginTakesMs = 0;

  bool begin(uint32_t size) override {
    begins++;
    beginSize = size;
    if (clock != nullptr) *clock += beginTakesMs;
    data.clear();
    return !failBegin;
  }
  bool write(const uint8_t* d, size_t n) override {
    if (failWrite) return false;
    data.insert(data.end(), d, d + n);
    return true;
  }
  bool finish() override {
    finishes++;
    return !failFinish;
  }
  void abort() override { aborts++; }
};

constexpr uint32_t kSlot = 1966080;  // min_spiffs.csv app slot

std::vector<uint8_t> image(size_t n) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; i++) v[i] = static_cast<uint8_t>((i * 31 + 7) ^ (i >> 8));
  return v;
}

std::vector<uint8_t> beginCmd(uint32_t size, const uint8_t hash[32]) {
  std::vector<uint8_t> c = {0x01, uint8_t(size), uint8_t(size >> 8), uint8_t(size >> 16), uint8_t(size >> 24)};
  c.insert(c.end(), hash, hash + 32);
  return c;
}

std::vector<uint8_t> dataCmd(uint32_t offset, const uint8_t* p, size_t n) {
  std::vector<uint8_t> c = {uint8_t(offset), uint8_t(offset >> 8), uint8_t(offset >> 16), uint8_t(offset >> 24)};
  c.insert(c.end(), p, p + n);
  return c;
}

struct OtaRig {
  FakeSink sink;
  OtaSession ota;
  std::vector<uint8_t> img;
  uint8_t hash[32];
  uint32_t now = 1000;

  explicit OtaRig(size_t size = 10000, uint32_t slot = kSlot) : ota(sink, OtaConfig{slot, 15000, 4096}), img(image(size)) {
    Sha256::hash(img.data(), img.size(), hash);
  }

  OtaReply control(const std::vector<uint8_t>& c, bool enc = true, bool bonded = true) {
    return ota.onControl(now, c.data(), c.size(), enc, bonded);
  }
  OtaReply begin(bool enc = true, bool bonded = true) {
    return control(beginCmd(static_cast<uint32_t>(img.size()), hash), enc, bonded);
  }
  OtaReply data(uint32_t offset, size_t n) {
    std::vector<uint8_t> c = dataCmd(offset, img.data() + offset, n);
    return ota.onData(now, c.data(), c.size());
  }
  OtaReply end() { return control({0x02}); }
  // Streams [from, img.size()) in chunks; returns the PROGRESS values seen.
  std::vector<uint32_t> stream(uint32_t from = 0, size_t chunk = 240) {
    std::vector<uint32_t> progress;
    for (uint32_t off = from; off < img.size(); off += chunk) {
      now += 5;
      OtaReply r = data(off, std::min(chunk, img.size() - off));
      if (r.send) {
        TEST_ASSERT_EQUAL(OtaStatus::Progress, r.code);
        progress.push_back(r.value);
      }
    }
    return progress;
  }
};

void assertReply(OtaStatus code, uint32_t value, const OtaReply& r) {
  TEST_ASSERT_TRUE(r.send);
  TEST_ASSERT_EQUAL_HEX8((uint8_t)code, (uint8_t)r.code);
  TEST_ASSERT_EQUAL_UINT32(value, r.value);
}

void test_ota_happy_path() {
  OtaRig r;
  assertReply(OtaStatus::Ready, kSlot, r.begin());
  TEST_ASSERT_TRUE(r.ota.receiving());
  TEST_ASSERT_EQUAL(1, r.sink.begins);
  TEST_ASSERT_EQUAL_UINT32(10000, r.sink.beginSize);
  std::vector<uint32_t> progress = r.stream();
  TEST_ASSERT_EQUAL(3, (int)progress.size());
  TEST_ASSERT_TRUE(progress[0] >= 4096 && progress[0] < 4096 + 240);
  TEST_ASSERT_TRUE(progress[1] >= 8192 && progress[1] < 8192 + 240);
  TEST_ASSERT_EQUAL_UINT32(10000, progress[2]);  // complete
  assertReply(OtaStatus::Ok, 10000, r.end());
  TEST_ASSERT_EQUAL(OtaState::Done, r.ota.state());
  TEST_ASSERT_EQUAL(1, r.sink.finishes);
  TEST_ASSERT_EQUAL(0, r.sink.aborts);
  TEST_ASSERT_TRUE(r.sink.data == r.img);
}

void test_ota_progress_exactly_on_boundary() {
  OtaRig r(8192);
  r.begin();
  std::vector<uint32_t> progress = r.stream(0, 4096);
  TEST_ASSERT_EQUAL(2, (int)progress.size());
  TEST_ASSERT_EQUAL_UINT32(4096, progress[0]);
  TEST_ASSERT_EQUAL_UINT32(8192, progress[1]);
  assertReply(OtaStatus::Ok, 8192, r.end());
}

void test_ota_size_equal_to_slot_is_accepted() {
  OtaRig r(64, 64);
  assertReply(OtaStatus::Ready, 64, r.begin());
}

void test_ota_begin_unencrypted_is_rejected() {
  OtaRig r;
  assertReply(OtaStatus::ErrNotBonded, 0, r.begin(false, true));
  assertReply(OtaStatus::ErrNotBonded, 0, r.begin(true, false));
  assertReply(OtaStatus::ErrNotBonded, 0, r.begin(false, false));
  TEST_ASSERT_EQUAL(0, r.sink.begins);
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
}

void test_ota_size_zero_or_oversize_is_rejected() {
  OtaRig r(100, 50);
  assertReply(OtaStatus::ErrSize, 50, r.begin());
  assertReply(OtaStatus::ErrSize, 50, r.control(beginCmd(0, r.hash)));
  TEST_ASSERT_EQUAL(0, r.sink.begins);
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
}

void test_ota_bad_offset_then_resume() {
  OtaRig r;
  r.begin();
  r.data(0, 1000);
  r.data(1000, 1000);
  // A packet went missing: the phone sent 3000 next.
  assertReply(OtaStatus::ErrBadOffset, 2000, r.data(3000, 1000));
  TEST_ASSERT_TRUE(r.ota.receiving());
  TEST_ASSERT_EQUAL_UINT32(2000, r.ota.received());
  // More stale packets in flight: reported once only.
  TEST_ASSERT_FALSE(r.data(4000, 1000).send);
  TEST_ASSERT_FALSE(r.data(5000, 1000).send);
  // The phone resumes from 2000.
  r.stream(2000, 500);
  assertReply(OtaStatus::Ok, 10000, r.end());
  TEST_ASSERT_TRUE(r.sink.data == r.img);
  TEST_ASSERT_EQUAL(0, r.sink.aborts);
}

void test_ota_bad_offset_reported_again_after_progress() {
  OtaRig r;
  r.begin();
  assertReply(OtaStatus::ErrBadOffset, 0, r.data(100, 10));
  r.data(0, 100);
  assertReply(OtaStatus::ErrBadOffset, 100, r.data(500, 10));
}

void test_ota_duplicate_data_is_bad_offset() {
  OtaRig r;
  r.begin();
  r.data(0, 1000);
  assertReply(OtaStatus::ErrBadOffset, 1000, r.data(0, 1000));
  TEST_ASSERT_EQUAL_UINT32(1000, r.ota.received());
  TEST_ASSERT_EQUAL(1000u, r.sink.data.size());  // nothing written twice
}

void test_ota_overflow_aborts() {
  OtaRig r(1000);
  r.begin();
  r.data(0, 900);
  std::vector<uint8_t> c = dataCmd(900, r.img.data(), 200);  // 100 bytes too many
  assertReply(OtaStatus::ErrOverflow, 900, r.ota.onData(r.now, c.data(), c.size()));
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
  TEST_ASSERT_EQUAL(900u, r.sink.data.size());  // the extra bytes never reached flash
}

void test_ota_bad_hash_aborts_without_finish() {
  OtaRig r;
  r.hash[7] ^= 0x01;
  r.begin();
  r.stream();
  assertReply(OtaStatus::ErrHash, 10000, r.end());
  TEST_ASSERT_EQUAL(0, r.sink.finishes);
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
}

void test_ota_corrupted_data_fails_hash() {
  OtaRig r;
  r.begin();
  r.data(0, 5000);
  r.img[6000] ^= 0xFF;  // the phone sends a different byte than it hashed
  r.stream(5000, 1000);
  assertReply(OtaStatus::ErrHash, 10000, r.end());
  TEST_ASSERT_EQUAL(0, r.sink.finishes);
}

void test_ota_end_before_all_data_reports_offset() {
  OtaRig r;
  r.begin();
  r.data(0, 6000);
  assertReply(OtaStatus::ErrBadOffset, 6000, r.end());
  TEST_ASSERT_TRUE(r.ota.receiving());
  TEST_ASSERT_EQUAL(0, r.sink.finishes);
  r.stream(6000, 1000);
  assertReply(OtaStatus::Ok, 10000, r.end());
}

void test_ota_inactivity_timeout() {
  OtaRig r;
  r.begin();
  r.data(0, 1000);
  const uint32_t last = r.now;
  TEST_ASSERT_FALSE(r.ota.tick(last + 14999).send);
  TEST_ASSERT_TRUE(r.ota.receiving());
  assertReply(OtaStatus::ErrTimeout, 1000, r.ota.tick(last + 15000));
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
  TEST_ASSERT_FALSE(r.ota.tick(last + 60000).send);  // only once
}

void test_ota_activity_resets_timeout() {
  OtaRig r;
  r.begin();
  for (uint32_t off = 0; off < 5000; off += 1000) {
    r.now += 10000;  // 10 s between packets: slow but alive
    r.data(off, 1000);
    TEST_ASSERT_FALSE(r.ota.tick(r.now + 14000).send);
  }
  TEST_ASSERT_TRUE(r.ota.receiving());
}

void test_ota_stale_data_does_not_reset_timeout() {
  OtaRig r;
  r.begin();
  const uint32_t start = r.now;
  r.ota.tick(start);  // the writer task ticks right after BEGIN: the clock starts
  for (int i = 0; i < 20; i++) {
    r.now += 1000;
    r.data(5000, 100);  // wrong offset, over and over
  }
  assertReply(OtaStatus::ErrTimeout, 0, r.ota.tick(start + 15000));
}

void test_ota_tick_idle_does_nothing() {
  OtaRig r;
  TEST_ASSERT_FALSE(r.ota.tick(1000000).send);
  TEST_ASSERT_EQUAL(0, r.sink.aborts);
}

void test_ota_timeout_starts_after_slow_erase() {
  OtaRig r;
  r.sink.clock = &r.now;
  r.sink.beginTakesMs = 20000;  // a slow erase of a big image
  assertReply(OtaStatus::Ready, kSlot, r.begin());
  // The writer task ticks right after BEGIN returns (READY is out now).
  TEST_ASSERT_FALSE(r.ota.tick(r.now).send);
  TEST_ASSERT_TRUE(r.ota.receiving());
  TEST_ASSERT_FALSE(r.ota.tick(r.now + 14999).send);
  assertReply(OtaStatus::ErrTimeout, 0, r.ota.tick(r.now + 15000));
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
}

void test_ota_disconnect_aborts() {
  OtaRig r;
  r.begin();
  r.data(0, 3000);
  r.ota.onDisconnect();
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
  TEST_ASSERT_EQUAL_UINT32(0, r.ota.received());
  r.ota.onDisconnect();  // idle: nothing more
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
}

void test_ota_second_begin_is_error_and_aborts() {
  OtaRig r;
  r.begin();
  r.data(0, 2000);
  assertReply(OtaStatus::ErrState, 2000, r.begin());
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
  TEST_ASSERT_EQUAL(1, r.sink.begins);
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
  // A clean retry works.
  assertReply(OtaStatus::Ready, kSlot, r.begin());
  r.stream();
  assertReply(OtaStatus::Ok, 10000, r.end());
}

void test_ota_abort_command() {
  OtaRig r;
  r.begin();
  r.data(0, 2000);
  assertReply(OtaStatus::Ready, kSlot, r.control({0x03}));
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
  // Data after the abort is refused.
  assertReply(OtaStatus::ErrState, 0, r.data(2000, 100));
}

void test_ota_abort_when_idle_is_harmless() {
  OtaRig r;
  assertReply(OtaStatus::Ready, kSlot, r.control({0x03}));
  TEST_ASSERT_EQUAL(0, r.sink.aborts);
}

void test_ota_after_ok_nothing_changes_the_image() {
  OtaRig r;
  r.begin();
  r.stream();
  r.end();
  assertReply(OtaStatus::ErrState, 10000, r.control({0x03}));
  assertReply(OtaStatus::ErrState, 10000, r.begin());
  r.ota.onDisconnect();
  TEST_ASSERT_EQUAL(0, r.sink.aborts);
  TEST_ASSERT_EQUAL(OtaState::Done, r.ota.state());
}

void test_ota_data_or_end_when_idle_is_state_error() {
  OtaRig r;
  assertReply(OtaStatus::ErrState, 0, r.data(0, 100));
  assertReply(OtaStatus::ErrState, 0, r.end());
  TEST_ASSERT_EQUAL(0, r.sink.aborts);
}

void test_ota_malformed_writes() {
  OtaRig r;
  assertReply(OtaStatus::ErrState, 0, r.control({0x01, 0x10, 0x00}));  // short BEGIN
  assertReply(OtaStatus::ErrState, 0, r.control({0x7F}));              // unknown opcode
  assertReply(OtaStatus::ErrState, 0, r.ota.onControl(0, nullptr, 0, true, true));  // empty write
  r.begin();
  const uint8_t shortData[3] = {0, 0, 0};
  assertReply(OtaStatus::ErrState, 0, r.ota.onData(r.now, shortData, 3));
  assertReply(OtaStatus::ErrState, 0, r.control({0x02, 0x00}));  // END with junk
  assertReply(OtaStatus::ErrState, 0, r.control({0x01, 0x10, 0x00}));  // short BEGIN mid-transfer
  TEST_ASSERT_TRUE(r.ota.receiving());  // malformed writes do not kill the transfer
  TEST_ASSERT_EQUAL(0, r.sink.aborts);
  r.data(0, 500);
  assertReply(OtaStatus::ErrState, 500, r.control({0x01}));  // a 1-byte BEGIN, still receiving
  TEST_ASSERT_TRUE(r.ota.receiving());
  TEST_ASSERT_EQUAL(0, r.sink.aborts);
  r.stream(500);
  assertReply(OtaStatus::Ok, 10000, r.end());
}

void test_ota_empty_payload_is_accepted_silently() {
  OtaRig r;
  r.begin();
  TEST_ASSERT_FALSE(r.data(0, 0).send);
  TEST_ASSERT_EQUAL_UINT32(0, r.ota.received());
  TEST_ASSERT_TRUE(r.ota.receiving());
}

void test_ota_sink_begin_failure() {
  OtaRig r;
  r.sink.failBegin = true;
  assertReply(OtaStatus::ErrFlash, 0, r.begin());
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
}

void test_ota_sink_write_failure_aborts() {
  OtaRig r;
  r.begin();
  r.data(0, 1000);
  r.sink.failWrite = true;
  assertReply(OtaStatus::ErrFlash, 1000, r.data(1000, 1000));
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
}

void test_ota_sink_finish_failure_aborts() {
  OtaRig r;
  r.sink.failFinish = true;
  r.begin();
  r.stream();
  assertReply(OtaStatus::ErrFlash, 10000, r.end());
  TEST_ASSERT_EQUAL(1, r.sink.finishes);
  TEST_ASSERT_EQUAL(1, r.sink.aborts);
  TEST_ASSERT_EQUAL(OtaState::Idle, r.ota.state());
}

void test_ota_busy_reply_and_status_encoding() {
  OtaRig r;
  r.begin();
  r.data(0, 1234);
  assertReply(OtaStatus::Busy, 1234, r.ota.busyReply());
  uint8_t buf[kOtaStatusSize];
  TEST_ASSERT_EQUAL(5u, encodeOtaStatus(r.ota.busyReply(), buf));
  const uint8_t expected[5] = {0x18, 0xD2, 0x04, 0x00, 0x00};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, buf, 5);
}

void test_ota_status_codes_match_protocol() {
  TEST_ASSERT_EQUAL_HEX8(0x00, (uint8_t)OtaStatus::Ready);
  TEST_ASSERT_EQUAL_HEX8(0x01, (uint8_t)OtaStatus::Progress);
  TEST_ASSERT_EQUAL_HEX8(0x02, (uint8_t)OtaStatus::Ok);
  TEST_ASSERT_EQUAL_HEX8(0x10, (uint8_t)OtaStatus::ErrNotBonded);
  TEST_ASSERT_EQUAL_HEX8(0x11, (uint8_t)OtaStatus::ErrSize);
  TEST_ASSERT_EQUAL_HEX8(0x12, (uint8_t)OtaStatus::ErrBadOffset);
  TEST_ASSERT_EQUAL_HEX8(0x13, (uint8_t)OtaStatus::ErrOverflow);
  TEST_ASSERT_EQUAL_HEX8(0x14, (uint8_t)OtaStatus::ErrHash);
  TEST_ASSERT_EQUAL_HEX8(0x15, (uint8_t)OtaStatus::ErrFlash);
  TEST_ASSERT_EQUAL_HEX8(0x16, (uint8_t)OtaStatus::ErrTimeout);
  TEST_ASSERT_EQUAL_HEX8(0x17, (uint8_t)OtaStatus::ErrState);
  TEST_ASSERT_EQUAL_HEX8(0x18, (uint8_t)OtaStatus::Busy);
  TEST_ASSERT_EQUAL(37u, kOtaBeginSize);
}

// ===================================================================== Pairing

void test_pairing_window() {
  TEST_ASSERT_TRUE(acceptNewBond(0, 3, 120000));
  TEST_ASSERT_TRUE(acceptNewBond(119999, 3, 120000));
  TEST_ASSERT_FALSE(acceptNewBond(120000, 3, 120000));
  TEST_ASSERT_FALSE(acceptNewBond(3600000, 1, 120000));
  TEST_ASSERT_TRUE(acceptNewBond(3600000, 0, 120000));  // no bonds yet: always
}

void test_pairing_verdict() {
  constexpr uint32_t kWin = 120000;
  // A paired phone reconnecting with its key: any time.
  TEST_ASSERT_EQUAL(PairingVerdict::AcceptKnown, judgePairing(3600000, kWin, 1, true, true));
  // Inside the window anything pairs, a known address with a new key too.
  TEST_ASSERT_EQUAL(PairingVerdict::AcceptNew, judgePairing(1000, kWin, 2, false, false));
  TEST_ASSERT_EQUAL(PairingVerdict::AcceptNew, judgePairing(119999, kWin, 0, true, false));
  // After the window: a stranger is rejected while any peer is known.
  TEST_ASSERT_EQUAL(PairingVerdict::Reject, judgePairing(kWin, kWin, 1, false, false));
  // A known address that paired again (new key) is rejected, even when it
  // was the only bond: claiming a paired phone's address is not enough.
  TEST_ASSERT_EQUAL(PairingVerdict::Reject, judgePairing(3600000, kWin, 0, true, false));
  TEST_ASSERT_EQUAL(PairingVerdict::Reject, judgePairing(3600000, kWin, 2, true, false));
  // A pad nobody ever paired with stays open.
  TEST_ASSERT_EQUAL(PairingVerdict::AcceptNew, judgePairing(3600000, kWin, 0, false, false));
}

}  // namespace

int main(int, char**) {
  UNITY_BEGIN();
  // TouchGrid
  RUN_TEST(test_calibrate_uses_median_per_channel);
  RUN_TEST(test_calibrate_even_count_averages_middle_pair);
  RUN_TEST(test_calibrate_with_no_frames_does_nothing);
  RUN_TEST(test_first_frame_is_baseline_without_calibration);
  RUN_TEST(test_delta_is_relative_to_each_baseline);
  RUN_TEST(test_raw_above_baseline_is_zero_delta);
  RUN_TEST(test_zero_baseline_channel_is_ignored);
  RUN_TEST(test_touch_down_needs_both_axes_and_debounce);
  RUN_TEST(test_single_noise_spike_is_not_a_touch);
  RUN_TEST(test_row_without_column_is_rejected);
  RUN_TEST(test_column_without_row_is_rejected);
  RUN_TEST(test_weak_touch_below_on_threshold_is_ignored);
  RUN_TEST(test_centroid_between_strips);
  RUN_TEST(test_centroid_weights_by_delta);
  RUN_TEST(test_centroid_ignores_channels_below_fraction);
  RUN_TEST(test_move_reports_new_positions);
  RUN_TEST(test_hysteresis_keeps_touch_between_thresholds);
  RUN_TEST(test_release_below_off_threshold_after_debounce);
  RUN_TEST(test_release_glitch_shorter_than_debounce_keeps_stroke);
  RUN_TEST(test_release_when_one_axis_drops);
  RUN_TEST(test_stuck_touch_is_cancelled_and_rebaselined);
  RUN_TEST(test_after_stuck_release_touches_work_again);
  RUN_TEST(test_single_axis_activation_rebaselines_after_stuck_time);
  RUN_TEST(test_baseline_tracks_slow_drift_while_idle);
  RUN_TEST(test_baseline_frozen_during_touch);
  RUN_TEST(test_baseline_not_learned_from_resting_axis);
  RUN_TEST(test_rebaseline_uses_last_frame);
  RUN_TEST(test_calibrate_during_touch_ends_stroke_silently);
  RUN_TEST(test_one_glitch_sample_does_not_snap_baseline);
  RUN_TEST(test_one_count_spike_at_low_counts_does_not_snap);
  RUN_TEST(test_snap_up_needs_a_run_and_takes_its_lowest_value);
  RUN_TEST(test_baseline_left_high_recovers_through_dead_band);
  RUN_TEST(test_dead_band_does_not_learn_a_resting_leg);
  RUN_TEST(test_all_channels_dropping_is_not_a_touch);
  RUN_TEST(test_palm_on_four_by_four_strips_is_not_a_touch);
  RUN_TEST(test_three_strips_per_axis_is_still_a_finger);
  RUN_TEST(test_palm_spreading_after_touch_down_cancels_stroke);
  RUN_TEST(test_stuck_cancel_reports_its_reason);
  RUN_TEST(test_orientation_flip_x);
  RUN_TEST(test_orientation_flip_y);
  RUN_TEST(test_orientation_swap_then_flip);
  // GestureClassifier
  RUN_TEST(test_tap);
  RUN_TEST(test_single_point_tap);
  RUN_TEST(test_too_short_is_none);
  RUN_TEST(test_long_stationary_hold_is_none);
  RUN_TEST(test_tap_that_moved_too_far_is_not_tap);
  RUN_TEST(test_swipe_right);
  RUN_TEST(test_swipe_left);
  RUN_TEST(test_swipe_up_is_toward_the_knee);
  RUN_TEST(test_swipe_down);
  RUN_TEST(test_short_swipe_is_not_a_swipe);
  RUN_TEST(test_diagonal_is_not_a_swipe);
  RUN_TEST(test_slow_swipe_is_scribble);
  RUN_TEST(test_wiggly_stroke_is_scribble);
  RUN_TEST(test_back_and_forth_is_not_a_swipe);
  RUN_TEST(test_short_noisy_stroke_is_none);
  RUN_TEST(test_handwriting_letter_is_scribble);
  RUN_TEST(test_result_only_once_per_stroke);
  RUN_TEST(test_end_without_stroke_is_none);
  RUN_TEST(test_cancel_drops_stroke);
  RUN_TEST(test_begin_restarts_unfinished_stroke);
  RUN_TEST(test_key_cooldown_suppresses_close_keys);
  RUN_TEST(test_key_cooldown_restarts_on_suppressed_gestures);
  RUN_TEST(test_cooldown_applies_across_gesture_types);
  RUN_TEST(test_scribble_does_not_start_cooldown);
  RUN_TEST(test_jittery_tap_is_tap);
  RUN_TEST(test_jittery_hold_is_none);
  RUN_TEST(test_max_excursion_is_farthest_point_from_start);
  RUN_TEST(test_dot_after_scribble_sends_no_key);
  RUN_TEST(test_straight_stroke_after_scribble_sends_no_key);
  RUN_TEST(test_tap_after_writing_pause_sends_key);
  RUN_TEST(test_writing_window_stays_open_while_writing);
  RUN_TEST(test_custom_config_thresholds);
  RUN_TEST(test_classify_pure_function);
  RUN_TEST(test_gesture_wire_codes_usages_and_names);
  // End to end
  RUN_TEST(test_end_to_end_swipe_right);
  RUN_TEST(test_end_to_end_swipe_up);
  RUN_TEST(test_end_to_end_flip_x_turns_right_into_left);
  RUN_TEST(test_end_to_end_tap);
  RUN_TEST(test_end_to_end_held_finger_sends_nothing);
  RUN_TEST(test_end_to_end_stuck_finger_sends_nothing);
  RUN_TEST(test_end_to_end_resting_leg_sends_nothing);
  // StrokeEncoder
  RUN_TEST(test_encoder_start_packet);
  RUN_TEST(test_encoder_full_points_packet);
  RUN_TEST(test_encoder_first_dt_is_from_t0);
  RUN_TEST(test_encoder_end_flushes_partial_then_end);
  RUN_TEST(test_encoder_end_after_exact_packet_is_end_only);
  RUN_TEST(test_encoder_packets_never_exceed_20_bytes);
  RUN_TEST(test_encoder_stroke_ids_count_and_wrap);
  RUN_TEST(test_encoder_inactive_ignores_points_and_end);
  RUN_TEST(test_encoder_begin_drops_unfinished_points);
  RUN_TEST(test_encoder_dt_clamps_and_backwards_time);
  RUN_TEST(test_encoder_quantize);
  // Sha256
  RUN_TEST(test_sha256_empty);
  RUN_TEST(test_sha256_abc);
  RUN_TEST(test_sha256_448_bits);
  RUN_TEST(test_sha256_896_bits);
  RUN_TEST(test_sha256_million_a_incremental);
  RUN_TEST(test_sha256_any_split_matches_one_shot);
  RUN_TEST(test_sha256_reusable_after_finish);
  // OtaSession
  RUN_TEST(test_ota_happy_path);
  RUN_TEST(test_ota_progress_exactly_on_boundary);
  RUN_TEST(test_ota_size_equal_to_slot_is_accepted);
  RUN_TEST(test_ota_begin_unencrypted_is_rejected);
  RUN_TEST(test_ota_size_zero_or_oversize_is_rejected);
  RUN_TEST(test_ota_bad_offset_then_resume);
  RUN_TEST(test_ota_bad_offset_reported_again_after_progress);
  RUN_TEST(test_ota_duplicate_data_is_bad_offset);
  RUN_TEST(test_ota_overflow_aborts);
  RUN_TEST(test_ota_bad_hash_aborts_without_finish);
  RUN_TEST(test_ota_corrupted_data_fails_hash);
  RUN_TEST(test_ota_end_before_all_data_reports_offset);
  RUN_TEST(test_ota_inactivity_timeout);
  RUN_TEST(test_ota_activity_resets_timeout);
  RUN_TEST(test_ota_stale_data_does_not_reset_timeout);
  RUN_TEST(test_ota_tick_idle_does_nothing);
  RUN_TEST(test_ota_timeout_starts_after_slow_erase);
  RUN_TEST(test_ota_disconnect_aborts);
  RUN_TEST(test_ota_second_begin_is_error_and_aborts);
  RUN_TEST(test_ota_abort_command);
  RUN_TEST(test_ota_abort_when_idle_is_harmless);
  RUN_TEST(test_ota_after_ok_nothing_changes_the_image);
  RUN_TEST(test_ota_data_or_end_when_idle_is_state_error);
  RUN_TEST(test_ota_malformed_writes);
  RUN_TEST(test_ota_empty_payload_is_accepted_silently);
  RUN_TEST(test_ota_sink_begin_failure);
  RUN_TEST(test_ota_sink_write_failure_aborts);
  RUN_TEST(test_ota_sink_finish_failure_aborts);
  RUN_TEST(test_ota_busy_reply_and_status_encoding);
  RUN_TEST(test_ota_status_codes_match_protocol);
  // Pairing
  RUN_TEST(test_pairing_window);
  RUN_TEST(test_pairing_verdict);
  return UNITY_END();
}
