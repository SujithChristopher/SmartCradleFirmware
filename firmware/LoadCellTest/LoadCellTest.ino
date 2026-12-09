// HX711 load-cell bring-up test (no library): SCK = GPIO52, DT (DOUT) = GPIO50.
// Load cell on channel B (B+/B-, fixed gain 32). Tares at startup, then prints raw and
// tared readings. Serial commands: 't' = tare again.

const int HX_SCK = 52;
const int HX_DT  = 50;
const int HX_EXTRA_PULSES = 2;   // 1 = ch A x128, 2 = ch B x32, 3 = ch A x64

long offset = 0;

bool hxReady() { return digitalRead(HX_DT) == LOW; }

// Returns false if the HX711 never signals data ready (wiring / power problem).
bool hxRead(long &value, uint32_t timeoutMs = 500) {
  uint32_t t0 = millis();
  while (!hxReady()) {
    if (millis() - t0 > timeoutMs) return false;
    delay(1);
  }
  uint32_t raw = 0;
  noInterrupts();                       // SCK high > 60 us would power the chip down
  for (int i = 0; i < 24; i++) {
    digitalWrite(HX_SCK, HIGH);
    delayMicroseconds(1);
    raw = (raw << 1) | digitalRead(HX_DT);
    digitalWrite(HX_SCK, LOW);
    delayMicroseconds(1);
  }
  // Extra pulses select the NEXT conversion: 1 = ch A gain 128, 2 = ch B gain 32, 3 = ch A gain 64.
  for (int i = 0; i < HX_EXTRA_PULSES; i++) {
    digitalWrite(HX_SCK, HIGH);
    delayMicroseconds(1);
    digitalWrite(HX_SCK, LOW);
    delayMicroseconds(1);
  }
  interrupts();
  if (raw & 0x800000) raw |= 0xFF000000; // sign-extend 24-bit two's complement
  value = (int32_t)raw;
  return true;
}

bool hxAverage(long &avg, int n) {
  long long sum = 0;
  for (int i = 0; i < n; i++) {
    long v;
    if (!hxRead(v)) return false;
    sum += v;
  }
  avg = sum / n;
  return true;
}

void tare() {
  if (hxAverage(offset, 20)) Serial.printf("Tared: offset = %ld\n", offset);
  else Serial.println("Tare failed: HX711 not responding");
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("LoadCellTest: HX711 SCK=GPIO52 DT=GPIO50");
  pinMode(HX_SCK, OUTPUT);
  digitalWrite(HX_SCK, LOW);
  pinMode(HX_DT, INPUT);
  delay(500);                           // let the HX711 settle after power-up
  long dummy;
  hxRead(dummy);                        // first conversion after power-up is always ch A; discard it
  tare();
}

void loop() {
  if (Serial.available() && Serial.read() == 't') tare();

  long v;
  if (hxAverage(v, 4)) {
    Serial.printf("raw %9ld   tared %9ld\n", v, v - offset);
  } else {
    Serial.printf("HX711 not ready (DT=%d) - check VCC/GND/DT/SCK wiring\n", digitalRead(HX_DT));
    delay(500);
  }
}
