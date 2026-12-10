// BLE service for changing the box's Wi-Fi network from the tablet app.
//
// The stack starts at boot (BLE over the onboard C6, esp-hosted) but advertises only while setup
// mode is open (reset held 5 s in IDLE, or USB "setup"; see setup_logic.h). Every characteristic
// needs a passkey-authenticated, encrypted link: the tablet pairs once with the box's 6-digit PIN
// (NVS "net"/"pin", printed by USB "status", on a label on the box).
//
//   5c0a1001 networks  read          JSON list of networks the box sees (rescanned if > 10 s old)
//   5c0a1002 ssid      write         new network name (1..32 bytes)
//   5c0a1003 password  write         new password (0 or 8..63 bytes), never readable
//   5c0a1004 apply     write         any write starts the switch (IDLE only)
//   5c0a1005 result    read, notify  {"state":"idle|connecting|connected|failed",...}
#include <BLE.h>
#include <Preferences.h>
#include "cradle.h"
#include "setup_logic.h"

#define UUID(x) BLEUUID("5c0a" x "-7a1e-4f6b-9c2d-3e1b8a4d0c01")

static BLEServer s_server;
static BLECharacteristic s_nets, s_ssid, s_pass, s_apply, s_result;
static bool s_ready = false, s_open = false;
static volatile int8_t s_req = -1;         // 1 = open, 0 = close (from the controller)
static volatile bool s_result_dirty = false;
static uint32_t s_pin = 0;
static char s_name[20] = "SmartCradle";

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_new_ssid[33], s_new_pass[64];
static size_t s_new_ssid_len = 0, s_new_pass_len = 0;

static uint32_t loadOrMakePin() {
  Preferences p;
  p.begin("net", false);
  uint32_t pin = p.getUInt("pin", 0);
  if (pin < 100000 || pin > 999999) {
    pin = cradle::pinFromRandom(esp_random());
    p.putUInt("pin", pin);
  }
  p.end();
  return pin;
}

// Copies a written value; an over-long one keeps len = cap + 1 so NetSwitch rejects it.
static void copyWrite(BLECharacteristic &c, char *dst, size_t cap, size_t *len) {
  size_t n = 0;
  const uint8_t *v = c.getValue(&n);
  portENTER_CRITICAL(&s_mux);
  if (n > cap) {
    *len = cap + 1;
  } else {
    memcpy(dst, v, n);
    *len = n;
  }
  portEXIT_CRITICAL(&s_mux);
}

static void onApply(BLECharacteristic &, const BLEConnInfo &) {
  char ssid[33], pass[64];
  size_t sl, pl;
  portENTER_CRITICAL(&s_mux);
  sl = s_new_ssid_len;
  pl = s_new_pass_len;
  memcpy(ssid, s_new_ssid, sl <= 32 ? sl : 0);
  memcpy(pass, s_new_pass, pl <= 63 ? pl : 0);
  portEXIT_CRITICAL(&s_mux);
  ControllerSnapshot c;
  controllerSnapshot(&c);
  // Lengths past the buffers make NetSwitch answer "bad ssid"/"bad password" without reading them.
  static const char kLong[65] = "................................................................";
  const char *err = netApply(sl <= 32 ? ssid : kLong, sl, pl <= 63 ? pass : kLong, pl, c.state);
  logf("SETUP apply over BLE: %s", err ? err : "switching");
}

static void bleTask(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(100));
    int8_t req = s_req;
    if (req >= 0) {
      s_req = -1;
      BLEAdvertising adv = BLE.getAdvertising();
      if (req == 1 && !s_open) {
        char buf[16];
        netScanJson(buf, sizeof buf, 0);  // start a fresh scan for the "networks" read
        s_server.advertiseOnDisconnect(true);
        BTStatus st = adv.start();
        s_open = true;
        Serial.printf("BLE setup: advertising %s (%s)\n", s_name, st ? "ok" : st.toString());
      } else if (req == 0 && s_open) {
        s_server.advertiseOnDisconnect(false);
        adv.stop();
        for (const BLEConnInfo &c : s_server.getConnections()) s_server.disconnect(c.getHandle());
        s_open = false;
        Serial.println("BLE setup: closed");
      }
    }
    if (s_result_dirty) {
      s_result_dirty = false;
      char j[256];
      size_t n = netResultJson(j, sizeof j);
      s_result.setValue((const uint8_t *)j, n);
      if (s_result.getSubscribedCount() > 0) s_result.notify();
    }
  }
}

void bleSetupBegin() {
  s_pin = loadOrMakePin();
  BTStatus st = BLE.begin("SmartCradle");
  if (!st) {
    Serial.printf("BLE: init failed (%s), Wi-Fi change over BLE unavailable\n", st.toString());
    return;
  }
  String addr = BLE.getAddress().toString();  // "aa:bb:cc:dd:ee:ff"
  addr.replace(":", "");
  addr.toUpperCase();
  snprintf(s_name, sizeof s_name, "SmartCradle-%s", addr.substring(addr.length() - 4).c_str());

  BLESecurity sec = BLE.getSecurity();
  sec.setStaticPassKey(s_pin);
  sec.setIOCapability(BLEIOCapability::DisplayOnly);
  sec.setAuthenticationMode(true, true, true);  // bonding, MITM, secure connections
  sec.onAuthenticationComplete([](const BLEConnInfo &conn, bool ok) {
    logf("SETUP pairing %s (%s)", ok ? "ok" : "FAILED", conn.getAddress().toString().c_str());
  });
  sec.onPassKeyDisplay([](const BLEConnInfo &, uint32_t) { Serial.println("BLE: pairing started (PIN asked)"); });

  s_server = BLE.createServer();
  BLEService svc = s_server.createService(UUID("1000"));
  s_nets = svc.createCharacteristic(UUID("1001"), BLEProperty::Read, BLEPermission::ReadAuthenticated);
  s_ssid = svc.createCharacteristic(UUID("1002"), BLEProperty::Write, BLEPermission::WriteAuthenticated);
  s_pass = svc.createCharacteristic(UUID("1003"), BLEProperty::Write, BLEPermission::WriteAuthenticated);
  s_apply = svc.createCharacteristic(UUID("1004"), BLEProperty::Write, BLEPermission::WriteAuthenticated);
  s_result = svc.createCharacteristic(UUID("1005"), BLEProperty::Read | BLEProperty::Notify,
                                      BLEPermission::ReadAuthenticated);
  if (!s_nets || !s_ssid || !s_pass || !s_apply || !s_result) {
    Serial.println("BLE: creating the setup characteristics failed");
    return;
  }
  // Read handlers run on the NimBLE host task (4 KB stack): keep big buffers off its stack.
  s_nets.onRead([](BLECharacteristic &c, const BLEConnInfo &) {
    static char j[512];
    size_t n = netScanJson(j, sizeof j, 10000);
    c.setValue((const uint8_t *)j, n);
  });
  s_result.onRead([](BLECharacteristic &c, const BLEConnInfo &) {
    static char j[256];
    size_t n = netResultJson(j, sizeof j);
    c.setValue((const uint8_t *)j, n);
  });
  s_ssid.onWrite([](BLECharacteristic &c, const BLEConnInfo &) {
    copyWrite(c, s_new_ssid, 32, &s_new_ssid_len);
  });
  s_pass.onWrite([](BLECharacteristic &c, const BLEConnInfo &) {
    copyWrite(c, s_new_pass, 63, &s_new_pass_len);
  });
  s_apply.onWrite(onApply);
  netResultListener([] { s_result_dirty = true; });
  s_result_dirty = true;

  st = s_server.start();
  if (!st) {
    Serial.printf("BLE: server start failed (%s)\n", st.toString());
    return;
  }
  s_server.advertiseOnDisconnect(false);
  BLEAdvertising adv = BLE.getAdvertising();
  adv.addServiceUUID(UUID("1000"));
  adv.setName(s_name);
  s_ready = true;
  xTaskCreatePinnedToCore(bleTask, "blesetup", 4096, nullptr, 2, nullptr, 0);
  Serial.printf("BLE ready %s (not advertising)\n", s_name);
}

void bleSetupSetOpen(bool open) { s_req = open ? 1 : 0; }
bool bleSetupIsOpen() { return s_open; }
bool bleSetupReady() { return s_ready; }
uint32_t bleSetupPin() { return s_pin; }
const char *bleSetupName() { return s_name; }

void bleSetupNewPin() {
  Preferences p;
  p.begin("net", false);
  s_pin = cradle::pinFromRandom(esp_random());
  p.putUInt("pin", s_pin);
  p.end();
  if (s_ready) BLE.getSecurity().setStaticPassKey(s_pin);
}
