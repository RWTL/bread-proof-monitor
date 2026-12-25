#include "sensor_reader.h"

#include <DallasTemperature.h>
#include <OneWire.h>
#include <Adafruit_SHT31.h>
#include <Adafruit_VL53L0X.h>

#include "proof_state.h"

namespace {
OneWire gProbeWire(DOUGH_PROBE_PIN);
DallasTemperature gProbe(&gProbeWire);
bool gProbeConversionPending = false;
unsigned long gProbeRequestedAt = 0;

void requestProbeConversion() {
  // Re-discover after a disconnect so a probe can be attached without restarting.
  gProbe.begin();
  gProbe.setResolution(12);
  gProbe.setWaitForConversion(false);
  gProbe.requestTemperatures();
  gProbeRequestedAt = millis();
  gProbeConversionPending = true;
}

void readDoughProbe(AppState& state) {
  state.doughProbeReadingValid = false;
  if (!state.doughProbeEnabled) return;
  if (!gProbeConversionPending) {
    requestProbeConversion();
    return;
  }
  if (millis() - gProbeRequestedAt < 750) return;
  const float tempC = gProbe.getTempCByIndex(0);
  // Reject disconnect/CRC errors, power-on 85C, and values outside proofing use.
  state.doughProbeReadingValid = isfinite(tempC) && tempC >= -10.0f && tempC <= 60.0f;
  if (state.doughProbeReadingValid) state.doughTemperatureF = tempC * 9.0f / 5.0f + 32.0f;
  requestProbeConversion();
}

Adafruit_VL53L0X gLox;
Adafruit_SHT31 gSht31 = Adafruit_SHT31();
// Per-tick blend for AppState::scalingTemperatureF. Ticks run every few seconds, so 1/1350 gives
// a time constant of roughly 45-60 minutes: the dough's own temperature lags the air around it,
// and a bulk that gains a few points an hour shouldn't have its targets chase every air wobble.
constexpr float kScalingTempAlpha = 1.0f / 1350.0f;

float readDistanceMm() {
  VL53L0X_RangingMeasurementData_t measure;
  gLox.rangingTest(&measure, false);
  // Per this library's own vl53l0x_api_strings.cpp: 0 = Range Valid, and every other code is a
  // named failure (1 Sigma, 2 Signal, 3 Min Range, 4 Phase, 5 Hardware). Only 4 (out of range)
  // was excluded before, which let the other four failure modes' garbage data through as long
  // as it happened to fall in a plausible-looking distance range.
  if (measure.RangeStatus == 0) return measure.RangeMilliMeter;
  return -1.0f;
}

bool shouldReadDistance(const AppState& state) {
  return state.loxReady &&
         state.proofState != ProofState::Paused &&
         state.proofState != ProofState::Finished &&
         millis() > state.resumeIgnoreUntil;
}

bool readValidDistanceSample(float& distanceMm) {
  const float distance = readDistanceMm();
  if (distance > 10.0f && distance < 2000.0f) {
    distanceMm = distance;
    return true;
  }

  return false;
}

float medianDistance(float* values, uint8_t count) {
  for (uint8_t index = 1; index < count; ++index) {
    const float value = values[index];
    int8_t insertIndex = index - 1;
    while (insertIndex >= 0 && values[insertIndex] > value) {
      values[insertIndex + 1] = values[insertIndex];
      --insertIndex;
    }
    values[insertIndex + 1] = value;
  }

  return values[count / 2];
}

// Shared by every distance read, live tick or one-shot capture, so the two paths can't drift
// apart in reliability again: a dough surface is a harder target for this sensor than an empty
// container wall (uneven, inconsistent reflectivity), and 5 samples with retries rejects a bad
// read far more reliably than a quick, no-retry 3-sample pass would.
constexpr uint8_t kSamplesNeeded = 5;
constexpr uint8_t kMaxAttempts = 10;
constexpr unsigned long kSampleDelayMs = 35;
// Five valid samples aren't necessarily five *agreeing* samples - a surface still moving can
// produce a "successful" median that doesn't reflect anything real. This is a gross-instability
// check, not a noise filter: at this rig's ~235mm standoff the sensor's own jitter measured up
// to ~11mm across a batch on a perfectly still surface, so anything tighter rejects good reads.
constexpr float kMaxStableSpreadMm = 15.0f;

bool readMedianDistanceMm(float& distanceMm) {
  float samples[kSamplesNeeded] = {};
  uint8_t count = 0;

  for (uint8_t attempt = 0; attempt < kMaxAttempts && count < kSamplesNeeded; ++attempt) {
    float sample = 0.0f;
    if (readValidDistanceSample(sample)) {
      samples[count++] = sample;
    }
    delay(kSampleDelayMs);
  }

  if (count < kSamplesNeeded) return false;

  float minSample = samples[0];
  float maxSample = samples[0];
  for (uint8_t i = 1; i < count; ++i) {
    if (samples[i] < minSample) minSample = samples[i];
    if (samples[i] > maxSample) maxSample = samples[i];
  }
  if (maxSample - minSample > kMaxStableSpreadMm) return false;

  distanceMm = medianDistance(samples, count);
  return true;
}
}  // namespace

bool doughProbeConnected() {
  gProbe.begin();
  DeviceAddress address;
  return gProbe.getAddress(address, 0) && address[0] == 0x28;
}

void beginSensors(AppState& state) {
  // Long-range mode: at this rig's standoff (~130-240mm to the dough) the default profile
  // returned every single reading as RangeStatus 2 (Signal Fail, return too weak), which the
  // strict status check below correctly rejects. Long-range mode gets valid status-0 reads.
  state.loxReady = gLox.begin(VL53L0X_I2C_ADDR, true, &Wire, Adafruit_VL53L0X::VL53L0X_SENSE_LONG_RANGE);
  state.shtReady = gSht31.begin(0x44);
  if (state.doughProbeEnabled) requestProbeConversion();
}

void readSensors(AppState& state) {
  if (shouldReadDistance(state)) {
    float distance = 0.0f;
    if (readMedianDistanceMm(distance)) {
      state.lastValidDistanceAtMillis = millis();
      state.lastRawDistanceMm = distance;
      if (state.smoothedDistanceMm == 0.0f) {
        state.smoothedDistanceMm = distance;
      } else {
        state.smoothedDistanceMm = (state.smoothedDistanceMm * 0.85f) + (distance * 0.15f);
      }
    }
  }

  state.ambientTemperatureReadingValid = false;
  if (state.shtReady) {
    const float tempC = gSht31.readTemperature();
    const float humidity = gSht31.readHumidity();
    state.ambientTemperatureReadingValid = isfinite(tempC);
    if (state.ambientTemperatureReadingValid) state.ambientTemperatureF = tempC * 9.0f / 5.0f + 32.0f;
    if (isfinite(humidity)) state.humidityPercent = humidity;
  }
  readDoughProbe(state);
  state.temperatureReadingValid = state.doughProbeEnabled
      ? state.doughProbeReadingValid : state.ambientTemperatureReadingValid;
  if (state.temperatureReadingValid) {
    state.hasTemperatureReading = true;
    state.lastValidTemperatureAtMillis = millis();
    state.temperatureF = state.doughProbeEnabled ? state.doughTemperatureF : state.ambientTemperatureF;
    if (state.doughProbeEnabled || state.scalingTemperatureF <= 0.0f) {
      state.scalingTemperatureF = state.temperatureF;
    } else {
      state.scalingTemperatureF += (state.temperatureF - state.scalingTemperatureF) * kScalingTempAlpha;
    }
  }

  updateProofStateFromRise(state);
  updateRiseEstimate(state);
}

bool captureStableDistanceMm(AppState& state, float& distanceMm) {
  if (!state.loxReady) return false;
  if (!readMedianDistanceMm(distanceMm)) return false;

  state.smoothedDistanceMm = distanceMm;
  state.lastRawDistanceMm = distanceMm;
  state.lastValidDistanceAtMillis = millis();
  return true;
}

void setDoughProbeEnabled(AppState& state, bool enabled) {
  if (state.doughProbeEnabled == enabled) return;
  state.doughProbeEnabled = enabled;
  // Never carry air estimates into dough mode, or dough readings into air mode.
  state.hasTemperatureReading = false;
  state.temperatureReadingValid = false;
  state.doughProbeReadingValid = false;
  state.temperatureF = 0.0f;
  state.scalingTemperatureF = 0.0f;
  state.lastValidTemperatureAtMillis = 0;
  gProbeConversionPending = false;
  if (enabled) requestProbeConversion();
}
