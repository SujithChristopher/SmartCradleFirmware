// Wi-Fi bring-up test: the ESP32-P4 has no radio; Wi-Fi goes through the onboard
// ESP32-C6 co-processor over SDIO (esp_hosted). Prints the host/slave firmware
// versions, connects, and reports IP + RSSI.
#include <Arduino.h>
#include <WiFi.h>
#include <wifi_secrets.h>

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("\n=== Wi-Fi (ESP32-C6 via esp_hosted) test ===");

  WiFi.mode(WIFI_STA);  // brings up esp_hosted
  uint32_t a, b, c;
  hostedGetHostVersion(&a, &b, &c);
  Serial.printf("esp_hosted host  : %lu.%lu.%lu\n", a, b, c);
  hostedGetSlaveVersion(&a, &b, &c);
  Serial.printf("esp_hosted slave : %lu.%lu.%lu (%s)\n", a, b, c, hostedGetSlaveTargetName());
  Serial.printf("slave update available: %s\n", hostedHasUpdate() ? "YES" : "no");

  Serial.printf("Connecting to '%s'", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    delay(500);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("CONNECTED ip=%s rssi=%d dBm channel=%d (%lu ms)\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI(), WiFi.channel(),
                  (unsigned long)(millis() - t0));
  } else {
    Serial.printf("FAILED status=%d\n", WiFi.status());
  }
}

void loop() {
  static uint32_t last = 0;
  if (millis() - last > 5000) {
    last = millis();
    Serial.printf("status=%d ip=%s rssi=%d\n", WiFi.status(), WiFi.localIP().toString().c_str(), WiFi.RSSI());
  }
}
