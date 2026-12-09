// Load cell -> Arduino Serial Plotter (Tools > Serial Plotter, 115200 baud).
// HX711: SCK = GPIO52, DT (DOUT) = GPIO50, load cell on channel A (A+/A-, gain 128).
//
// Every new HX711 sample (~10 sps) prints one plotter line:  value:<tared>
// Units are raw counts until a calibration factor is set, then grams.
// Commands (type in the plotter's message box, press Enter):
//   t          tare
//   c<grams>   calibrate with a known mass on the cell, e.g. c500
//   f<factor>  set calibration factor directly (counts per gram)
#include <HX711_ADC.h>

const int HX_DT = 50;
const int HX_SCK = 52;

HX711_ADC lc(HX_DT, HX_SCK);
float calFactor = 1.0f;  // 1.0 = raw counts

void setup() {
  Serial.begin(115200);
  for (uint32_t t = millis(); !Serial && millis() - t < 5000;) delay(10);

  lc.begin(128);         // gain 128 = channel A
  lc.setSamplesInUse(1); // no moving average: show every sample so the plot reacts immediately
  lc.start(2000, true);  // 2 s settling, then tare
  lc.setCalFactor(calFactor);
  if (lc.getTareTimeoutFlag() || lc.getSignalTimeoutFlag()) {
    Serial.println("ERROR: HX711 not responding - check wiring/power");
  }
}

void handleSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd == "t") {
    lc.tareNoDelay();
  } else if (cmd.startsWith("c")) {
    float grams = cmd.substring(1).toFloat();
    if (grams > 0) {
      lc.refreshDataSet();
      calFactor = lc.getNewCalibration(grams);
      Serial.printf("calFactor=%.4f\n", calFactor);
    }
  } else if (cmd.startsWith("f")) {
    float f = cmd.substring(1).toFloat();
    if (f != 0) {
      calFactor = f;
      lc.setCalFactor(calFactor);
    }
  }
}

void loop() {
  if (lc.update()) {
    Serial.printf("value:%.2f\n", lc.getData());
  }
  handleSerial();
}
