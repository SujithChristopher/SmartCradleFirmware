// RadioRawTest: plain HC-12 link test, no protocol. Flash to both boards; each sends
// "hello from <board> #n" every second at 9600 8N1 and prints everything it receives.
//   ESP32-P4 (cradle):     UART0 TX GPIO37 -> HC-12 RXD, RX GPIO38 <- HC-12 TXD
//   ESP32-C6 (alarm unit): UART0 TX GPIO16 -> HC-12 RXD, RX GPIO17 <- HC-12 TXD
// USB command "swap" exchanges TX/RX (in case the wires are crossed).
#if CONFIG_IDF_TARGET_ESP32P4
const char *NAME = "cradle";
int TXP = 37, RXP = 38;
#else
const char *NAME = "alarm";
int TXP = 16, RXP = 17;
#endif

uint32_t n = 0, last = 0, rx = 0;
bool quiet = false;   // USB "quiet": stop sending (find out who causes what the other side gets)

void setup() {
  Serial.begin(115200);
  Serial0.begin(9600, SERIAL_8N1, RXP, TXP);
  for (uint32_t t = millis(); !Serial && millis() - t < 3000;) delay(10);
  Serial.printf("\n=== RadioRawTest (%s) TX=%d RX=%d ===\n", NAME, TXP, RXP);
}

void loop() {
  while (Serial0.available()) {
    char c = (char)Serial0.read();
    rx++;
    if (c >= 32 && c < 127) Serial.print(c);
    else if (c == '\n') Serial.println();
    else Serial.printf("[%02X]", (uint8_t)c);
  }
  if (!quiet && millis() - last >= 1000) {
    last = millis();
    Serial0.printf("hello from %s #%lu\n", NAME, (unsigned long)++n);
    if (n % 5 == 0) Serial.printf("  (sent %lu, received %lu bytes)\n", (unsigned long)n, (unsigned long)rx);
  }
  if (Serial.available()) {
    String c = Serial.readStringUntil('\n');
    c.trim();
    if (c == "quiet") {
      quiet = !quiet;
      Serial.printf("sending %s\n", quiet ? "stopped" : "resumed");
    } else if (c == "swap") {
      int t = TXP; TXP = RXP; RXP = t;
      Serial0.end();
      Serial0.begin(9600, SERIAL_8N1, RXP, TXP);
      Serial.printf("now TX=%d RX=%d\n", TXP, RXP);
    }
  }
  delay(2);
}
