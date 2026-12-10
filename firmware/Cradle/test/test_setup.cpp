// Setup mode (long reset press), network switch, BLE JSON and PIN (setup_logic.h).
#include <cstring>
#include <string>
#include "check.h"
#include "setup_logic.h"

using namespace cradle;

// Steps a SetupWindow every 50 ms like the controller tick.
struct Win {
  SetupWindow w;
  uint32_t now = 1000;
  bool pressed = false;
  State st = State::Idle;
  int opens = 0;
  Win() { tick(); }  // first step at boot
  void tick() { opens += w.step(pressed, st, now) ? 1 : 0; }
  void run(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 50) {
      now += 50;
      tick();
    }
  }
};

TEST(hold_5s_in_idle_opens) {
  Win x;
  x.pressed = true;
  x.now += 50;
  x.tick();           // press edge at t0
  x.run(4900);        // t0 + 4900
  CHECK(!x.w.isOpen());
  x.run(50);          // t0 + 4950
  CHECK(!x.w.isOpen());
  x.run(50);          // t0 + 5000
  CHECK(x.w.isOpen());
  CHECK_EQ(x.opens, 1);
  x.run(10000);       // still held: no second open
  CHECK_EQ(x.opens, 1);
}

TEST(held_from_boot_does_not_open) {
  SetupWindow w;
  uint32_t now = 1000;
  w.step(true, State::Idle, now);  // held at the very first step
  for (int i = 0; i < 200; i++) w.step(true, State::Idle, now += 50);  // 10 s
  CHECK(!w.isOpen());
  w.step(false, State::Idle, now += 50);
  w.step(true, State::Idle, now += 50);
  for (int i = 0; i < 100; i++) w.step(true, State::Idle, now += 50);
  CHECK(w.isOpen());
}

TEST(hold_cancelled_when_state_leaves_idle) {
  Win x;
  x.pressed = true;
  x.run(3000);
  x.st = State::Unlocked;
  x.run(3000);
  CHECK(!x.w.isOpen());
  x.st = State::Idle;  // back in IDLE but still the same hold: needs a new press
  x.run(6000);
  CHECK(!x.w.isOpen());
}

TEST(hold_outside_idle_ignored) {
  Win x;
  x.st = State::Retrieval;
  x.pressed = true;
  x.run(10000);
  CHECK(!x.w.isOpen());
  CHECK_EQ(x.opens, 0);
}

TEST(window_closes_after_5_min) {
  Win x;
  x.w.open(x.now);
  CHECK(x.w.isOpen());
  CHECK_EQ(x.w.remainingMs(x.now), SetupWindow::kWindowMs);
  x.run(SetupWindow::kWindowMs - 50);
  CHECK(x.w.isOpen());
  x.run(50);
  CHECK(!x.w.isOpen());
  CHECK_EQ(x.w.remainingMs(x.now), 0u);
}

TEST(close_soon_after_success) {
  Win x;
  x.w.open(x.now);
  x.run(1000);
  x.w.closeSoon(x.now);
  x.run(SetupWindow::kCloseAfterOkMs - 50);
  CHECK(x.w.isOpen());
  x.run(50);
  CHECK(!x.w.isOpen());
}

TEST(usb_open) {
  Win x;
  x.st = State::BabyInside;  // the USB command is a bench tool; the hold rule is for the button
  x.w.open(x.now);
  CHECK(x.w.isOpen());
}

// --- NetSwitch ---

static NetSwitch ready(const char *ssid, const char *pwd) {
  NetSwitch s;
  s.setSsid(ssid, strlen(ssid));
  s.setPassword(pwd, strlen(pwd));
  return s;
}

TEST(apply_refused_unless_idle) {
  NetSwitch s = ready("Hope", "password1");
  CHECK_EQ(std::string(s.apply(State::BabyInside, 0)), std::string("box busy"));
  CHECK(s.phase() == NetPhase::Failed);
  CHECK_EQ(std::string(s.error()), std::string("box busy"));
  CHECK(s.takeAction() == NetAction::None);
}

TEST(apply_rejects_short_password) {
  NetSwitch s = ready("Hope", "abc");
  CHECK_EQ(std::string(s.apply(State::Idle, 0)), std::string("bad password"));
  CHECK(s.takeAction() == NetAction::None);
  NetSwitch open = ready("Hope", "");
  CHECK(open.apply(State::Idle, 0) == nullptr);
  NetSwitch eight = ready("Hope", "12345678");
  CHECK(eight.apply(State::Idle, 0) == nullptr);
  std::string p63(63, 'a'), p64(64, 'a');
  NetSwitch s63 = ready("Hope", p63.c_str());
  CHECK(s63.apply(State::Idle, 0) == nullptr);
  NetSwitch s64 = ready("Hope", p64.c_str());
  CHECK_EQ(std::string(s64.apply(State::Idle, 0)), std::string("bad password"));
}

TEST(apply_rejects_bad_ssid) {
  NetSwitch e = ready("", "password1");
  CHECK_EQ(std::string(e.apply(State::Idle, 0)), std::string("bad ssid"));
  std::string s33(33, 'x');
  NetSwitch l = ready(s33.c_str(), "password1");
  CHECK_EQ(std::string(l.apply(State::Idle, 0)), std::string("bad ssid"));
  std::string s32(32, 'x');
  NetSwitch ok = ready(s32.c_str(), "password1");
  CHECK(ok.apply(State::Idle, 0) == nullptr);
}

TEST(apply_while_connecting_refused) {
  NetSwitch s = ready("Hope", "password1");
  CHECK(s.apply(State::Idle, 0) == nullptr);
  CHECK(s.phase() == NetPhase::Connecting);
  CHECK_EQ(std::string(s.apply(State::Idle, 100)), std::string("already switching"));
  CHECK(s.phase() == NetPhase::Connecting);  // the running switch carries on
}

TEST(switch_success_saves) {
  NetSwitch s = ready("Hope", "password1");
  s.apply(State::Idle, 0);
  CHECK(s.takeAction() == NetAction::BeginNew);
  CHECK(s.takeAction() == NetAction::None);
  s.step(false, false, false, 3000);
  CHECK(s.phase() == NetPhase::Connecting);
  s.step(true, false, false, 4000);
  CHECK(s.phase() == NetPhase::Connected);
  CHECK(s.takeAction() == NetAction::SaveNew);
  CHECK_EQ(std::string(s.ssid()), std::string("Hope"));
  CHECK_EQ(std::string(s.password()), std::string("password1"));
}

TEST(switch_timeout_reverts) {
  NetSwitch s = ready("Hope", "password1");
  s.apply(State::Idle, 1000);
  s.takeAction();
  s.step(false, false, false, 1000 + NetSwitch::kTimeoutMs - 1);
  CHECK(s.phase() == NetPhase::Connecting);
  s.step(false, false, false, 1000 + NetSwitch::kTimeoutMs);
  CHECK(s.phase() == NetPhase::Failed);
  CHECK_EQ(std::string(s.error()), std::string("timeout"));
  CHECK(s.takeAction() == NetAction::RevertOld);
}

TEST(switch_wrong_password_reverts) {
  NetSwitch s = ready("Hope", "password1");
  s.apply(State::Idle, 0);
  s.takeAction();
  s.step(false, true, false, 2000);
  CHECK(s.phase() == NetPhase::Failed);
  CHECK_EQ(std::string(s.error()), std::string("wrong password"));
  CHECK(s.takeAction() == NetAction::RevertOld);
}

TEST(switch_not_found_reverts) {
  NetSwitch s = ready("Hope", "password1");
  s.apply(State::Idle, 0);
  s.takeAction();
  s.step(false, false, true, 2000);
  CHECK_EQ(std::string(s.error()), std::string("not found"));
  CHECK(s.takeAction() == NetAction::RevertOld);
  // after a failure a new apply is accepted
  CHECK(s.apply(State::Idle, 5000) == nullptr);
}

// --- JSON ---

static NetEntry ent(const char *ssid, int8_t rssi, bool open = false) {
  NetEntry e{};
  strncpy(e.ssid, ssid, sizeof e.ssid - 1);
  e.rssi = rssi;
  e.open = open;
  return e;
}

TEST(networks_sorted_dedup_max12) {
  NetEntry e[16];
  size_t n = 0;
  e[n++] = ent("B", -70);
  e[n++] = ent("A", -40, true);
  e[n++] = ent("B", -50);  // duplicate, stronger: kept
  e[n++] = ent("", -30);   // hidden: dropped
  for (int i = 0; i < 12; i++) {
    char s[8];
    snprintf(s, sizeof s, "N%02d", i);
    e[n++] = ent(s, (int8_t)(-80 - i));
  }
  char buf[512];
  formatNetworks(buf, sizeof buf, e, n);
  std::string j(buf);
  const std::string head = "[{\"ssid\":\"A\",\"rssi\":-40,\"open\":true},{\"ssid\":\"B\",\"rssi\":-50,\"open\":false}";
  CHECK_EQ(j.substr(0, head.size()), head);
  CHECK(j.find("\"rssi\":-70") == std::string::npos);
  CHECK(j.find("\"ssid\":\"\"") == std::string::npos);
  CHECK(j.find("N09") != std::string::npos);   // 12 entries: A, B, N00..N09
  CHECK(j.find("N10") == std::string::npos);
  CHECK_EQ(j.back(), ']');
}

TEST(networks_truncated_to_fit) {
  NetEntry e[3] = {ent("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", -40), ent("BBBBBBBBBBBBBBBBBBBBBBBBBBBBBB", -50),
                   ent("CCCCCCCCCCCCCCCCCCCCCCCCCCCCCC", -60)};
  char buf[120];
  size_t len = formatNetworks(buf, sizeof buf, e, 3);
  std::string j(buf);
  CHECK_EQ(len, j.size());
  CHECK(len < sizeof buf);
  CHECK(j.find("AAAA") != std::string::npos);
  CHECK(j.find("CCCC") == std::string::npos);
  CHECK_EQ(j.front(), '[');
  CHECK_EQ(j.back(), ']');
  CHECK(j.substr(j.size() - 2) == "}]");  // ends on a whole entry
}

TEST(networks_empty) {
  char buf[16];
  CHECK_EQ(formatNetworks(buf, sizeof buf, nullptr, 0), (size_t)2);
  CHECK_EQ(std::string(buf), std::string("[]"));
}

TEST(json_escapes_ssid) {
  const char ssid[] = "Ca\xC3\xA9 \"Hope\"\\x\x01";
  NetSwitch s = ready(ssid, "password1");
  s.apply(State::Idle, 0);
  char buf[256];
  formatResult(buf, sizeof buf, s, "");
  CHECK_EQ(std::string(buf),
           std::string("{\"state\":\"connecting\",\"ssid\":\"Ca\xC3\xA9 \\\"Hope\\\"\\\\x\\u0001\"}"));
  NetEntry e[1] = {ent(ssid, -40)};
  formatNetworks(buf, sizeof buf, e, 1);
  CHECK(std::string(buf).find("\\\"Hope\\\"\\\\x\\u0001") != std::string::npos);
}

TEST(result_json_states) {
  char buf[256];
  NetSwitch idle;
  formatResult(buf, sizeof buf, idle, "");
  CHECK_EQ(std::string(buf), std::string("{\"state\":\"idle\"}"));
  NetSwitch s = ready("Hope", "password1");
  s.apply(State::Idle, 0);
  s.takeAction();
  s.step(true, false, false, 10);
  formatResult(buf, sizeof buf, s, "192.168.1.40");
  CHECK_EQ(std::string(buf), std::string("{\"state\":\"connected\",\"ssid\":\"Hope\",\"ip\":\"192.168.1.40\"}"));
  NetSwitch f = ready("Hope", "password1");
  f.apply(State::Idle, 0);
  f.takeAction();
  f.step(false, true, false, 10);
  formatResult(buf, sizeof buf, f, "");
  CHECK_EQ(std::string(buf),
           std::string("{\"state\":\"failed\",\"ssid\":\"Hope\",\"error\":\"wrong password\"}"));
}

TEST(pin_range) {
  CHECK_EQ(pinFromRandom(0), 100000u);
  CHECK_EQ(pinFromRandom(899999), 999999u);
  CHECK_EQ(pinFromRandom(900000), 100000u);
  CHECK_EQ(pinFromRandom(0xFFFFFFFFu), 100000u + 0xFFFFFFFFu % 900000u);
}
