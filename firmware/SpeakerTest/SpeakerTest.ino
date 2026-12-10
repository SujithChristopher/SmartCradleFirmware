// Speaker test: signal on GPIO4 (SmartElex digital speaker module, 8002-type amp).
// Each cycle: frequency sweep (find loudest pitch), then a short melody, then a pause.

const int SPK_PIN = 4;

void note(int freq, int ms) {
  if (freq > 0) tone(SPK_PIN, freq);
  delay(ms);
  noTone(SPK_PIN);
  delay(30);
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("SpeakerTest: signal on GPIO4");
}

void loop() {
  Serial.println("1) sweep 500-6000 Hz");
  for (int f = 500; f <= 6000; f += 500) {
    Serial.printf("  %d Hz\n", f);
    note(f, 600);
  }

  Serial.println("2) melody (Twinkle Twinkle)");
  const int C = 523, D = 587, E = 659, F = 698, G = 784, A = 880;
  const int tune[] = {C, C, G, G, A, A, G, 0, F, F, E, E, D, D, C};
  const int len[]  = {300,300,300,300,300,300,600,150,300,300,300,300,300,300,600};
  for (int i = 0; i < 15; i++) note(tune[i], len[i]);

  Serial.println("-- pause 3 s --\n");
  delay(3000);
}
