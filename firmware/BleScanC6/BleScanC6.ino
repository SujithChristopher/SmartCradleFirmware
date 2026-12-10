// BleScanC6 (throwaway): scans for BLE advertisers every few seconds, marks "SmartCradle-BLE".
// Used to check the P4's hosted BLE is really on air.
#include <Arduino.h>
#include <BLE.h>

void setup() {
  Serial.begin(115200);
  for (uint32_t t = millis(); !Serial && millis() - t < 3000;) delay(10);
  Serial.printf("\n=== BleScanC6 === BLE.begin %s\n", BLE.begin("Scanner") ? "OK" : "FAILED");
}

void loop() {
  BLEScan scan = BLE.getScan();
  scan.setActiveScan(true);
  scan.setInterval(100);
  scan.setWindow(99);
  scan.setFilterDuplicates(true);
  BLEScan::Results results = scan.startBlocking(4000);
  bool found = false;
  for (const BLEAdvertisedDevice &d : results) {
    if (!d.haveName()) continue;
    bool us = d.getName() == "SmartCradle-BLE";
    found |= us;
    Serial.printf("%s %s  RSSI %d  %s\n", us ? ">>" : "  ", d.getAddress().toString().c_str(), d.getRSSI(),
                  d.getName().c_str());
  }
  Serial.printf("-- %d devices, SmartCradle-BLE %s\n", (int)results.size(), found ? "FOUND" : "not seen");
  delay(500);
}
