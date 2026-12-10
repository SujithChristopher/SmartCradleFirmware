// BleSpike (throwaway): does BLE work on the FireBeetle 2 ESP32-P4 through the onboard C6
// (esp-hosted), at the same time as Wi-Fi? Advertises "SmartCradle-BLE" with one service:
// a readable/writable characteristic ("hello from cradle") and a notify counter every second.
// Build: --fqbn esp32:esp32:dfrobot_firebeetle2_esp32p4:PartitionScheme=huge_app --libraries .\libraries
#include <Arduino.h>
#include <BLE.h>
#include <WiFi.h>
#include <wifi_secrets.h>

static const BLEUUID SVC_UUID("5c0a0001-7a1e-4f6b-9c2d-3e1b8a4d0c01");
static const BLEUUID MSG_UUID("5c0a0002-7a1e-4f6b-9c2d-3e1b8a4d0c01");
static const BLEUUID CNT_UUID("5c0a0003-7a1e-4f6b-9c2d-3e1b8a4d0c01");
BLECharacteristic msgChr, cntChr;
uint32_t counter = 0, lastNotify = 0;

void onConnect(BLEServer, const BLEConnInfo &c) {
  Serial.printf("BLE client connected: %s MTU %d\n", c.getAddress().toString().c_str(), c.getMTU());
}
void onDisconnect(BLEServer s, const BLEConnInfo &, uint8_t reason) {
  Serial.printf("BLE client disconnected (0x%02X)\n", reason);
  s.startAdvertising();
}

void setup() {
  Serial.begin(115200);
  for (uint32_t t = millis(); !Serial && millis() - t < 3000;) delay(10);
  Serial.println("\n=== BleSpike ===");

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  for (uint32_t t = millis(); WiFi.status() != WL_CONNECTED && millis() - t < 15000;) delay(200);
  Serial.printf("Wi-Fi: %s  IP %s\n", WiFi.status() == WL_CONNECTED ? "connected" : "NOT connected",
                WiFi.localIP().toString().c_str());

  BTStatus st = BLE.begin("SmartCradle-BLE");
  Serial.printf("BLE.begin: %s  stack=%s hosted=%d\n", st ? "OK" : st.toString(), BLE.getStackName(),
                BLE.isHostedBLE());
  if (!st) return;
  BLEServer server = BLE.createServer();
  server.onConnect(onConnect);
  server.onDisconnect(onDisconnect);
  BLEService svc = server.createService(SVC_UUID);
  msgChr = svc.createCharacteristic(MSG_UUID, BLEProperty::Read | BLEProperty::Write,
                                    BLEPermission::ReadWriteOpen);
  msgChr.setValue("hello from cradle");
  msgChr.onWrite([](BLECharacteristic c, const BLEConnInfo &) {
    Serial.printf("BLE write: \"%s\"\n", c.getStringValue().c_str());
  });
  cntChr = svc.createCharacteristic(CNT_UUID, BLEProperty::Read | BLEProperty::Notify,
                                    BLEPermission::ReadOpen);
  if (!cntChr) Serial.println("counter characteristic FAILED");
  BTStatus ss = server.start();
  Serial.printf("server.start: %s\n", ss ? "OK" : ss.toString());
  BLEAdvertising adv = BLE.getAdvertising();
  adv.addServiceUUID(SVC_UUID);
  BTStatus a = adv.start();
  Serial.printf("Advertising: %s  address %s\n", a ? "OK" : a.toString(),
                BLE.getAddress().toString().c_str());
}

void loop() {
  if (cntChr && millis() - lastNotify >= 1000) {
    lastNotify = millis();
    counter++;
    cntChr.setValue((uint8_t *)&counter, sizeof counter);
    cntChr.notify();
  }
  if (millis() % 10000 < 5)
    Serial.printf("alive: Wi-Fi %s RSSI %d, counter %lu\n",
                  WiFi.status() == WL_CONNECTED ? "up" : "down", WiFi.RSSI(), (unsigned long)counter);
  delay(5);
}
