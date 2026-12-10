// Load cell test with the HX711_ADC library (Olav Kallhovd, 1.2.12).
// HX711: SCK = GPIO52, DT (DOUT) = GPIO50, load cell on channel A (A+/A-, gain 128).
//
// Prints raw ADC average, tared value (raw counts until calibrated) and the noise of the
// last second. Serial commands:
//   t          tare
//   c<grams>   calibrate with a known mass on the cell, e.g. "c500"
//   f<factor>  set calibration factor directly
#include <HX711_ADC.h>

const int HX_DT = 50;
const int HX_SCK = 52;

HX711_ADC lc(HX_DT, HX_SCK);
float calFactor = 1.0f;  // counts per gram; 1.0 = raw counts

void setup() {
  Serial.begin(115200);
  for (uint32_t t = millis(); !Serial && millis() - t < 5000;) delay(10);
  delay(200);
  Serial.println("\n=== LoadCellADC: HX711_ADC on DT=50 SCK=52, channel A x128 ===");

  lc.begin(128);            // gain 128 = channel A
  lc.start(2000, true);     // 2 s settling, then tare
  if (lc.getTareTimeoutFlag() || lc.getSignalTimeoutFlag()) {
    Serial.println("ERROR: HX711 not responding - check wiring/power");
  }
  lc.setCalFactor(calFactor);
  Serial.printf("tare offset: %ld\n", lc.getTareOffset());
  Serial.println("commands: t = tare, c<grams> = calibrate with known mass, f<factor> = set factor");
}

void handleSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd == "t") {
    lc.tareNoDelay();
    Serial.println("taring...");
  } else if (cmd.startsWith("c")) {
    float grams = cmd.substring(1).toFloat();
    if (grams <= 0) { Serial.println("usage: c<grams>, e.g. c500"); return; }
    lc.refreshDataSet();                                 // fresh average with the mass on
    calFactor = lc.getNewCalibration(grams);
    Serial.printf("calibration factor = %.4f counts/g\n", calFactor);
  } else if (cmd.startsWith("f")) {
    calFactor = cmd.substring(1).toFloat();
    if (calFactor == 0) calFactor = 1.0f;
    lc.setCalFactor(calFactor);
    Serial.printf("calibration factor set to %.4f\n", calFactor);
  }
}

void loop() {
  static uint32_t lastPrint = 0, samples = 0;
  static float mn = 1e30f, mx = -1e30f;

  if (lc.update()) {
    samples++;
    float v = lc.getData();
    mn = min(mn, v);
    mx = max(mx, v);
  }
  if (lc.getTareStatus()) Serial.printf("tare done, offset %ld\n", lc.getTareOffset());

  if (millis() - lastPrint >= 1000 && samples) {
    lastPrint = millis();
    long raw = (long)(lc.getData() * calFactor) + lc.getTareOffset();
    Serial.printf("value=%10.2f %s  raw=%9ld  p-p=%.2f  sps=%lu\n", lc.getData(),
                  calFactor == 1.0f ? "cnt" : "g  ", raw, mx - mn, (unsigned long)samples);
    samples = 0;
    mn = 1e30f;
    mx = -1e30f;
  }
  handleSerial();
}
