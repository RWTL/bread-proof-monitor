#pragma once

#include <stdint.h>
#include <math.h>

// RAM-only history: never extrapolate across handling, pauses, or a reboot.
class RiseEstimator {
 public:
  void reset() { count_ = 0; next_ = 0; }

  void record(uint32_t now, float rise) {
    if (!isfinite(rise)) { reset(); return; }
    if (count_) {
      const Sample& last = samples_[(next_ + kCapacity - 1) % kCapacity];
      const uint32_t gap = now - last.at;
      if (gap > 90000 || rise < last.rise) reset();
      else if (gap < 30000) return;
    }
    samples_[next_] = {now, rise};
    next_ = (next_ + 1) % kCapacity;
    if (count_ < kCapacity) ++count_;
  }

  // Negative means there isn't a useful estimate yet. Use actual sample age,
  // since sensor ticks don't fall on exact 30-second boundaries.
  float remainingSeconds(uint32_t now, float rise, float target) const {
    if (!count_ || !isfinite(rise) || !isfinite(target)) return -1;
    if (now - samples_[(next_ + kCapacity - 1) % kCapacity].at > 90000) return -1;
    const Sample* full = anchor(now, 30UL * 60000);
    const Sample* recent = anchor(now, 10UL * 60000);
    if (!full || !recent) return -1;
    const float gain = rise - full->rise;
    if (gain < 2.0f || rise - recent->rise < 0.5f) return -1;
    if (target <= rise) return 0;
    return (target - rise) * ((now - full->at) / 1000.0f) / gain;
  }

 private:
  struct Sample { uint32_t at; float rise; };
  static constexpr uint8_t kCapacity = 64;
  Sample samples_[kCapacity] = {};
  uint8_t count_ = 0;
  uint8_t next_ = 0;

  const Sample* anchor(uint32_t now, uint32_t window) const {
    for (uint8_t i = 0; i < count_; ++i) {
      const Sample& sample = samples_[(next_ + kCapacity - 1 - i) % kCapacity];
      const uint32_t age = now - sample.at;
      if (age >= window) return age <= window + 90000 ? &sample : nullptr;
    }
    return nullptr;
  }
};
