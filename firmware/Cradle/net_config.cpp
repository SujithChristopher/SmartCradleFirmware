// Wi-Fi network: saved in NVS (Preferences "net": ssid, pass), switched safely at run time.
//
// Boot: the saved network first, then the compiled-in WIFI_SSID (wifi_secrets.h), 20 s each.
// Switch (netApply, from BLE or the USB bench command): NetSwitch (setup_logic.h) decides; the
// "net" task does the Wi-Fi calls, saves the new network on success and goes back to the previous
// one on failure. It also runs the network scans for the BLE "networks" characteristic.
#include <Preferences.h>
#include <WiFi.h>
#include <wifi_secrets.h>
#include "cradle.h"
#include "setup_logic.h"

using cradle::NetAction;
using cradle::NetPhase;

static SemaphoreHandle_t s_mx;
static cradle::NetSwitch s_sw;
static char s_cur_ssid[33], s_cur_pass[65];  // the network in use (revert target)
static void (*s_listener)() = nullptr;
static volatile bool s_switch_ok = false;  // set on a saved switch, taken by the controller

static cradle::NetEntry s_scan[24];
static size_t s_scan_n = 0;
static uint32_t s_scan_ms = 0;
static bool s_scan_have = false, s_scan_req = false, s_scan_running = false;

// Status codes only count as final this long after WiFi.begin (they flicker while connecting).
static const uint32_t kTrustStatusMs = 8000;
static uint32_t s_begin_ms = 0;

struct Lock {
  Lock() { xSemaphoreTake(s_mx, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_mx); }
};

static void setCurrent(const char *ssid, const char *pass) {
  strlcpy(s_cur_ssid, ssid, sizeof s_cur_ssid);
  strlcpy(s_cur_pass, pass, sizeof s_cur_pass);
}

static bool tryConnect(const char *ssid, const char *pass, uint32_t timeout_ms) {
  Serial.printf("Connecting to '%s'", ssid);
  WiFi.disconnect();
  WiFi.begin(ssid, pass);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeout_ms) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();
  return WiFi.status() == WL_CONNECTED;
}

static void netTask(void *) {
  NetPhase last = NetPhase::Idle;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(100));
    NetAction a;
    char ssid[33], pass[65], prev_ssid[33], prev_pass[65];
    {
      Lock l;
      const wl_status_t st = WiFi.status();
      const bool trust = millis() - s_begin_ms >= kTrustStatusMs;
      s_sw.step(st == WL_CONNECTED, trust && st == WL_CONNECT_FAILED, trust && st == WL_NO_SSID_AVAIL,
                millis());
      a = s_sw.takeAction();
      strlcpy(ssid, s_sw.ssid(), sizeof ssid);
      strlcpy(pass, s_sw.password(), sizeof pass);
      strlcpy(prev_ssid, s_cur_ssid, sizeof prev_ssid);
      strlcpy(prev_pass, s_cur_pass, sizeof prev_pass);
    }
    switch (a) {
      case NetAction::BeginNew:
        logf("NET switching to '%s'", ssid);
        WiFi.disconnect();
        WiFi.begin(ssid, pass);
        s_begin_ms = millis();
        break;
      case NetAction::SaveNew: {
        Preferences p;
        p.begin("net", false);
        p.putString("ssid", ssid);
        p.putString("pass", pass);
        p.end();
        {
          Lock l;
          setCurrent(ssid, pass);
        }
        s_switch_ok = true;
        logf("NET connected to '%s' ip %s (saved)", ssid, WiFi.localIP().toString().c_str());
        break;
      }
      case NetAction::RevertOld: {
        const char *err;
        {
          Lock l;
          err = s_sw.error();
        }
        logf("NET switch to '%s' failed (%s), back to '%s'", ssid, err, prev_ssid);
        WiFi.disconnect();
        WiFi.begin(prev_ssid, prev_pass);
        break;
      }
      case NetAction::None: break;
    }

    // Network scan for BLE (async; never during a switch).
    bool start_scan = false;
    {
      Lock l;
      if (s_scan_req && !s_scan_running && s_sw.phase() != NetPhase::Connecting) {
        s_scan_req = false;
        s_scan_running = start_scan = true;
      }
    }
    if (start_scan) WiFi.scanNetworks(true);
    if (s_scan_running) {
      int16_t n = WiFi.scanComplete();
      if (n != WIFI_SCAN_RUNNING) {
        Lock l;
        s_scan_n = 0;
        for (int16_t i = 0; i >= 0 && i < n && s_scan_n < 24; i++) {
          cradle::NetEntry &e = s_scan[s_scan_n++];
          strlcpy(e.ssid, WiFi.SSID(i).c_str(), sizeof e.ssid);
          e.rssi = (int8_t)WiFi.RSSI(i);
          e.open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
        }
        if (n >= 0) WiFi.scanDelete();
        s_scan_ms = millis();
        s_scan_have = true;
        s_scan_running = false;
      }
    }

    NetPhase ph;
    {
      Lock l;
      ph = s_sw.phase();
    }
    if (ph != last) {
      last = ph;
      if (s_listener) s_listener();
    }
  }
}

void netBegin() {
  s_mx = xSemaphoreCreateMutex();
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // power save adds 100+ ms latency and kills throughput
  WiFi.setAutoReconnect(true);

  Preferences p;
  p.begin("net", true);
  String ssid = p.getString("ssid", ""), pass = p.getString("pass", "");
  p.end();

  bool ok = false;
  if (ssid.length()) {
    ok = tryConnect(ssid.c_str(), pass.c_str(), 20000);
    if (ok) setCurrent(ssid.c_str(), pass.c_str());
  }
  if (!ok) {
    ok = tryConnect(WIFI_SSID, WIFI_PASSWORD, 20000);
    if (ok) setCurrent(WIFI_SSID, WIFI_PASSWORD);
  }
  if (!ok) {
    // Keep retrying the most recent choice in the background (auto-reconnect).
    if (ssid.length()) setCurrent(ssid.c_str(), pass.c_str());
    else setCurrent(WIFI_SSID, WIFI_PASSWORD);
    WiFi.disconnect();
    WiFi.begin(s_cur_ssid, s_cur_pass);
    Serial.printf("Wi-Fi: not connected yet (retrying '%s')\n", s_cur_ssid);
  } else {
    Serial.printf("Wi-Fi OK ip=%s ssid=%s rssi=%d dBm\n", WiFi.localIP().toString().c_str(), s_cur_ssid,
                  WiFi.RSSI());
  }
  xTaskCreatePinnedToCore(netTask, "net", 4096, nullptr, 2, nullptr, 0);
}

const char *netApply(const char *ssid, size_t ssid_len, const char *pwd, size_t pwd_len, cradle::State st) {
  if (!s_mx) return "wifi not started";
  const char *err;
  {
    Lock l;
    s_sw.setSsid(ssid, ssid_len);
    s_sw.setPassword(pwd, pwd_len);
    err = s_sw.apply(st, millis());
  }
  if (err && s_listener) s_listener();  // refusals are a result too
  return err;
}

size_t netResultJson(char *buf, size_t cap) {
  if (!s_mx) return cradle::formatResult(buf, cap, cradle::NetSwitch(), "");
  Lock l;
  String ip = WiFi.localIP().toString();
  return cradle::formatResult(buf, cap, s_sw, ip.c_str());
}

size_t netScanJson(char *buf, size_t cap, uint32_t max_age_ms) {
  if (!s_mx) return cradle::formatNetworks(buf, cap, nullptr, 0);
  static cradle::NetEntry copy[24];  // static: callers include the NimBLE host task (small stack)
  Lock l;
  if (!s_scan_have || millis() - s_scan_ms > max_age_ms) s_scan_req = true;
  memcpy(copy, s_scan, s_scan_n * sizeof copy[0]);
  return cradle::formatNetworks(buf, cap, copy, s_scan_n);
}

void netResultListener(void (*fn)()) { s_listener = fn; }

const char *netCurrentSsid() { return s_cur_ssid; }

void netForget() {
  Preferences p;
  p.begin("net", false);
  p.remove("ssid");
  p.remove("pass");
  p.end();
}

bool netTakeSwitchOk() {
  bool v = s_switch_ok;
  s_switch_ok = false;
  return v;
}
