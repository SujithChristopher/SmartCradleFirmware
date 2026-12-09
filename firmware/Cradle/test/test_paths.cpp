#include <string>
#include "check.h"
#include "fixture.h"

using namespace cradle;

static bool hasFault(const std::vector<Event> &ev, uint8_t code) {
  for (auto &e : ev)
    if (e.type == EventType::FaultRaised && e.fault == code) return true;
  return false;
}

static std::string lastCycleEnd(const std::vector<Event> &ev) {
  std::string r;
  for (auto &e : ev)
    if (e.type == EventType::CycleEnd) r = e.reason ? e.reason : "";
  return r;
}

TEST(unlock_window_expires) {
  Rig r;
  r.press(&Inputs::call_pressed);  // unlocked 100 ms into the press, 200 ms used
  r.run(300000);  // 5 min: nobody opened the door
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK(!r.m.outputs().latch_on);
  CHECK(!r.m.outputs().recording);
  auto ev = r.events();
  CHECK(hasFault(ev, 8));
  CHECK(lastCycleEnd(ev) == "aborted");
}

TEST(latch_stays_on_until_window_end) {
  Rig r;
  r.in.call_pressed = true;
  r.run(50);  // unlocked at this step
  r.in.call_pressed = false;
  r.run(299850);  // 299850 ms after unlocking
  CHECK(r.m.outputs().latch_on);
  CHECK_EQ(r.m.state(), State::Unlocked);
  r.run(200);  // 300050 ms
  CHECK(!r.m.outputs().latch_on);
  CHECK_EQ(r.m.state(), State::Idle);
}

// The parent needs both hands for the baby: the latch stays released while the front door is
// open and only relocks when it is closed again.
TEST(latch_stays_on_while_front_door_open) {
  Rig r;
  r.press(&Inputs::call_pressed);
  r.in.front_closed = false;
  r.run(100);
  CHECK_EQ(r.m.state(), State::FrontOpen);
  CHECK(r.m.outputs().latch_on);
  r.in.weight_g = 3200;
  r.run(60000);
  CHECK(r.m.outputs().latch_on);
  r.in.front_closed = true;
  r.in.now_ms += 50;
  r.m.step(r.in);
  CHECK(!r.m.outputs().latch_on);  // off at the first step with the door closed
  CHECK_EQ(r.m.state(), State::FrontOpen);  // still settling
}

TEST(unlock_window_default_5_min) { CHECK_EQ(Settings().unlock_window_ms, 300000u); }

TEST(object_below_baby_threshold) {
  Rig r;
  r.dropOff(250);
  CHECK_EQ(r.m.state(), State::ObjectInside);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Object);
}

TEST(nothing_left_returns_to_idle) {
  Rig r;
  r.dropOff(40);
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::None);
  CHECK(lastCycleEnd(r.events()) == "nothing_left");
}

TEST(thresholds_are_inclusive) {
  Rig a;
  a.dropOff(500);
  CHECK_EQ(a.m.state(), State::BabyInside);
  Rig b;
  b.dropOff(100);
  CHECK_EQ(b.m.state(), State::ObjectInside);
}

TEST(reset_ignored_in_idle) {
  Rig r;
  r.events();
  r.press(&Inputs::reset_pressed);
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK_EQ(countEvents(r.events(), EventType::ButtonIgnored), 1);
}

// The reset button cancels a cycle from any state (user decision 2026-12-09); it never tares
// then, so a baby's weight can't become the new zero. Staff are told (notify_logic).
TEST(reset_cancels_unlocked) {
  Rig r;
  r.in.call_pressed = true;
  r.run(50);
  r.in.call_pressed = false;
  r.events();
  r.press(&Inputs::reset_pressed);
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK(!r.m.outputs().latch_on);
  CHECK(!r.m.outputs().recording);
  auto ev = r.events();
  CHECK(lastCycleEnd(ev) == "reset");
  CHECK_EQ(countEvents(ev, EventType::TareRequested), 0);
}

TEST(reset_cancels_front_open) {
  Rig r;
  r.press(&Inputs::call_pressed);
  r.in.front_closed = false;
  r.run(100);
  CHECK(r.m.outputs().latch_on);
  r.events();
  r.press(&Inputs::reset_pressed);
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK(!r.m.outputs().latch_on);
  CHECK(lastCycleEnd(r.events()) == "reset");
}

TEST(reset_cancels_baby_inside_alarm) {
  Rig b;
  b.dropOff(3000);
  CHECK_EQ(b.m.outputs().alarm, AlarmKind::Baby);
  b.events();
  b.in.reset_pressed = true;
  b.in.now_ms += 50;
  b.m.step(b.in);
  CHECK(!b.m.outputs().tare_request);
  CHECK_EQ(b.m.state(), State::Idle);
  CHECK_EQ(b.m.outputs().alarm, AlarmKind::None);
  auto ev = b.events();
  CHECK(lastCycleEnd(ev) == "reset");
  bool from_ok = false;
  for (auto &e : ev)
    if (e.type == EventType::CycleEnd) from_ok = e.from == State::BabyInside;
  CHECK(from_ok);  // the message says what was cancelled
}

TEST(reset_cancels_wait_back_close) {
  Rig r;
  r.dropOff(3000);
  r.in.back_closed = false;
  r.run(100);
  r.in.weight_g = 0;
  r.press(&Inputs::reset_pressed);
  CHECK_EQ(r.m.state(), State::WaitBackClose);
  r.events();
  r.press(&Inputs::reset_pressed);
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK(lastCycleEnd(r.events()) == "reset");
}

TEST(call_ignored_during_cycle) {
  Rig r;
  r.dropOff(3000);
  r.events();
  r.press(&Inputs::call_pressed);  // BabyInside
  auto ev = r.events();
  CHECK_EQ(countEvents(ev, EventType::ButtonIgnored), 1);
  CHECK(!hasFault(ev, 14));
  CHECK_EQ(r.m.state(), State::BabyInside);

  r.in.back_closed = false;
  r.run(100);
  r.events();
  r.press(&Inputs::call_pressed);  // Retrieval
  ev = r.events();
  CHECK_EQ(countEvents(ev, EventType::ButtonIgnored), 1);
  CHECK(hasFault(ev, 14));
  CHECK_EQ(r.m.state(), State::Retrieval);

  r.in.weight_g = 0;  // staff took the basket out
  r.press(&Inputs::reset_pressed);
  CHECK_EQ(r.m.state(), State::WaitBackClose);
  r.events();
  r.press(&Inputs::call_pressed);  // WaitBackClose
  CHECK(hasFault(r.events(), 14));
}

TEST(holding_call_button_unlocks_once) {
  Rig r;
  r.in.call_pressed = true;
  r.run(5000);
  CHECK_EQ(countEvents(r.events(), EventType::CycleStart), 1);
  CHECK_EQ(r.m.cycle(), 1u);
}

TEST(settings_change_applies) {
  Rig r;
  Settings s;
  s.baby_g = 1000;
  r.m.setSettings(s);
  r.dropOff(800);
  CHECK_EQ(r.m.state(), State::ObjectInside);
}

TEST(settings_validation) {
  Settings s;
  CHECK(validateSettings(s) == nullptr);
  s.object_g = 0;
  CHECK(validateSettings(s) != nullptr);
  s = Settings();
  s.object_g = 700;  // above baby_g 500
  CHECK(validateSettings(s) != nullptr);
  s = Settings();
  s.settle_ms = 0;
  CHECK(validateSettings(s) != nullptr);
  s = Settings();
  s.over_temp_c = 19.9f;
  CHECK(validateSettings(s) != nullptr);
  s.over_temp_c = 60.1f;
  CHECK(validateSettings(s) != nullptr);
  s.over_temp_c = 60.0f;
  CHECK(validateSettings(s) == nullptr);
}

TEST(settings_bounds) {
  Settings s;
  s.settle_ms = 4294967295u;  // "-1" wrapped
  CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.object_g = 19; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.object_g = 301; s.baby_g = 1000; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.baby_g = 2001; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.settle_ms = 499; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.settle_ms = 10001; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.unlock_window_ms = 2999; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.unlock_window_ms = 600001; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.hold_open_limit_ms = 29999; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.hold_open_limit_ms = 600001; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.weight_persist_ms = 499; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.weight_persist_ms = 10001; CHECK(validateSettings(s) != nullptr);
  s = Settings(); s.object_g = 20; s.baby_g = 2000; s.settle_ms = 500; s.unlock_window_ms = 600000;
  s.hold_open_limit_ms = 600000; s.weight_persist_ms = 10000;
  CHECK(validateSettings(s) == nullptr);
}

TEST(parse_setting_number) {
  uint32_t v = 0;
  CHECK(parseSettingNumber("2500", &v) && v == 2500);
  CHECK(!parseSettingNumber("-1", &v));
  CHECK(!parseSettingNumber("12abc", &v));
  CHECK(!parseSettingNumber("", &v));
  CHECK(!parseSettingNumber("99999999999", &v));
}
