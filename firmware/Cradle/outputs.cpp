// Latch relay, status LED and local buzzer.
//
// LED: IDLE slow blink (1 Hz), UNLOCKED/FRONT_OPEN fast (4 Hz), other states solid. While any
// fault is active it shows a blink code instead: <code> flashes of 200 ms, then 1500 ms dark.
#include "cradle.h"

void outputsBegin() {
  pinMode(LED_BUILTIN, OUTPUT);
  if (PIN_LATCH >= 0) {
    digitalWrite(PIN_LATCH, !LATCH_ACTIVE_LEVEL);
    pinMode(PIN_LATCH, OUTPUT);
  }
}

static bool faultBlink(uint8_t code, uint32_t now) {
  const uint32_t period = code * 400 + 1500;
  const uint32_t t = now % period;
  if (t >= code * 400) return false;
  return (t % 400) < 200;
}

void outputsApply(const cradle::Outputs &o, cradle::State s, cradle::FaultSet f, uint32_t now) {
  if (PIN_LATCH >= 0) digitalWrite(PIN_LATCH, o.latch_on ? LATCH_ACTIVE_LEVEL : !LATCH_ACTIVE_LEVEL);

  bool led;
  uint8_t code = 0;
  for (uint8_t c = 1; c < 32 && !code; c++)
    if ((f >> c) & 1u) code = c;
  if (code) led = faultBlink(code, now);
  else if (s == cradle::State::Idle) led = (now / 500) & 1;
  else if (s == cradle::State::Unlocked || s == cradle::State::FrontOpen) led = (now / 125) & 1;
  else led = true;
  digitalWrite(LED_BUILTIN, led);

  static uint32_t last_beep = 0;
  if (o.local_buzzer && now - last_beep >= 1000) {
    last_beep = now;
    speakerPlayTone(2000, 200);
  }
}
