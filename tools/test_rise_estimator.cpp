#include "../rise_estimator.h"
#include <assert.h>
#include <stdio.h>

static void feed(RiseEstimator& estimator, uint32_t start, int minutes,
                 float rate, float offset = 0) {
  for (int tick = 0; tick <= minutes * 2; ++tick)
    estimator.record(start + uint32_t(tick) * 30000, offset + tick * rate / 2);
}

int main() {
  RiseEstimator e;
  assert(e.remainingSeconds(0, 0, 50) < 0);
  feed(e, 0, 29, 1);
  assert(e.remainingSeconds(1740000, 29, 50) < 0);
  e.reset();
  feed(e, 0, 30, 0.05f);
  assert(e.remainingSeconds(1800000, 1.5f, 50) < 0);
  e.reset();
  feed(e, 0, 30, 0);
  assert(e.remainingSeconds(1800000, 0, 50) < 0);

  // Five points in 30 minutes, with 20 to go: two hours.
  e.reset();
  feed(e, 0, 30, 1.0f / 6, 25);
  assert(fabsf(e.remainingSeconds(1800000, 30, 50) - 7200) < 1);
  assert(fabsf(e.remainingSeconds(1800000, 30, 40) - 3600) < 1);
  assert(e.remainingSeconds(1800000, 30, 29) == 0);
  assert(e.remainingSeconds(1900000, 30, 50) < 0);
  assert(e.remainingSeconds(1800000, 30, NAN) < 0);

  // The minimum accepted rate is two percentage points per 30 minutes.
  e.reset();
  feed(e, 0, 30, 1.0f / 15);
  assert(fabsf(e.remainingSeconds(1800000, 2, 4) - 1800) < 1);

  // Sensor ticks may miss exact sample boundaries.
  e.reset();
  for (uint32_t at = 0; at <= 1840000; at += 32000)
    e.record(at, at / 600000.0f);
  assert(fabsf(e.remainingSeconds(1824000, 3.04f, 6.08f) - 1824) < 1);

  // A recent plateau suppresses even a strong earlier rise.
  e.reset();
  feed(e, 0, 20, 0.5f);
  for (int tick = 41; tick <= 60; ++tick) e.record(tick * 30000, 10);
  assert(e.remainingSeconds(1800000, 10, 50) < 0);

  // Long runs wrap the buffer; millis rollover remains safe.
  e.reset();
  const uint32_t start = UINT32_MAX - 600000;
  feed(e, start, 180, 0.1f);
  assert(fabsf(e.remainingSeconds(start + uint32_t(10800000), 18, 30) - 7200) < 1);

  // Gaps, rebaselines and resets need a fresh full window.
  e.record(start + uint32_t(11000000), 18);
  assert(e.remainingSeconds(start + uint32_t(11000000), 18, 30) < 0);
  e.reset();
  feed(e, 0, 30, 0.1f);
  e.record(1830000, 0);
  assert(e.remainingSeconds(1830000, 0, 30) < 0);
  e.reset();
  assert(e.remainingSeconds(1830000, 0, 30) < 0);
  puts("Rise estimator tests passed");
}
