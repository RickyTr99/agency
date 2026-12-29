/**
 * @file        hid/wheel_pulse.h
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <algorithm>
#include <cstdint>

namespace rex::hid::detail {

/** Turns wheel notches into press and release phases long enough for a polling title to see each. */
class WheelPulses {
 public:
  static constexpr int kMaxQueued = 4;
  static constexpr int kPhaseReads = 2;
  static constexpr uint64_t kPressMs = 70;
  static constexpr uint64_t kReleaseMs = 50;
  /** Ends a phase nothing reads, before a title could take a press for a hold. */
  static constexpr uint64_t kMaxPhaseMs = 200;

  /** Takes wheel turns, positive away from the player. A turn the other way drops the queue. */
  void Scroll(float detents) {
    if (detents * remainder_ < 0.0f) {
      remainder_ = 0.0f;
    }
    remainder_ += detents;
    const int notches = static_cast<int>(remainder_);
    if (notches == 0) {
      return;
    }
    remainder_ -= static_cast<float>(notches);
    if (notches * queued_ < 0) {
      queued_ = 0;
    }
    queued_ = std::clamp(queued_ + notches, -kMaxQueued, kMaxQueued);
  }

  void Clear() { *this = WheelPulses{}; }

  /**
   * Advances for one read of the pad.
   *
   * @param now_ms A millisecond clock.
   * @param title_read Whether the title reads its state; only these reads count as seeing a phase.
   * @return The direction held, 1 for up, -1 for down, 0 for none.
   */
  int Read(uint64_t now_ms, bool title_read) {
    if (phase_ != Phase::kIdle) {
      const uint64_t age = now_ms - since_ms_;
      const uint64_t wanted = phase_ == Phase::kPressed ? kPressMs : kReleaseMs;
      if ((reads_ >= kPhaseReads && age >= wanted) || age >= kMaxPhaseMs) {
        Enter(phase_ == Phase::kPressed ? Phase::kReleased : Phase::kIdle, now_ms);
      }
    }
    if (phase_ == Phase::kIdle && queued_ != 0) {
      direction_ = queued_ > 0 ? 1 : -1;
      queued_ -= direction_;
      Enter(Phase::kPressed, now_ms);
    }
    if (title_read) {
      ++reads_;
    }
    return phase_ == Phase::kPressed ? direction_ : 0;
  }

 private:
  enum class Phase : uint8_t { kIdle, kPressed, kReleased };

  void Enter(Phase phase, uint64_t now_ms) {
    phase_ = phase;
    since_ms_ = now_ms;
    reads_ = 0;
  }

  Phase phase_ = Phase::kIdle;
  uint64_t since_ms_ = 0;
  int reads_ = 0;
  int queued_ = 0;
  int direction_ = 0;
  float remainder_ = 0.0f;
};

}  // namespace rex::hid::detail
