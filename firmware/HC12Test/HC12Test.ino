// HC-12 presence test, no second radio needed: talks to the module in AT-command mode.
// Wiring: GPIO37 (UART0 TX) -> HC-12 RXD, GPIO38 (UART0 RX) -> HC-12 TXD.
// AT mode needs the HC-12 SET pin LOW: set HC12_SET_PIN to the GPIO it is wired to, or
// leave it -1 and tie SET to GND by hand (remove the wire afterwards for normal radio use).
//
// Sends "AT" at the common baud rates and reports which one answers "OK", then prints the
// module's settings (AT+RX). After that, whatever you type in the serial monitor is sent to the
// HC-12 and its replies are printed (e.g. AT+V for firmware version). Send "rescan" to retry.

const int HC12_RX = 38;          // ESP receives on 38 (from HC-12 TXD)
const int HC12_TX = 37;          // ESP transmits on 37 (to HC-12 RXD)
const int HC12_SET_PIN = -1;     // GPIO wired to HC-12 SET, or -1 if SET is tied to GND by hand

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

long findModule() {
  for (long b : BAUDS) {
    Serial0.end();
    Serial0.begin(b, SERIAL_8N1, HC12_RX, HC12_TX);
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
  Serial.println("Probing HC-12 with \"AT\"...");
  long b = findModule();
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
  Serial.println("\n=== HC12Test: UART0 TX=37 RX=38 ===");
  if (HC12_SET_PIN >= 0) {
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
