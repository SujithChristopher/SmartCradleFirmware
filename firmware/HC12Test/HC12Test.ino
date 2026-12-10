// HC-12 presence test, no second radio needed: talks to the module in AT-command mode.
// Wiring: cradle P4 GPIO37/38, alarm C6 GPIO16/17 (UART0 TX -> HC-12 RXD, RX <- HC-12 TXD).
// AT mode needs the HC-12 SET pin LOW: set HC12_SET_PIN to the GPIO it is wired to, or
// leave it -1 and tie SET to GND by hand (remove the wire afterwards for normal radio use).
//
// Sends "AT" at the common baud rates and reports which one answers "OK", then prints the
// module's settings (AT+RX). After that, whatever you type in the serial monitor is sent to the
// HC-12 and its replies are printed (e.g. AT+V for firmware version). Send "rescan" to retry.

#if CONFIG_IDF_TARGET_ESP32P4    // cradle board
const int HC12_RX = 38;          // ESP receives on 38 (from HC-12 TXD)
const int HC12_TX = 37;          // ESP transmits on 37 (to HC-12 RXD)
const int HC12_SET_PIN = 7;      // NOTE: GPIO7 is also the camera's I2C SDA (fine for this test only)
#else                            // alarm unit, ESP32-C6-Zero
const int HC12_RX = 17;
const int HC12_TX = 16;
const int HC12_SET_PIN = 22;     // GPIO wired to HC-12 SET (-1 if SET is tied to GND by hand)
#endif

const long BAUDS[] = {9600, 1200, 2400, 4800, 19200, 38400, 57600, 115200};

String readReply(uint32_t waitMs) {
  String r;
  uint32_t t0 = millis();
  while (millis() - t0 < waitMs) {
    while (Serial0.available()) r += (char)Serial0.read();
    delay(2);
  }
  r.trim();
  return r;
}

long findModule(int rxp, int txp) {
  Serial.printf(" pins TX=%d RX=%d\n", txp, rxp);
  for (long b : BAUDS) {
    Serial0.end();
    Serial0.begin(b, SERIAL_8N1, rxp, txp);
    delay(50);
    while (Serial0.available()) Serial0.read();   // drop junk
    Serial0.print("AT");
    String r = readReply(200);
    Serial.printf("  %6ld baud: %s\n", b, r.length() ? r.c_str() : "(no reply)");
    if (r.indexOf("OK") >= 0) return b;
  }
  return 0;
}

void scan() {
  Serial0.end();
  pinMode(HC12_RX, INPUT_PULLDOWN);
  pinMode(HC12_TX, INPUT_PULLDOWN);
  delay(20);
  Serial.printf("Idle level with pull-down: GPIO%d=%d GPIO%d=%d (1 = driven by the HC-12)\n", HC12_RX,
                digitalRead(HC12_RX), HC12_TX, digitalRead(HC12_TX));
  Serial.println("Probing HC-12 with \"AT\"...");
  long b = findModule(HC12_RX, HC12_TX);
  if (!b) b = findModule(HC12_TX, HC12_RX);
  if (!b) {
    Serial.println("RESULT: no answer. Check: SET pin LOW?  37->RXD, 38->TXD (crossed)?  VCC/GND?");
    return;
  }
  Serial.printf("RESULT: HC-12 found, UART at %ld baud\n", b);
  Serial0.print("AT+RX");                         // all settings: baud, channel, mode, power
  Serial.println(readReply(400));
  Serial0.print("AT+V");                          // firmware version
  Serial.println(readReply(300));
}

void setup() {
  Serial.begin(115200);
  for (uint32_t t = millis(); !Serial && millis() - t < 5000;) delay(10);
  delay(300);
  Serial.printf("\n=== HC12Test: UART0 TX=%d RX=%d SET=%d ===\n", HC12_TX, HC12_RX, HC12_SET_PIN);
  if (HC12_SET_PIN >= 0) {
    pinMode(HC12_SET_PIN, INPUT_PULLDOWN);          // module pulls SET up internally
    delay(20);
    Serial.printf("SET wire check: GPIO%d=%d (1 = HC-12 SET pull-up seen)\n", HC12_SET_PIN,
                  digitalRead(HC12_SET_PIN));
    pinMode(HC12_SET_PIN, OUTPUT);
    digitalWrite(HC12_SET_PIN, LOW);              // enter AT mode
    delay(100);
  } else {
    Serial.println("(HC12_SET_PIN = -1: SET must be tied to GND by hand)");
  }
  scan();
  Serial.println("Type AT commands to send them (e.g. AT+V), or \"rescan\".");
}

void loop() {
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    if (cmd == "rescan") { scan(); return; }
    if (cmd.length()) {
      Serial0.print(cmd);
      Serial.printf("> %s\n%s\n", cmd.c_str(), readReply(400).c_str());
    }
  }
  while (Serial0.available()) Serial.write(Serial0.read());
}
