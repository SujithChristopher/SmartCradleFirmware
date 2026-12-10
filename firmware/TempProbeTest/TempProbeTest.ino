// DS18B20 temperature probe test (no library): DATA on GPIO5, 4.7k pull-up DATA->3V3.
// Bit-banged 1-Wire with ESP-IDF GPIO in open-drain mode. Assumes a single sensor on the bus.
#include "driver/gpio.h"
#include "rom/ets_sys.h"

const gpio_num_t OW = (gpio_num_t)5;

static inline void owLow()     { gpio_set_level(OW, 0); }
static inline void owRelease() { gpio_set_level(OW, 1); }   // open-drain: 1 = let pull-up raise it
static inline int  owRead()    { return gpio_get_level(OW); }

// Returns true if a device answers the reset pulse with a presence pulse.
bool owReset() {
  noInterrupts();
  owLow();     ets_delay_us(480);
  owRelease(); ets_delay_us(70);
  bool present = owRead() == 0;
  interrupts();
  ets_delay_us(410);
  return present;
}

void owWriteBit(int b) {
  noInterrupts();
  owLow();
  if (b) { ets_delay_us(6);  owRelease(); ets_delay_us(64); }
  else   { ets_delay_us(60); owRelease(); ets_delay_us(10); }
  interrupts();
}

int owReadBit() {
  noInterrupts();
  owLow();     ets_delay_us(3);
  owRelease(); ets_delay_us(10);
  int b = owRead();
  interrupts();
  ets_delay_us(53);
  return b;
}

void owWrite(uint8_t v) { for (int i = 0; i < 8; i++) owWriteBit((v >> i) & 1); }
uint8_t owReadByte() { uint8_t v = 0; for (int i = 0; i < 8; i++) v |= owReadBit() << i; return v; }

uint8_t crc8(const uint8_t *d, int n) {   // Dallas/Maxim CRC-8
  uint8_t crc = 0;
  for (int i = 0; i < n; i++) {
    uint8_t b = d[i];
    for (int j = 0; j < 8; j++) { uint8_t mix = (crc ^ b) & 1; crc >>= 1; if (mix) crc ^= 0x8C; b >>= 1; }
  }
  return crc;
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("TempProbeTest: DS18B20 on GPIO5");
  gpio_reset_pin(OW);
  gpio_set_direction(OW, GPIO_MODE_INPUT_OUTPUT_OD);
  gpio_set_pull_mode(OW, GPIO_FLOATING);   // external 4.7k does the pull-up
  owRelease();
  delay(10);
  Serial.printf("Idle bus level: %d (should be 1 with the 4.7k pull-up)\n", owRead());

  if (!owReset()) { Serial.println("No presence pulse - check wiring / pull-up"); return; }
  owWrite(0x33);                            // READ ROM (single device only)
  uint8_t rom[8];
  for (int i = 0; i < 8; i++) rom[i] = owReadByte();
  Serial.printf("ROM: %02X %02X%02X%02X%02X%02X%02X %02X  family=0x%02X (%s)  CRC %s\n",
                rom[0], rom[1], rom[2], rom[3], rom[4], rom[5], rom[6], rom[7], rom[0],
                rom[0] == 0x28 ? "DS18B20" : "other", crc8(rom, 7) == rom[7] ? "OK" : "BAD");
}

void loop() {
  if (!owReset()) { Serial.println("No presence pulse"); delay(1000); return; }
  owWrite(0xCC);                            // SKIP ROM
  owWrite(0x44);                            // CONVERT T
  // Fixed wait: many clone DS18B20s report "done" immediately when polled, so polling
  // would read the previous (or the 85.00 C power-on) value. 750 ms = max 12-bit conversion.
  delay(750);

  owReset();
  owWrite(0xCC);
  owWrite(0xBE);                            // READ SCRATCHPAD
  uint8_t sp[9];
  for (int i = 0; i < 9; i++) sp[i] = owReadByte();
  if (crc8(sp, 8) != sp[8]) {
    Serial.printf("CRC error, scratchpad: %02X %02X %02X %02X %02X %02X %02X %02X %02X\n",
                  sp[0], sp[1], sp[2], sp[3], sp[4], sp[5], sp[6], sp[7], sp[8]);
  } else {
    int16_t raw = (sp[1] << 8) | sp[0];
    Serial.printf("Temperature: %.2f C\n", raw / 16.0f);
  }
  delay(250);
}
