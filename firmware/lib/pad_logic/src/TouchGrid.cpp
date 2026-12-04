#include "TouchGrid.h"

#include <algorithm>

namespace pad {

TouchGrid::TouchGrid(const TouchConfig& cfg) : cfg_(cfg) {
  if (cfg_.downSamples == 0) cfg_.downSamples = 1;
  if (cfg_.upSamples == 0) cfg_.upSamples = 1;
  if (cfg_.snapSamples == 0) cfg_.snapSamples = 1;
  if (cfg_.maxActivePerAxis == 0) cfg_.maxActivePerAxis = 1;
}

void TouchGrid::resetSnap() {
  for (size_t i = 0; i < kChannels; i++) snapCount_[i] = 0;
}

void TouchGrid::setBaseline(const RawFrame& raw) {
  for (size_t i = 0; i < kChannels; i++) base_[i] = static_cast<float>(raw.ch[i]);
  calibrated_ = true;
  resetSnap();
}

void TouchGrid::endStrokeSilently() {
  touching_ = false;
  onCount_ = 0;
  offCount_ = 0;
  wideCount_ = 0;
  active_ = false;
}

void TouchGrid::calibrate(const RawFrame* frames, size_t n) {
  if (frames == nullptr || n == 0) return;
  if (n > kMaxCalibrationFrames) n = kMaxCalibrationFrames;
  uint32_t column[kMaxCalibrationFrames];
  for (size_t c = 0; c < kChannels; c++) {
    for (size_t i = 0; i < n; i++) column[i] = frames[i].ch[c];
    std::sort(column, column + n);
    // Mean of the two middle values for an even count.
    base_[c] = (n % 2) ? static_cast<float>(column[n / 2])
                       : (static_cast<float>(column[n / 2 - 1]) + static_cast<float>(column[n / 2])) / 2.0f;
  }
  calibrated_ = true;
  resetSnap();
  last_ = frames[n - 1];
  endStrokeSilently();
}

void TouchGrid::rebaseline() {
  setBaseline(last_);
  endStrokeSilently();
}

void TouchGrid::computeDeltas(const RawFrame& raw) {
  rowMax_ = 0;
  colMax_ = 0;
  rowActive_ = 0;
  colActive_ = 0;
  for (size_t i = 0; i < kChannels; i++) {
    const float b = base_[i];
    const float r = static_cast<float>(raw.ch[i]);
    float d = 0;
    if (b > 0 && r < b) d = (b - r) / b;
    delta_[i] = d;
    const bool on = d >= cfg_.onThreshold;
    if (i < kRows) {
      rowMax_ = std::max(rowMax_, d);
      rowActive_ += on;
    } else {
      colMax_ = std::max(colMax_, d);
      colActive_ += on;
    }
  }
}

namespace {

// Weighted centroid of n channels starting at d, normalised to 0..1.
float centroid(const float* d, size_t n, float axisMax, float fraction) {
  const float floorValue = axisMax * fraction;
  float sum = 0, weighted = 0;
  for (size_t i = 0; i < n; i++) {
    if (d[i] >= floorValue && d[i] > 0) {
      sum += d[i];
      weighted += d[i] * static_cast<float>(i);
    }
  }
  if (sum <= 0 || n < 2) return 0.5f;
  return (weighted / sum) / static_cast<float>(n - 1);
}

}  // namespace

StrokePoint TouchGrid::position(uint32_t tMs) const {
  float x = centroid(delta_ + kRows, kCols, colMax_, cfg_.centroidFraction);
  float y = centroid(delta_, kRows, rowMax_, cfg_.centroidFraction);
  const Orientation& o = cfg_.orientation;
  if (o.swapXY) std::swap(x, y);
  if (o.flipX) x = 1.0f - x;
  if (o.flipY) y = 1.0f - y;
  StrokePoint p;
  p.tMs = tMs;
  p.x = std::min(1.0f, std::max(0.0f, x));
  p.y = std::min(1.0f, std::max(0.0f, y));
  return p;
}

TouchFrame TouchGrid::update(uint32_t nowMs, const RawFrame& raw) {
  if (!calibrated_) setBaseline(raw);
  last_ = raw;
  computeDeltas(raw);

  TouchFrame out;
  const bool bothOn = rowMax_ >= cfg_.onThreshold && colMax_ >= cfg_.onThreshold;
  const bool eitherOff = rowMax_ < cfg_.offThreshold || colMax_ < cfg_.offThreshold;
  // More strips than a fingertip covers: a palm, a leg or a common-mode
  // shift of the whole pad.
  const bool wide = rowActive_ > cfg_.maxActivePerAxis || colActive_ > cfg_.maxActivePerAxis;

  if (touching_) {
    if (nowMs - touchStartMs_ >= cfg_.stuckMs) {
      out.event = TouchEvent::Cancel;
      out.cancelReason = CancelReason::Stuck;
      out.point = lastPoint_;
      out.point.tMs = nowMs;
      stuckCount_++;
      setBaseline(raw);
      computeDeltas(raw);
      endStrokeSilently();
      out.touching = false;
      return out;
    }
    if (wide) {
      wideCount_++;
      if (wideCount_ >= cfg_.downSamples) {
        out.event = TouchEvent::Cancel;
        out.cancelReason = CancelReason::WideContact;
        out.point = lastPoint_;
        out.point.tMs = nowMs;
        endStrokeSilently();
        // Whatever covers the pad is watched by the stuck guard below from
        // now on, like any other activity that is not a finger.
        active_ = true;
        activeSinceMs_ = nowMs;
        out.touching = false;
        return out;
      }
    } else {
      wideCount_ = 0;
    }
    if (eitherOff) {
      if (offCount_ == 0) offSinceMs_ = nowMs;
      offCount_++;
      if (offCount_ >= cfg_.upSamples) {
        touching_ = false;
        offCount_ = 0;
        onCount_ = 0;
        wideCount_ = 0;
        out.event = TouchEvent::Up;
        out.point = lastPoint_;
        out.point.tMs = offSinceMs_;
      }
    } else {
      offCount_ = 0;
      if (!wide) lastPoint_ = position(nowMs);
      out.event = TouchEvent::Move;
      out.point = lastPoint_;
      out.point.tMs = nowMs;
    }
    out.touching = touching_;
    return out;
  }

  // Not touching.
  if (bothOn && !wide) {
    if (onCount_ == 0) onSinceMs_ = nowMs;
    onCount_++;
    if (onCount_ >= cfg_.downSamples) {
      touching_ = true;
      onCount_ = 0;
      offCount_ = 0;
      wideCount_ = 0;
      active_ = false;
      touchStartMs_ = onSinceMs_;
      lastPoint_ = position(onSinceMs_);
      out.event = TouchEvent::Down;
      out.point = lastPoint_;
      out.touching = true;
      return out;
    }
  } else {
    onCount_ = 0;
  }

  // Single-axis, wide or still debouncing activity: watch it for the stuck
  // guard.
  const bool anyOn = rowMax_ >= cfg_.onThreshold || colMax_ >= cfg_.onThreshold;
  if (anyOn) {
    if (!active_) {
      active_ = true;
      activeSinceMs_ = nowMs;
    } else if (nowMs - activeSinceMs_ >= cfg_.stuckMs) {
      stuckCount_++;
      setBaseline(raw);
      computeDeltas(raw);
      endStrokeSilently();
      return out;
    }
  } else {
    active_ = false;
  }

  // Never mid-debounce: a starting touch is not drift.
  if (onCount_ == 0) {
    trackBaseline(raw);
  } else {
    resetSnap();
  }
  return out;
}

void TouchGrid::trackBaseline(const RawFrame& raw) {
  for (size_t i = 0; i < kChannels; i++) {
    const float r = static_cast<float>(raw.ch[i]);
    if (r > base_[i] * (1.0f + cfg_.offThreshold)) {
      // Clearly above the baseline: it was learned with something on the
      // pad. Snap up once the reading has stayed there for snapSamples,
      // to the lowest value seen, so one noise sample changes nothing.
      if (snapCount_[i] == 0 || r < snapMin_[i]) snapMin_[i] = r;
      if (snapCount_[i] < 255) snapCount_[i]++;
      if (snapCount_[i] >= cfg_.snapSamples) {
        base_[i] = snapMin_[i];
        snapCount_[i] = 0;
      }
      continue;
    }
    snapCount_[i] = 0;
    // Quiet channels always follow. Dead-band channels (between off and
    // on) follow only while nothing is on, so a baseline left too high
    // recovers and a finger or a resting leg is never learned.
    const bool quiet = delta_[i] < cfg_.offThreshold;
    const bool deadBand = !active_ && delta_[i] < cfg_.onThreshold;
    if (quiet || deadBand) base_[i] += cfg_.baselineAlpha * (r - base_[i]);
  }
}

}  // namespace pad
