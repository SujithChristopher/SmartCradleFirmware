#include "setup_logic.h"
#include <stdio.h>
#include <string.h>

namespace cradle {

// --- SetupWindow ---

bool SetupWindow::step(bool reset_pressed, State st, uint32_t now_ms) {
  const bool edge = reset_pressed && !prev_ && !first_;
  first_ = false;
  prev_ = reset_pressed;

  if (open_ && (int32_t)(now_ms - close_at_) >= 0) open_ = false;

  if (!reset_pressed || st != State::Idle) holding_ = false;  // a new press is needed
  else if (edge) {
    holding_ = true;
    hold_start_ = now_ms;
  }
  if (holding_ && !open_ && now_ms - hold_start_ >= kHoldMs) {
    holding_ = false;
    open(now_ms);
    return true;
  }
  return false;
}

void SetupWindow::open(uint32_t now_ms) {
  open_ = true;
  close_at_ = now_ms + kWindowMs;
}

void SetupWindow::closeSoon(uint32_t now_ms) {
  if (open_) close_at_ = now_ms + kCloseAfterOkMs;
}

uint32_t SetupWindow::remainingMs(uint32_t now_ms) const {
  if (!open_ || (int32_t)(close_at_ - now_ms) <= 0) return 0;
  return close_at_ - now_ms;
}

// --- NetSwitch ---

void NetSwitch::setSsid(const char *s, size_t n) {
  ssid_too_long_ = n > 32;
  ssid_len_ = ssid_too_long_ ? 0 : n;
  memcpy(ssid_, s, ssid_len_);
  ssid_[ssid_len_] = 0;
}

void NetSwitch::setPassword(const char *p, size_t n) {
  pwd_too_long_ = n > 63;
  pwd_len_ = pwd_too_long_ ? 0 : n;
  memcpy(pwd_, p, pwd_len_);
  pwd_[pwd_len_] = 0;
}

const char *NetSwitch::apply(State st, uint32_t now_ms) {
  const char *err = nullptr;
  if (phase_ == NetPhase::Connecting) return "already switching";  // the running switch carries on
  if (st != State::Idle) err = "box busy";
  else if (ssid_too_long_ || ssid_len_ == 0 || memchr(ssid_, 0, ssid_len_)) err = "bad ssid";
  else if (pwd_too_long_ || (pwd_len_ > 0 && pwd_len_ < 8) || memchr(pwd_, 0, pwd_len_))
    err = "bad password";  // WPA2 needs 8..63; empty = open network
  if (err) {
    phase_ = NetPhase::Failed;
    error_ = err;
    action_ = NetAction::None;
    return err;
  }
  phase_ = NetPhase::Connecting;
  error_ = "";
  action_ = NetAction::BeginNew;
  started_ms_ = now_ms;
  return nullptr;
}

NetAction NetSwitch::takeAction() {
  NetAction a = action_;
  action_ = NetAction::None;
  return a;
}

void NetSwitch::step(bool wifi_connected, bool wrong_password, bool not_found, uint32_t now_ms) {
  if (phase_ != NetPhase::Connecting || action_ == NetAction::BeginNew) return;  // not begun yet
  const char *err = nullptr;
  if (wifi_connected) {
    phase_ = NetPhase::Connected;
    action_ = NetAction::SaveNew;
    return;
  }
  if (wrong_password) err = "wrong password";
  else if (not_found) err = "not found";
  else if (now_ms - started_ms_ >= kTimeoutMs) err = "timeout";
  if (err) {
    phase_ = NetPhase::Failed;
    error_ = err;
    action_ = NetAction::RevertOld;
  }
}

// --- JSON ---

namespace {

// Appends to buf[0..cap) (keeping room for the NUL); returns false when it does not fit.
struct Out {
  char *buf;
  size_t cap, len = 0;
  bool ok = true;
  void raw(const char *s, size_t n) {
    if (!ok || len + n + 1 > cap) {
      ok = false;
      return;
    }
    memcpy(buf + len, s, n);
    len += n;
    buf[len] = 0;
  }
  void raw(const char *s) { raw(s, strlen(s)); }
  void str(const char *s) {  // JSON string with quotes
    raw("\"", 1);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
      if (*p == '"' || *p == '\\') {
        char e[2] = {'\\', (char)*p};
        raw(e, 2);
      } else if (*p < 0x20) {
        char e[8];
        snprintf(e, sizeof e, "\\u%04x", *p);
        raw(e, 6);
      } else {
        raw((const char *)p, 1);
      }
    }
    raw("\"", 1);
  }
};

}  // namespace

size_t formatNetworks(char *buf, size_t cap, NetEntry *e, size_t n) {
  if (cap < 3) {
    if (cap) buf[0] = 0;
    return 0;
  }
  // insertion sort by rssi, strongest first
  for (size_t i = 1; i < n; i++)
    for (size_t j = i; j > 0 && e[j].rssi > e[j - 1].rssi; j--) {
      NetEntry t = e[j];
      e[j] = e[j - 1];
      e[j - 1] = t;
    }
  // compact: drop hidden and later (weaker) duplicates
  size_t m = 0;
  for (size_t i = 0; i < n; i++) {
    if (!e[i].ssid[0]) continue;
    bool dup = false;
    for (size_t k = 0; k < m && !dup; k++) dup = !strcmp(e[k].ssid, e[i].ssid);
    if (!dup) e[m++] = e[i];
  }
  if (m > 12) m = 12;

  strcpy(buf, "[");
  size_t len = 1;
  for (size_t i = 0; i < m; i++) {
    char tmp[200];
    Out o{tmp, sizeof tmp};
    if (i) o.raw(",");
    o.raw("{\"ssid\":");
    o.str(e[i].ssid);
    char num[48];
    snprintf(num, sizeof num, ",\"rssi\":%d,\"open\":%s}", e[i].rssi, e[i].open ? "true" : "false");
    o.raw(num);
    if (!o.ok || len + o.len + 2 > cap) break;  // room for "]" and NUL
    memcpy(buf + len, tmp, o.len);
    len += o.len;
  }
  buf[len++] = ']';
  buf[len] = 0;
  return len;
}

size_t formatResult(char *buf, size_t cap, const NetSwitch &s, const char *ip) {
  static const char *const kNames[] = {"idle", "connecting", "connected", "failed"};
  Out o{buf, cap};
  if (cap) buf[0] = 0;
  o.raw("{\"state\":\"");
  o.raw(kNames[(int)s.phase()]);
  o.raw("\"");
  if (s.ssid()[0]) {
    o.raw(",\"ssid\":");
    o.str(s.ssid());
  }
  if (s.phase() == NetPhase::Connected && ip && ip[0]) {
    o.raw(",\"ip\":");
    o.str(ip);
  }
  if (s.phase() == NetPhase::Failed) {
    o.raw(",\"error\":");
    o.str(s.error());
  }
  o.raw("}");
  if (!o.ok) {  // should not happen with a 256-byte buffer; keep it valid JSON
    if (cap >= 3) strcpy(buf, "{}");
    return cap >= 3 ? 2 : 0;
  }
  return o.len;
}

uint32_t pinFromRandom(uint32_t r) { return 100000u + r % 900000u; }

}  // namespace cradle
