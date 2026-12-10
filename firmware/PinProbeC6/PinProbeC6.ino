// PinProbeC6: find which GPIO the HC-12 TXD is wired to on the ESP32-C6-Zero.
// Every candidate GPIO is an input with pull-down. An idle UART line driven by a powered
// HC-12 reads HIGH; received radio frames show up as edges. Reports every 5 s.
// Skips GPIO2 (speaker), 8 (RGB LED), 9 (BOOT button), 12/13 (USB).

const int PINS[] = {0, 1, 3, 4, 5, 6, 7, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23};
const int N = sizeof PINS / sizeof PINS[0];
volatile uint32_t edges[N];

void IRAM_ATTR isr(void *arg) { edges[(int)(intptr_t)arg]++; }

void setup() {
  Serial.begin(115200);
  for (uint32_t t = millis(); !Serial && millis() - t < 3000;) delay(10);
  for (int i = 0; i < N; i++) {
    pinMode(PINS[i], INPUT_PULLDOWN);
    attachInterruptArg(PINS[i], isr, (void *)(intptr_t)i, CHANGE);
  }
  Serial.println("\n=== PinProbeC6: level (pull-down) and edge count per GPIO ===");
}

void loop() {
  delay(5000);
  for (int i = 0; i < N; i++) {
    uint32_t e = edges[i];
    edges[i] = 0;
    Serial.printf("G%d=%d/%lu ", PINS[i], digitalRead(PINS[i]), (unsigned long)e);
  }
  Serial.println();
}
