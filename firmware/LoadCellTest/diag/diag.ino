// HX711 channel check (SCK=52, DT=50): alternates channel A (x128) and channel B (x32)
// and prints both, so you can see which one responds when the load cell is pressed.
#include "driver/gpio.h"

const gpio_num_t PIN_SCK = (gpio_num_t)52, PIN_DT = (gpio_num_t)50;

// Reads the current conversion, and selects the NEXT one with `extra` pulses (1=A128, 2=B32).
bool hxRead(long &v, int extra) {
  uint32_t t0 = millis();
  while (gpio_get_level(PIN_DT) == 1) { if (millis() - t0 > 1500) return false; delay(1); }
  uint32_t raw = 0;
  noInterrupts();
  for (int i = 0; i < 24; i++) {
    gpio_set_level(PIN_SCK, 1); delayMicroseconds(1);
    raw = (raw << 1) | gpio_get_level(PIN_DT);
    gpio_set_level(PIN_SCK, 0); delayMicroseconds(1);
  }
  for (int i = 0; i < extra; i++) { gpio_set_level(PIN_SCK, 1); delayMicroseconds(1); gpio_set_level(PIN_SCK, 0); delayMicroseconds(1); }
  interrupts();
  v = (raw & 0x800000) ? (long)(raw | 0xFF000000) : (long)raw;
  return true;
}

// Reads a value from channel ch ('A' or 'B'): one read to switch, one to get data.
bool readCh(char ch, long &v) {
  int sel = (ch == 'A') ? 1 : 2;
  long dummy;
  return hxRead(dummy, sel) && hxRead(v, sel);
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  gpio_reset_pin(PIN_SCK); gpio_reset_pin(PIN_DT);
  gpio_set_direction(PIN_SCK, GPIO_MODE_OUTPUT); gpio_set_level(PIN_SCK, 0);
  gpio_set_direction(PIN_DT, GPIO_MODE_INPUT);
  Serial.println("Channel check: A(x128) vs B(x32)");
}

void loop() {
  long a, b;
  bool okA = readCh('A', a), okB = readCh('B', b);
  if (okA && okB) Serial.printf("A %9ld   B %9ld\n", a, b);
  else Serial.printf("HX711 not ready (DT=%d)\n", gpio_get_level(PIN_DT));
}
