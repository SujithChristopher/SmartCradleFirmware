// AlarmClient: the alarm unit's end of the HC-12 link (Waveshare ESP32-C6-Zero).
// Wiring: GPIO16 (UART0 TX) -> HC-12 RXD, GPIO17 (UART0 RX) <- HC-12 TXD, 9600 8N1,
//         GPIO22 -> HC-12 SET (held HIGH = normal radio mode), GPIO2 -> RC filter -> amplifier,
//         onboard RGB LED on GPIO8.
// Build: --fqbn esp32:esp32:waveshare_esp32_c6_zero  (USB CDC on boot, so Serial = USB).
//
// Protocol (same as firmware/Cradle/alarm_proto.h):
//   cradle -> alarm unit:  $SC,<seq>,<cmd>[,<arg>]*XX   cmd ON <kind> | OFF | PING <state>:<desired>
//   alarm unit -> cradle:  $AU,<seq>,ACK*XX
//   XX = CRC-8 (poly 0x07, init 0, MSB first) of the text between '$' and '*', uppercase hex.
// Every valid frame is ACKed (resends too: ON/OFF are idempotent). PING carries the desired
// alarm, so a restarted alarm unit relearns it within 5 s. Unframed bytes (the cradle's ROM
// boot log goes out its radio UART) and frames with a bad CRC are ignored.
//
// The siren (600 -> 1800 -> 600 Hz wail, 2 s period) runs until the cradle says OFF; there is no
// auto-stop, because the cradle re-sends the desired alarm in every PING anyway.
// LED: red blinking = alarm ON, dim green = OFF and link fine, blue = no frame for 30 s.
// USB commands: status, raw (hex-dump received bytes), mute (silence the siren, bench only),
//               swap (exchange TX/RX pins, wiring check).

const int HC12_SET_PIN = 22;
const int AUDIO_PIN = 2;
int HC12_TX = 16, HC12_RX = 17;
const uint32_t LINK_TIMEOUT_MS = 30000;

HardwareSerial &HC12 = Serial0;   // UART0 (the C6 ROM boot log also goes out here: junk the cradle ignores)

char line[96];
size_t lineLen = 0;
bool overflow = false;

bool alarmOn = false, muted = false;
char alarmWhat[32] = "OFF";
uint32_t alarmStartMs = 0, lastToneMs = 0, lastFrameMs = 0;
bool haveFrame = false, rawDump = false;
uint32_t framesOk = 0, framesBad = 0, rawBytes = 0;

uint8_t crc8(const char *s, size_t n) {
  uint8_t c = 0;
  for (size_t i = 0; i < n; i++) {
    c ^= (uint8_t)s[i];
    for (int b = 0; b < 8; b++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1);
  }
  return c;
}

void sendAck(const char *seq) {
  char body[24], out[40];
  int n = snprintf(body, sizeof body, "AU,%s,ACK", seq);
  snprintf(out, sizeof out, "$%s*%02X\n", body, crc8(body, (size_t)n));
  HC12.print(out);
  Serial.printf("  -> %s", out);
}

void setAlarm(bool on, const char *what) {
  if (on != alarmOn || strcmp(what, alarmWhat) != 0)
    Serial.printf("ALARM %s (%s)\n", on ? "ON" : "OFF", what);
  if (on && !alarmOn) alarmStartMs = millis();
  if (!on) ledcWriteTone(AUDIO_PIN, 0);
  alarmOn = on;
  strncpy(alarmWhat, what, sizeof alarmWhat - 1);
  alarmWhat[sizeof alarmWhat - 1] = 0;
}

// "ON:BABY" / "ON:FAULT:E12" / "OFF" (the desired part of a PING argument)
void applyDesired(const char *d) {
  if (strncmp(d, "ON:", 3) == 0) setAlarm(true, d + 3);
  else if (strcmp(d, "OFF") == 0) setAlarm(false, "OFF");
}

void handleLine(char *s) {
  size_t n = strlen(s);
  while (n && (s[n - 1] == '\r' || s[n - 1] == ' ')) s[--n] = 0;
  char *dollar = strchr(s, '$');   // junk before '$' (boot log fragments) is dropped
  if (!dollar) return;
  char *body = dollar + 1;
  char *star = strchr(body, '*');
  if (!star || strlen(star) != 3) { framesBad++; Serial.printf("bad frame: %s\n", dollar); return; }
  unsigned want = (unsigned)strtoul(star + 1, nullptr, 16);
  if (crc8(body, (size_t)(star - body)) != want) {
    framesBad++;
    Serial.printf("bad CRC: %s\n", dollar);
    return;
  }
  *star = 0;
  Serial.printf("<- $%s*%02X\n", body, want);

  // body = SC,<seq>,<cmd>[,<arg>]   (arg may contain ':' but no ',')
  if (strncmp(body, "SC,", 3) != 0) return;
  char *seq = body + 3;
  char *cmd = strchr(seq, ',');
  if (!cmd || cmd == seq) return;
  *cmd++ = 0;
  for (char *p = seq; *p; p++)
    if (*p < '0' || *p > '9') return;
  char *arg = strchr(cmd, ',');
  if (arg) *arg++ = 0;

  framesOk++;
  lastFrameMs = millis();
  haveFrame = true;

  if (strcmp(cmd, "ON") == 0) setAlarm(true, arg ? arg : "?");
  else if (strcmp(cmd, "OFF") == 0) setAlarm(false, "OFF");
  else if (strcmp(cmd, "PING") == 0 && arg) {
    char *colon = strchr(arg, ':');          // <state>:<desired>
    if (colon) applyDesired(colon + 1);
  }
  sendAck(seq);
}

void pollRadio() {
  while (HC12.available()) {
    char c = (char)HC12.read();
    rawBytes++;
    if (rawDump) Serial.printf("[%02X]", (uint8_t)c);
    if (c == '\n') {
      line[lineLen] = 0;
      if (!overflow && lineLen) handleLine(line);
      lineLen = 0;
      overflow = false;
    } else if (lineLen < sizeof line - 1) {
      line[lineLen++] = c;
    } else {
      overflow = true;                       // drop over-long lines (noise)
    }
  }
}

void updateSiren() {
  if (!alarmOn || muted) return;
  uint32_t now = millis();
  if (now - lastToneMs < 10) return;
  lastToneMs = now;
  uint32_t t = (now - alarmStartMs) % 2000;
  uint32_t f = (t < 1000) ? 600 + t * 1200 / 1000 : 1800 - (t - 1000) * 1200 / 1000;
  ledcWriteTone(AUDIO_PIN, f);
}

void updateLed() {
  uint32_t now = millis();
  bool linkLost = !haveFrame || now - lastFrameMs > LINK_TIMEOUT_MS;
  static int8_t last = -1;
  int8_t want;
  if (alarmOn) want = ((now / 250) & 1) ? 1 : 0;   // red blink
  else if (linkLost) want = 2;                     // blue
  else want = 3;                                   // dim green
  if (want == last) return;
  last = want;
  switch (want) {
    case 1: rgbLedWrite(RGB_BUILTIN, 64, 0, 0); break;
    case 0: rgbLedWrite(RGB_BUILTIN, 0, 0, 0); break;
    case 2: rgbLedWrite(RGB_BUILTIN, 0, 0, 24); break;
    case 3: rgbLedWrite(RGB_BUILTIN, 0, 8, 0); break;
  }
}

void handleUsb() {
  if (!Serial.available()) return;
  String c = Serial.readStringUntil('\n');
  c.trim();
  if (c == "status") {
    Serial.printf("alarm=%s (%s)%s bytes=%lu frames ok=%lu bad=%lu last=%lus ago  TX=%d RX=%d\n",
                  alarmOn ? "ON" : "OFF", alarmWhat, muted ? " MUTED" : "",
                  (unsigned long)rawBytes, (unsigned long)framesOk, (unsigned long)framesBad,
                  haveFrame ? (unsigned long)((millis() - lastFrameMs) / 1000) : 0UL, HC12_TX,
                  HC12_RX);
  } else if (c == "raw") {
    rawDump = !rawDump;
    Serial.printf("raw dump %s\n", rawDump ? "on" : "off");
  } else if (c == "mute") {
    muted = !muted;
    if (muted) ledcWriteTone(AUDIO_PIN, 0);
    Serial.printf("siren %s\n", muted ? "muted" : "unmuted");
  } else if (c.startsWith("AT")) {           // e.g. AT+RX: query the module in AT mode
    digitalWrite(HC12_SET_PIN, LOW);
    delay(80);
    while (HC12.available()) HC12.read();
    HC12.print(c);
    String r;
    for (uint32_t t = millis(); millis() - t < 500;)
      while (HC12.available()) r += (char)HC12.read();
    digitalWrite(HC12_SET_PIN, HIGH);
    delay(80);
    r.trim();
    Serial.printf("%s -> %s\n", c.c_str(), r.length() ? r.c_str() : "(no reply)");
  } else if (c == "swap") {
    int t = HC12_TX; HC12_TX = HC12_RX; HC12_RX = t;
    HC12.end();
    HC12.begin(9600, SERIAL_8N1, HC12_RX, HC12_TX);
    Serial.printf("UART0 now TX=%d RX=%d\n", HC12_TX, HC12_RX);
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(HC12_SET_PIN, OUTPUT);
  digitalWrite(HC12_SET_PIN, HIGH);          // normal (transparent) radio mode
  HC12.begin(9600, SERIAL_8N1, HC12_RX, HC12_TX);
  ledcAttach(AUDIO_PIN, 1000, 10);
  ledcWriteTone(AUDIO_PIN, 0);
  for (uint32_t t = millis(); !Serial && millis() - t < 3000;) delay(10);
  Serial.printf("\n=== AlarmClient: HC-12 TX=%d RX=%d SET=%d, siren GPIO%d ===\n", HC12_TX, HC12_RX,
                HC12_SET_PIN, AUDIO_PIN);
}

void loop() {
  pollRadio();
  updateSiren();
  updateLed();
  handleUsb();
  delay(2);
}
