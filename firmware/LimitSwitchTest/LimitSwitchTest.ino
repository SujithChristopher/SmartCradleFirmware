// Limit switch test: switches between GPIO51 / GPIO33 / GPIO48 / GPIO49 and GND, internal pull-ups.
// HIGH = released (open), LOW = pressed (closed). An unconnected pin just reads "released".
// Prints each switch's state at startup, every debounced change, and a heartbeat every 2 s.

const uint32_t DEBOUNCE_MS = 20;

struct Switch {
  int pin;
  int stable;
  int lastRaw;
  uint32_t lastChange;
  uint32_t presses;
};

Switch sw[] = {{51}, {33}, {48}, {49}};

const char *name(int s) { return s == LOW ? "PRESSED" : "released"; }

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("LimitSwitchTest: switches on GPIO51, GPIO33, GPIO48, GPIO49 to GND (pull-up)");
  for (auto &s : sw) pinMode(s.pin, INPUT_PULLUP);
  delay(5);
  for (auto &s : sw) {
    s.stable = s.lastRaw = digitalRead(s.pin);
    Serial.printf("GPIO%d initial state: %s\n", s.pin, name(s.stable));
  }
}

void loop() {
  for (auto &s : sw) {
    int raw = digitalRead(s.pin);
    if (raw != s.lastRaw) { s.lastRaw = raw; s.lastChange = millis(); }
    if (raw != s.stable && millis() - s.lastChange >= DEBOUNCE_MS) {
      s.stable = raw;
      if (s.stable == LOW) s.presses++;
      Serial.printf("[%6lu ms] GPIO%d %s  (presses: %lu)\n", millis(), s.pin, name(s.stable), s.presses);
    }
  }

  static uint32_t lastBeat = 0;
  if (millis() - lastBeat >= 2000) {
    lastBeat = millis();
    Serial.print("  ...");
    for (auto &s : sw) Serial.printf(" GPIO%d %s |", s.pin, name(s.stable));
    Serial.println();
  }
}
