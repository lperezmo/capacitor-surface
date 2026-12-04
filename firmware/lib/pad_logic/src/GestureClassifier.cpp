#include "GestureClassifier.h"

#include <cmath>

namespace pad {

Gesture classify(const StrokeStats& s, const GestureConfig& cfg) {
  if (s.points == 0 || s.durationMs < cfg.minStrokeMs) return Gesture::None;

  if (s.durationMs < cfg.tapMaxMs && s.maxExcursion < cfg.tapMaxMove) return Gesture::Tap;

  const float ax = std::fabs(s.dx);
  const float ay = std::fabs(s.dy);
  const float dominant = ax >= ay ? ax : ay;
  const float minor = ax >= ay ? ay : ax;
  const float displacement = std::sqrt(s.dx * s.dx + s.dy * s.dy);
  const bool straightEnough = minor <= 0 || dominant / minor > cfg.swipeMinRatio;
  if (dominant > cfg.swipeMinDisplacement && straightEnough && s.durationMs < cfg.swipeMaxMs &&
      displacement > 0 && s.path / displacement < cfg.swipeMaxPathRatio) {
    if (ax >= ay) return s.dx > 0 ? Gesture::SwipeRight : Gesture::SwipeLeft;
    return s.dy > 0 ? Gesture::SwipeDown : Gesture::SwipeUp;
  }

  if (s.maxExcursion < cfg.holdMaxMove) return Gesture::None;
  if (s.path >= cfg.scribbleMinPath) return Gesture::Scribble;
  return Gesture::None;
}

bool isKeyGesture(Gesture g) {
  switch (g) {
    case Gesture::Tap:
    case Gesture::SwipeRight:
    case Gesture::SwipeLeft:
    case Gesture::SwipeUp:
    case Gesture::SwipeDown:
      return true;
    default:
      return false;
  }
}

uint16_t consumerUsage(Gesture g) {
  switch (g) {
    case Gesture::Tap:
      return 0xCD;
    case Gesture::SwipeRight:
      return 0xB5;
    case Gesture::SwipeLeft:
      return 0xB6;
    case Gesture::SwipeUp:
      return 0xE9;
    case Gesture::SwipeDown:
      return 0xEA;
    default:
      return 0;
  }
}

const char* gestureName(Gesture g) {
  switch (g) {
    case Gesture::None:
      return "none";
    case Gesture::Tap:
      return "tap";
    case Gesture::SwipeRight:
      return "right";
    case Gesture::SwipeLeft:
      return "left";
    case Gesture::SwipeUp:
      return "up";
    case Gesture::SwipeDown:
      return "down";
    case Gesture::Scribble:
      return "scribble";
  }
  return "none";
}

GestureClassifier::GestureClassifier(const GestureConfig& cfg) : cfg_(cfg) {}

void GestureClassifier::begin(const StrokePoint& p) {
  stats_ = StrokeStats();
  stats_.first = p;
  stats_.last = p;
  stats_.points = 1;
  active_ = true;
}

void GestureClassifier::add(const StrokePoint& p) {
  if (!active_) return;
  const float ddx = p.x - stats_.last.x;
  const float ddy = p.y - stats_.last.y;
  stats_.path += std::sqrt(ddx * ddx + ddy * ddy);
  const float ex = p.x - stats_.first.x;
  const float ey = p.y - stats_.first.y;
  const float excursion = std::sqrt(ex * ex + ey * ey);
  if (excursion > stats_.maxExcursion) stats_.maxExcursion = excursion;
  stats_.last = p;
  stats_.points++;
}

GestureResult GestureClassifier::end(uint32_t liftMs) {
  GestureResult r;
  if (!active_) return r;
  active_ = false;
  stats_.durationMs = liftMs - stats_.first.tMs;
  stats_.dx = stats_.last.x - stats_.first.x;
  stats_.dy = stats_.last.y - stats_.first.y;
  r.gesture = classify(stats_, cfg_);
  if (isKeyGesture(r.gesture)) {
    r.sendKey = !(haveKey_ && liftMs - lastKeyMs_ < cfg_.keyCooldownMs);
    haveKey_ = true;
    lastKeyMs_ = liftMs;
  }
  // Writing window: this stroke started soon enough after the previous one
  // while writing, so it is part of the handwriting.
  const bool inWindow =
      writing_ && cfg_.writingHoldMs > 0 && stats_.first.tMs - lastStrokeEndMs_ < cfg_.writingHoldMs;
  if (inWindow && r.sendKey) {
    r.sendKey = false;
    r.writing = true;
  }
  writing_ = cfg_.writingHoldMs > 0 && (inWindow || r.gesture == Gesture::Scribble);
  lastStrokeEndMs_ = liftMs;
  return r;
}

void GestureClassifier::cancel() { active_ = false; }

}  // namespace pad
