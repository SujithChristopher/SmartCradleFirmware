// DS18B20 on GPIO5 (4.7k pull-up to 3V3), read every 2 s by a background task.
// Bit-banged 1-Wire (same as firmware/TempProbeTest). The probe is a clone that reports
// "conversion done" immediately, so we always wait the full 750 ms after CONVERT T.
#include "cradle.h"
#include "driver/gpio.h"
#include "rom/ets_sys.h"

static const gpio_num_t OW = (gpio_num_t)5;
static const uint32_t PERIOD_MS = 2000;

static volatile float    s_temp = NAN;
static volatile uint32_t s_ms = 0;
static volatile bool     s_have = false;

static inline void owLow()     { gpio_set_level(OW, 0); }
static inline void owRelease() { gpio_set_level(OW, 1); }
static inline int  owRead()    { return gpio_get_level(OW); }

static bool owReset() {
  noInterrupts();
  owLow();     ets_delay_us(480);
  owRelease(); ets_delay_us(70);
  bool present = owRead() == 0;
  interrupts();
  ets_delay_us(410);
  return present;
}

static void owWriteBit(int b) {
  noInterrupts();
  owLow();
  if (b) { ets_delay_us(6);  owRelease(); ets_delay_us(64); }
  else   { ets_delay_us(60); owRelease(); ets_delay_us(10); }
  interrupts();
}

static int owReadBit() {
  noInterrupts();
  owLow();     ets_delay_us(3);
  owRelease(); ets_delay_us(10);
  int b = owRead();
  interrupts();
  ets_delay_us(53);
  return b;
}

static void owWrite(uint8_t v) { for (int i = 0; i < 8; i++) owWriteBit((v >> i) & 1); }
static uint8_t owReadByte() { uint8_t v = 0; for (int i = 0; i < 8; i++) v |= owReadBit() << i; return v; }

static uint8_t crc8(const uint8_t *d, int n) {
  uint8_t crc = 0;
  for (int i = 0; i < n; i++) {
    uint8_t b = d[i];
    for (int j = 0; j < 8; j++) { uint8_t mix = (crc ^ b) & 1; crc >>= 1; if (mix) crc ^= 0x8C; b >>= 1; }
  }
  return crc;
}

static void tempTask(void *) {
  while (true) {
    if (owReset()) {
      owWrite(0xCC);  // SKIP ROM
      owWrite(0x44);  // CONVERT T
      vTaskDelay(pdMS_TO_TICKS(750));
      owReset();
      owWrite(0xCC);
      owWrite(0xBE);  // READ SCRATCHPAD
      uint8_t sp[9];
      for (int i = 0; i < 9; i++) sp[i] = owReadByte();
      if (crc8(sp, 8) == sp[8]) {
        int16_t raw = (sp[1] << 8) | sp[0];
        s_temp = raw / 16.0f;
        s_ms = millis();
        s_have = true;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(PERIOD_MS));
  }
}

void tempBegin() {
  gpio_reset_pin(OW);
  gpio_set_direction(OW, GPIO_MODE_INPUT_OUTPUT_OD);
  gpio_set_pull_mode(OW, GPIO_FLOATING);  // external 4.7k pull-up
  owRelease();
  xTaskCreatePinnedToCore(tempTask, "temp", 3072, nullptr, 2, nullptr, 0);
}

bool tempValid() { return s_have && millis() - s_ms < 10000; }
float tempCelsius() { return s_temp; }
uint32_t tempAgeMs() { return s_have ? millis() - s_ms : UINT32_MAX; }
