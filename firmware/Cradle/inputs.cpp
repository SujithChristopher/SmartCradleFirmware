// Sensors -> cradle::Inputs.
//
// Switches: a CHANGE interrupt stamps the edge time and wakes the controller task. A switch's
// level only counts once it has been stable for DEBOUNCE_MS, so contact bounce or relay noise
// sampled on a tick can't produce a false door event.
// Load cell: HX711 channel A x128 via HX711_ADC, polled every tick (~10 samples/s).
#include "cradle.h"
#include <HX711_ADC.h>
#include "esp_task_wdt.h"

static const uint32_t DEBOUNCE_MS = 20;
static const uint32_t SCALE_TIMEOUT_MS = 2000;
static const int BOOT_SAMPLES = 12;            // > samples in use (8) + 2 ignored: buffer full of real data
static const uint32_t BOOT_SAMPLE_WAIT_MS = 2500;

struct Sw {
  int pin;
  volatile uint32_t last_edge_ms;
  bool stable_low;
};
static Sw sw[4] = {{PIN_CALL, 0, false}, {PIN_FRONT, 0, false}, {PIN_BACK, 0, false}, {PIN_RESET, 0, false}};
enum { SW_CALL, SW_FRONT, SW_BACK, SW_RESET };

static TaskHandle_t s_notify;
static HX711_ADC lc(HX_DT, HX_SCK);
static HwSettings s_hw;
static uint32_t s_last_sample_ms;
static float s_weight_g, s_raw;
static bool s_have_sample;
static bool s_tare_failed;

static void IRAM_ATTR onEdge(void *arg) {
  Sw *s = (Sw *)arg;
  s->last_edge_ms = millis();
  BaseType_t woken = pdFALSE;
  if (s_notify) vTaskNotifyGiveFromISR(s_notify, &woken);
  portYIELD_FROM_ISR(woken);
}

static bool scaleCalibrated() { return s_hw.cal_factor != 1.0f && s_hw.cal_factor != 0.0f && s_hw.tare_set; }

void inputsBegin(TaskHandle_t notify) {
  s_notify = notify;
  for (auto &s : sw) {
    pinMode(s.pin, INPUT_PULLUP);
  }
  delay(5);
  for (auto &s : sw) {
    s.stable_low = digitalRead(s.pin) == LOW;
    attachInterruptArg(digitalPinToInterrupt(s.pin), onEdge, &s, CHANGE);
  }

  s_hw = settingsHw();
  lc.begin(128);                // channel A; never tare at boot (a baby may be inside)
  lc.setSamplesInUse(8);
  lc.setCalFactor(s_hw.cal_factor);
  if (s_hw.tare_set) lc.setTareOffset(s_hw.tare_offset);
  // Fill the smoothing buffer with real conversions before the controller restores its saved
  // state from the weight (lc.start() waits until an absolute millis(), which has long passed
  // here, and a half-empty buffer averages in zeros). Elapsed-time bound, so no sensor = 2.5 s.
  const uint32_t t0 = millis();
  int got = 0;
  while (got < BOOT_SAMPLES && millis() - t0 < BOOT_SAMPLE_WAIT_MS) {
    if (lc.update()) got++;  // runs in setup(), which the task watchdog doesn't watch
    delay(5);
  }
  if (got >= BOOT_SAMPLES) {
    s_weight_g = lc.getData();
    s_raw = s_weight_g * s_hw.cal_factor + (float)lc.getTareOffset();
    s_have_sample = true;
  }
  s_last_sample_ms = millis();
}

// Saves only the field that changed, on top of the current NVS values (the API may have
// changed other hardware settings since boot).
void inputsSetCalFactor(float cal) {
  s_hw.cal_factor = cal;
  lc.setCalFactor(cal);
  HwSettings h = settingsHw();
  h.cal_factor = cal;
  settingsSaveHw(h);
}

float inputsWeightG() { return s_weight_g; }

static void pollScale() {
  if (lc.update()) {
    s_weight_g = lc.getData();
    s_raw = s_weight_g * s_hw.cal_factor + (float)lc.getTareOffset();
    s_last_sample_ms = millis();
    s_have_sample = true;
  }
}

void inputsRead(cradle::Inputs *in) {
  for (auto &s : sw) {
    // Read the edge stamp before the clock: an edge between the two then gives a small or
    // negative age (skip), never a wrapped huge one that would sample the pin mid-bounce.
    const uint32_t last = s.last_edge_ms;
    if ((int32_t)(millis() - last) >= (int32_t)DEBOUNCE_MS) s.stable_low = digitalRead(s.pin) == LOW;
  }
  // Poll the scale before reading the clock: a sample stamps s_last_sample_ms with millis(), and
  // a clock read earlier than that stamp made now - s_last_sample_ms wrap to ~4e9 (false E01 on
  // nearly every sample).
  pollScale();
  const uint32_t now = millis();
  in->now_ms = now;
  in->call_pressed = sw[SW_CALL].stable_low;
  in->reset_pressed = sw[SW_RESET].stable_low;
  in->front_closed = sw[SW_FRONT].stable_low == (DOOR_CLOSED_LEVEL == LOW);
  in->back_closed = sw[SW_BACK].stable_low == (DOOR_CLOSED_LEVEL == LOW);

  // "No data" = no conversion for 2 s (the library's own 100 ms timeout flag flickers at 10 SPS).
  in->scale_ok = s_have_sample && now - s_last_sample_ms < SCALE_TIMEOUT_MS;
  // s_raw is the smoothed reading in the library's offset-binary range (0..0xFFFFFF).
  in->scale_saturated = s_have_sample && cradle::hx711Saturated(s_raw);
  in->tare_failed = s_tare_failed || !scaleCalibrated();
  in->weight_g = s_weight_g;

  in->temp_ok = tempValid();
  in->temp_c = in->temp_ok ? tempCelsius() : 0;
  in->camera_ok = cameraOk();
  in->sd_ok = logSdOk();
}

// Tare with the empty basket: needs 16 consecutive readings within +-20 g of each other.
bool inputsTare(uint32_t timeout_ms) {
  const uint32_t t0 = millis();
  const int N = 16;
  float buf[N];
  int n = 0;
  while (millis() - t0 < timeout_ms) {
    if (lc.update()) {
      float raw = lc.getData() * s_hw.cal_factor + (float)lc.getTareOffset();
      if (n < N) {
        buf[n++] = raw;
      } else {
        memmove(buf, buf + 1, sizeof(float) * (N - 1));
        buf[N - 1] = raw;
      }
      if (n == N) {
        float mn = buf[0], mx = buf[0], sum = 0;
        for (float v : buf) { mn = min(mn, v); mx = max(mx, v); sum += v; }
        if ((mx - mn) <= 40.0f * fabsf(s_hw.cal_factor)) {
          s_hw.tare_offset = (int32_t)lroundf(sum / N);
          s_hw.tare_set = true;
          lc.setTareOffset(s_hw.tare_offset);
          HwSettings h = settingsHw();
          h.tare_offset = s_hw.tare_offset;
          h.tare_set = true;
          settingsSaveHw(h);
          s_tare_failed = false;
          return true;
        }
      }
    }
    esp_task_wdt_reset();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  s_tare_failed = true;
  return false;
}
