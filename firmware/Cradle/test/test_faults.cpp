#include "check.h"
#include "fixture.h"

using namespace cradle;

static bool has(const Machine &m, uint8_t code) { return (m.faults() >> code) & 1u; }

TEST(back_door_open_blocks_drop_off) {
  Rig r;
  r.in.back_closed = false;
  r.run(100);
  CHECK(has(r.m, 5));
  CHECK(r.m.blocking());
  r.press(&Inputs::call_pressed);
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK_EQ(countEvents(r.events(), EventType::CycleStart), 0);
}

TEST(over_temp_blocks_then_clears) {
  Rig r;
  r.in.temp_c = 40.0f;
  r.run(100);
  CHECK(has(r.m, 4));
  CHECK(r.m.blocking());
  r.in.temp_c = 39.9f;
  r.run(100);
  CHECK(!has(r.m, 4));
  CHECK(!r.m.blocking());
}

TEST(over_temp_with_baby_is_critical) {
  Rig r;
  r.dropOff(3000);
  r.in.temp_c = 41;
  r.run(100);
  CHECK(has(r.m, 4));
  CHECK_EQ(severity(4, State::BabyInside), Severity::Critical);
  CHECK_EQ(severity(4, State::Idle), Severity::Blocking);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Baby);
}

TEST(warnings_do_not_block) {
  Rig r;
  r.in.scale_ok = false;
  r.in.sd_ok = false;
  r.in.camera_ok = false;
  r.in.temp_ok = false;
  r.run(100);
  CHECK(has(r.m, 1) && has(r.m, 10) && has(r.m, 11) && has(r.m, 3));
  CHECK(!r.m.blocking());
  r.press(&Inputs::call_pressed);
  CHECK_EQ(r.m.state(), State::Unlocked);
}

TEST(broken_scale_alarms_unverified) {
  Rig r;
  r.in.scale_ok = false;
  r.dropOff(0);
  CHECK_EQ(r.m.state(), State::BabyInside);
  CHECK(r.m.unverified());
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Unverified);
}

TEST(saturated_scale_alarms_unverified) {
  Rig r;
  r.press(&Inputs::call_pressed);
  r.in.front_closed = false;
  r.run(100);
  r.in.scale_saturated = true;
  r.in.front_closed = true;
  r.run(2100);
  CHECK(has(r.m, 2));
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Unverified);
}

TEST(tare_failed_alarms_unverified) {
  Rig r;
  r.in.tare_failed = true;
  r.dropOff(3000);
  CHECK(has(r.m, 2));
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Unverified);
}

TEST(forced_front_door_raises_e06) {
  Rig r;
  r.in.front_closed = false;
  r.run(100);
  CHECK(has(r.m, 6));
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Fault);
  CHECK_EQ(r.m.outputs().alarm_fault, 6);
  r.in.front_closed = true;
  r.run(100);
  CHECK(has(r.m, 6));  // latched
  r.press(&Inputs::reset_pressed);
  CHECK(!has(r.m, 6));
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::None);
}

TEST(front_open_during_drop_off_is_not_forced) {
  Rig r;
  r.dropOff(3000);
  CHECK(!has(r.m, 6));
}

TEST(front_held_open_raises_e07) {
  Rig r;
  r.press(&Inputs::call_pressed);
  r.in.front_closed = false;
  r.run(119000);
  CHECK(!has(r.m, 7));
  r.run(1100);
  CHECK(has(r.m, 7));
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Fault);
  CHECK_EQ(r.m.outputs().alarm_fault, 7);
  r.in.front_closed = true;
  r.run(100);
  CHECK(!has(r.m, 7));
}

TEST(weight_in_idle_raises_e12) {
  Rig r;
  r.in.weight_g = 300;
  r.run(1900);
  CHECK(!has(r.m, 12));
  r.run(200);
  CHECK(has(r.m, 12));
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Fault);
  CHECK_EQ(r.m.outputs().alarm_fault, 12);
}

TEST(weight_lost_while_inside_raises_e13) {
  Rig r;
  r.dropOff(3000);
  r.in.weight_g = 0;
  r.run(2100);
  CHECK(has(r.m, 13));
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Baby);
}

TEST(e12_not_checked_with_broken_scale) {
  Rig r;
  r.in.scale_ok = false;
  r.in.weight_g = 300;
  r.run(3000);
  CHECK(!has(r.m, 12));
}

TEST(alarm_link_lost_sounds_buzzer) {
  Rig r;
  r.in.alarm_link_ok = false;
  r.run(100);
  CHECK(has(r.m, 9));
  CHECK(r.m.outputs().local_buzzer);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::None);
  r.in.alarm_link_ok = true;
  r.run(100);
  CHECK(!r.m.outputs().local_buzzer);
}

TEST(fault_events_raise_and_clear) {
  Rig r;
  r.events();
  r.in.back_closed = false;
  r.run(100);
  r.in.back_closed = true;
  r.run(100);
  auto ev = r.events();
  int raised = 0, cleared = 0;
  for (auto &e : ev) {
    if (e.fault != 5) continue;
    raised += e.type == EventType::FaultRaised;
    cleared += e.type == EventType::FaultCleared;
  }
  CHECK_EQ(raised, 1);
  CHECK_EQ(cleared, 1);
}

TEST(fault_names) {
  CHECK(std::string(faultName(5)) == "E05 back door open");
  CHECK(std::string(faultName(14)) == "E14 not reset");
  CHECK(std::string(faultName(2)) == "E02 load cell saturated, uncalibrated or tare failed");
  CHECK(std::string(faultName(99)) == "E?? unknown");
}

// HX711_ADC stores samples offset-binary: 0 .. 0xFFFFFF, signed zero = 0x800000.
TEST(hx711_saturation_uses_offset_binary) {
  CHECK(!hx711Saturated(8388608.0f));       // signed 0
  CHECK(!hx711Saturated(8363600.0f));       // the bench board's real empty reading
  CHECK(!hx711Saturated(7454518.0f));       // about -0.93M signed
  CHECK(hx711Saturated(100000.0f));         // near the low rail
  CHECK(hx711Saturated(16700000.0f));       // near the high rail
}

TEST(baby_still_in_box_after_back_door_closes_re_alarms) {
  Rig r;
  r.dropOff(3000);
  r.in.back_closed = false;
  r.run(100);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::None);
  r.in.back_closed = true;  // staff closed the door without taking the baby
  r.run(2100);
  CHECK((r.m.faults() >> 15) & 1u);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Fault);
  CHECK_EQ(r.m.outputs().alarm_fault, 15);
}

TEST(retrieval_without_reset_for_15_min_re_alarms) {
  Rig r;
  r.dropOff(3000);
  r.in.back_closed = false;  // e.g. broken back-door wire reads "open"
  r.run(14 * 60000);
  CHECK(!((r.m.faults() >> 15) & 1u));
  r.run(60000 + 100);
  CHECK((r.m.faults() >> 15) & 1u);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Fault);
}

TEST(reset_with_weight_present_cancels_without_tare) {
  Rig r;
  r.dropOff(3000);
  r.in.back_closed = false;
  r.run(100);
  r.events();
  r.in.reset_pressed = true;
  r.in.now_ms += 50;
  r.m.step(r.in);
  CHECK(!r.m.outputs().tare_request);  // would zero the baby's weight
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK_EQ(countEvents(r.events(), EventType::TareRequested), 0);
}

// A scale that can't be trusted can't prove the platform is empty: reset still ends the cycle
// (staff are never locked out) but never sets the zero, or the crate or a weight left on the
// platform becomes "0 g" (seen on the box 2026-12-09: a 5 kg test weight became the zero).
TEST(reset_with_untrusted_scale_cancels_without_tare) {
  Rig r;
  r.dropOff(3000);
  r.in.back_closed = false;
  r.run(100);
  r.in.scale_ok = false;
  r.events();
  r.in.reset_pressed = true;
  r.in.now_ms += 50;
  r.m.step(r.in);
  CHECK(!r.m.outputs().tare_request);
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK_EQ(countEvents(r.events(), EventType::TareRequested), 0);
}
