// AlarmSpeakerTest: speaker on the alarm unit (Waveshare ESP32-C6-Zero), no radio involved.
// GPIO2 -> RC filter -> amplifier.  Build: --fqbn esp32:esp32:waveshare_esp32_c6_zero
// At boot: 1 kHz beep, then 5 s of the alarm siren (600 -> 1800 -> 600 Hz wail, 2 s period).
// USB commands: siren (start), stop, beep, tone <Hz> (steady tone, "tone 0" = silence).

const int AUDIO_PIN = 2;

bool sirenOn = false;
uint32_t sirenStart = 0, lastUpdate = 0, sirenUntil = 0;

void startSiren(uint32_t forMs) {
  sirenOn = true;
  sirenStart = millis();
  sirenUntil = forMs ? sirenStart + forMs : 0;
  Serial.println("siren on");
}

void stopSiren() {
  sirenOn = false;
  ledcWriteTone(AUDIO_PIN, 0);
  rgbLedWrite(RGB_BUILTIN, 0, 0, 0);
  Serial.println("siren off");
}

void updateSiren() {
  if (!sirenOn) return;
  uint32_t now = millis();
  if (sirenUntil && (int32_t)(now - sirenUntil) >= 0) { stopSiren(); return; }
  if (now - lastUpdate < 10) return;
  lastUpdate = now;
  uint32_t t = (now - sirenStart) % 2000;
  uint32_t f = (t < 1000) ? 600 + t * 1200 / 1000 : 1800 - (t - 1000) * 1200 / 1000;
  ledcWriteTone(AUDIO_PIN, f);
  rgbLedWrite(RGB_BUILTIN, ((now / 250) & 1) ? 64 : 0, 0, 0);
}

void beep() {
  ledcWriteTone(AUDIO_PIN, 1000);
  delay(300);
  ledcWriteTone(AUDIO_PIN, 0);
}

void setup() {
  Serial.begin(115200);
  ledcAttach(AUDIO_PIN, 1000, 10);
  ledcWriteTone(AUDIO_PIN, 0);
  for (uint32_t t = millis(); !Serial && millis() - t < 3000;) delay(10);
  Serial.println("\n=== AlarmSpeakerTest: GPIO2 ===  commands: siren, stop, beep, tone <Hz>");
  beep();
  delay(500);
  startSiren(5000);
}

void loop() {
  updateSiren();
  if (Serial.available()) {
    String c = Serial.readStringUntil('\n');
    c.trim();
    if (c == "siren") startSiren(0);
    else if (c == "stop") stopSiren();
    else if (c == "beep") { sirenOn = false; beep(); }
    else if (c.startsWith("tone ")) {
      sirenOn = false;
      long f = c.substring(5).toInt();
      ledcWriteTone(AUDIO_PIN, f > 0 ? (uint32_t)f : 0);
      Serial.printf("tone %ld Hz\n", f);
    }
  }
  delay(2);
}
