"""Exercise the production sensor reader with deterministic host sensor adapters."""
import os
import pathlib
import re
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


class DoughProbeTest(unittest.TestCase):
    def test_sensor_sources_and_probe_failures(self):
        state = (ROOT / 'app_state.h').read_text()
        state = state[state.index('enum class ProofState'):state.index('\nProofState parseProofState')]
        reader = re.sub(r'^#include[^\n]*\n', '', (ROOT / 'sensor_reader.cpp').read_text(), flags=re.M)
        adapter = r'''
#include <cassert>
#include <cmath>
#include <cstdint>
#include <string>
using std::isfinite;
using String = std::string;
struct RiseEstimator {};
unsigned long now = 0;
unsigned long millis() { return now; }
void delay(unsigned long ms) { now += ms; }
constexpr uint8_t DOUGH_PROBE_PIN = 4;
float probeC = 26.0f, airC = 20.0f;
int requests = 0;
using DeviceAddress = uint8_t[8];
class OneWire { public: OneWire(uint8_t) {} };
class DallasTemperature {
public:
  DallasTemperature(OneWire*) {}
  void begin() {}
  bool getAddress(uint8_t* address, int) { address[0] = 0x28; return true; }
  void setResolution(int) {}
  void setWaitForConversion(bool wait) { assert(!wait); }
  void requestTemperatures() { ++requests; }
  float getTempCByIndex(int) { return probeC; }
};
struct VL53L0X_RangingMeasurementData_t { int RangeStatus = 0; int RangeMilliMeter = 200; };
int Wire;
constexpr int VL53L0X_I2C_ADDR = 41;
class Adafruit_VL53L0X {
public:
  enum { VL53L0X_SENSE_LONG_RANGE };
  bool begin(int, bool, int*, int) { return true; }
  void rangingTest(VL53L0X_RangingMeasurementData_t*, bool) {}
};
class Adafruit_SHT31 {
public:
  bool begin(int) { return true; }
  float readTemperature() { return airC; }
  float readHumidity() { return 50; }
};
'''
        program = adapter + state + '\nvoid updateProofStateFromRise(AppState&) {}\nvoid updateRiseEstimate(AppState&) {}\n' + reader
        # Also execute the production availability guard to cover probe-only operation and staleness.
        proof = (ROOT / 'proof_state.cpp').read_text()
        program += proof[proof.index('bool proofTemperatureAvailable('):proof.index('\nbool proofTemperatureRequiredAndMissing')]
        program += '\nfloat scalingTemperature(const AppState& state) { return state.scalingTemperatureF; }\n'
        program += proof[proof.index('float sourdoughJourneyTargetRisePercent('):proof.index('\n// The live, temperature-adjusted')]
        program += r'''
bool near(float a, float b) { return std::fabs(a - b) < 0.001f; }
int main() {
  AppState state;
  beginSensors(state);
  readSensors(state);
  assert(!state.doughProbeEnabled && requests == 0);
  assert(proofTemperatureAvailable(state) && near(state.temperatureF, 68));
  airC = 30;
  now += 2000;
  readSensors(state);
  assert(state.scalingTemperatureF > 68 && state.scalingTemperatureF < 69);

  setDoughProbeEnabled(state, true);
  assert(state.doughProbeEnabled && !state.hasTemperatureReading);
  assert(!proofTemperatureAvailable(state) && state.scalingTemperatureF == 0);
  readSensors(state);
  assert(!state.temperatureReadingValid); // Do not read the power-on value before conversion.
  now += 750;
  readSensors(state);
  assert(proofTemperatureAvailable(state) && near(state.temperatureF, 78.8f));
  assert(near(state.ambientTemperatureF, 86));
  assert(near(state.scalingTemperatureF, state.temperatureF));
  state.shtReady = false;
  probeC = 28;
  now += 2000;
  readSensors(state);
  assert(proofTemperatureAvailable(state) && near(state.scalingTemperatureF, 82.4f));

  for (float invalid : {-127.0f, 85.0f, 61.0f, -11.0f, float(NAN)}) {
    probeC = invalid;
    now += 2000;
    readSensors(state);
    assert(!proofTemperatureAvailable(state));
    assert(state.hasTemperatureReading && near(state.temperatureF, 82.4f));
  }
  probeC = 25;
  now += 2000;
  readSensors(state);
  assert(proofTemperatureAvailable(state) && near(state.temperatureF, 77));
  now += 15001;
  assert(!proofTemperatureAvailable(state));
  setDoughProbeEnabled(state, false);
  assert(!state.hasTemperatureReading && state.scalingTemperatureF == 0);
  state.shtReady = true;
  readSensors(state);
  assert(proofTemperatureAvailable(state) && near(state.temperatureF, 86));
  const int before = requests;
  readSensors(state);
  assert(requests == before);
  airC = NAN;
  readSensors(state);
  assert(!proofTemperatureAvailable(state));
  state.hasTemperatureReading = true;
  state.temperatureF = state.scalingTemperatureF = 71.4f;
  state.doughProbeEnabled = true;
  for (float reference : {30.0f, 50.0f, 90.0f}) {
    state.targetRisePercent = reference;
    assert(near(sourdoughJourneyTargetRisePercent(state), 68.0f));
  }
  state.scalingTemperatureF = 75;
  assert(near(sourdoughJourneyTargetRisePercent(state), 50));
  state.scalingTemperatureF = 64;
  assert(near(sourdoughJourneyTargetRisePercent(state), 100));
  state.scalingTemperatureF = 81;
  assert(near(sourdoughJourneyTargetRisePercent(state), 30));
  state.doughProbeEnabled = false;
  state.scalingTemperatureF = 75;
  state.targetRisePercent = 60;
  assert(near(sourdoughJourneyTargetRisePercent(state), 60));
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            cpp = pathlib.Path(tmp) / 'probe.cpp'
            binary = pathlib.Path(tmp) / 'probe'
            cpp.write_text(program)
            subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', str(cpp), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_browser_scripts_parse(self):
        scripts = re.findall(r'const char k\w+Js\[\] = R"rawliteral\((.*?)\)rawliteral";',
                             (ROOT / 'web_assets.h').read_text(), re.S)
        self.assertEqual(len(scripts), 2)
        for script in scripts:
            subprocess.run([os.environ.get('NODE', 'node'), '--check'], input=script, text=True, check=True)


if __name__ == '__main__':
    unittest.main()
