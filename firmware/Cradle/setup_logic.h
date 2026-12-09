// Setup mode and Wi-Fi network change over BLE (no hardware access; unit-tested on the PC).
//
//   SetupWindow: holding reset 5 s while IDLE opens setup mode for 5 minutes (the BLE service
//                only advertises while it is open). A hold that began at boot, or outside IDLE,
//                or that sees the state leave IDLE, never opens it.
//   NetSwitch:   the switch to a new network: validated apply (IDLE only), then the adapter
//                reports Wi-Fi status until connected (save) or failed (revert to the old one).
//   formatNetworks / formatResult: the JSON the BLE characteristics serve.
// Design: docs/superpowers/specs/2026-12-09-tablet-app-design.md
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "cradle_logic.h"

namespace cradle {

class SetupWindow {
 public:
  static const uint32_t kHoldMs = 5000, kWindowMs = 300000, kCloseAfterOkMs = 30000;
  // Call every controller tick. Returns true on the tick the window opens.
  bool step(bool reset_pressed, State st, uint32_t now_ms);
  void open(uint32_t now_ms);       // USB "setup"
  void closeSoon(uint32_t now_ms);  // after a successful switch
  bool isOpen() const { return open_; }
  uint32_t remainingMs(uint32_t now_ms) const;

 private:
  bool first_ = true, prev_ = false, holding_ = false, open_ = false;
  uint32_t hold_start_ = 0, close_at_ = 0;
};

enum class NetPhase : uint8_t { Idle, Connecting, Connected, Failed };
enum class NetAction : uint8_t { None, BeginNew, SaveNew, RevertOld };

class NetSwitch {
 public:
  static const uint32_t kTimeoutMs = 20000;
  void setSsid(const char *s, size_t n);
  void setPassword(const char *p, size_t n);
  // nullptr = accepted (phase Connecting), else "box busy" | "bad ssid" | "bad password" |
  // "already switching".
  const char *apply(State st, uint32_t now_ms);
  NetAction takeAction();  // the adapter's next job (BeginNew once after apply, ...)
  void step(bool wifi_connected, bool wrong_password, bool not_found, uint32_t now_ms);
  NetPhase phase() const { return phase_; }
  const char *ssid() const { return ssid_; }
  const char *password() const { return pwd_; }
  const char *error() const { return error_; }

 private:
  char ssid_[33] = "", pwd_[65] = "";
  size_t ssid_len_ = 0, pwd_len_ = 0;
  bool ssid_too_long_ = false, pwd_too_long_ = false;
  NetPhase phase_ = NetPhase::Idle;
  NetAction action_ = NetAction::None;
  const char *error_ = "";
  uint32_t started_ms_ = 0;
};

struct NetEntry {
  char ssid[33];
  int8_t rssi;
  bool open;
};

// Strongest first, no hidden/duplicate SSIDs, at most 12, only whole entries that fit; always
// valid JSON ("[]" at least). Sorts and compacts `e` in place. Returns the length written.
size_t formatNetworks(char *buf, size_t cap, NetEntry *e, size_t n);
// {"state":"idle|connecting|connected|failed","ssid":..,"ip":.. (connected),"error":.. (failed)}
size_t formatResult(char *buf, size_t cap, const NetSwitch &s, const char *ip);

uint32_t pinFromRandom(uint32_t r);  // 100000..999999

}  // namespace cradle
