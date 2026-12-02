// Scan I2C on candidate pin pairs to find the IMX219 (expected at 0x10).
#include <Wire.h>

struct PinPair { int sda, scl; };
static const PinPair candidates[] = { {7, 8}, {8, 7} };

void scan(int sda, int scl) {
  Wire.end();
  Wire.begin(sda, scl, 100000);
  Serial.printf("SDA=%d SCL=%d:", sda, scl);
  int found = 0;
  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) { Serial.printf(" 0x%02X", a); found++; }
  }
  if (!found) Serial.print(" (none)");
  Serial.println();
}

void setup() {
  Serial.begin(115200);
  delay(1500);
}

void loop() {
  Serial.println("--- I2C scan ---");
  for (auto &c : candidates) scan(c.sda, c.scl);
  delay(3000);
}
