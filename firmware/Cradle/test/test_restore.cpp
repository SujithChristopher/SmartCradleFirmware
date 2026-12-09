#include <string>
#include "check.h"
#include "fixture.h"

using namespace cradle;

// A machine that was just powered up: restore() is called before its first step.
struct Booted {
  Machine m;
  Inputs in;
  Booted(State saved, uint32_t cycle, float weight_g, bool scale_ok = true) {
    in.now_ms = 1000;
    in.weight_g = weight_g;
    in.scale_ok = scale_ok;
    m.restore(saved, cycle, in);
    m.step(in);
  }
  void run(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 50) {
      in.now_ms += 50;
      m.step(in);
    }
  }
  std::vector<Event> events() {
    std::vector<Event> v;
    Event e;
    while (m.popEvent(&e)) v.push_back(e);
    return v;
  }
};

TEST(restore_baby_inside_resumes_alarm) {
  Booted b(State::BabyInside, 7, 3000);
  CHECK_EQ(b.m.state(), State::BabyInside);
  CHECK_EQ(b.m.cycle(), 7u);
  CHECK_EQ(b.m.outputs().alarm, AlarmKind::Baby);
  CHECK(b.m.outputs().recording);
  auto ev = b.events();
  CHECK(!ev.empty());
  CHECK_EQ(ev.front().type, EventType::StateChange);
  CHECK(ev.front().reason && std::string(ev.front().reason) == "restored");
}

TEST(restore_front_open_with_baby_alarms) {
  Booted b(State::FrontOpen, 3, 2800);
  CHECK_EQ(b.m.state(), State::BabyInside);
  CHECK_EQ(b.m.outputs().alarm, AlarmKind::Baby);
}

TEST(restore_front_open_empty_ends_cycle) {
  Booted b(State::Unlocked, 3, 0);
  CHECK_EQ(b.m.state(), State::Idle);
  CHECK(!b.m.outputs().latch_on);
  CHECK(!b.m.outputs().recording);
  bool interrupted = false;
  for (auto &e : b.events())
    if (e.type == EventType::CycleEnd && e.reason && std::string(e.reason) == "interrupted") interrupted = true;
  CHECK(interrupted);
}

TEST(restore_front_open_broken_scale_alarms) {
  Booted b(State::FrontOpen, 3, 0, false);
  CHECK_EQ(b.m.state(), State::BabyInside);
  CHECK_EQ(b.m.outputs().alarm, AlarmKind::Unverified);
}

TEST(restore_front_door_open_resumes_front_open) {
  Machine m;
  Inputs in;
  in.now_ms = 1000;
  in.front_closed = false;
  in.weight_g = 3000;
  m.restore(State::FrontOpen, 3, in);
  m.step(in);
  // Door still open at boot: the parent may still be there. Resume FRONT_OPEN and let the
  // normal settle rule classify once it closes.
  CHECK_EQ(m.state(), State::FrontOpen);
}

TEST(restore_retrieval_resumes) {
  Booted b(State::Retrieval, 4, 0);
  CHECK_EQ(b.m.state(), State::Retrieval);
  b.in.reset_pressed = true;
  b.run(50);
  CHECK(b.m.outputs().tare_request);
  CHECK_EQ(b.m.state(), State::WaitBackClose);
}

TEST(restore_idle_with_weight_raises_e12) {
  Booted b(State::Idle, 4, 500);
  b.run(2100);
  CHECK((b.m.faults() >> 12) & 1u);
}

TEST(restore_next_cycle_number_continues) {
  Booted b(State::Idle, 9, 0);
  b.in.call_pressed = true;
  b.run(50);
  CHECK_EQ(b.m.cycle(), 10u);
}
