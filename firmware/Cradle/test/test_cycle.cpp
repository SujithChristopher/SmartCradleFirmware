#include "check.h"
#include "fixture.h"

using namespace cradle;

TEST(full_cycle_with_baby) {
  Rig r;
  r.run(200);
  CHECK_EQ(r.m.state(), State::Idle);
  r.press(&Inputs::call_pressed);
  CHECK_EQ(r.m.state(), State::Unlocked);
  CHECK(r.m.outputs().latch_on);
  CHECK(r.m.outputs().recording);
  CHECK_EQ(r.m.cycle(), 1u);
  r.in.front_closed = false;
  r.run(100);
  CHECK_EQ(r.m.state(), State::FrontOpen);
  CHECK(r.m.outputs().latch_on);  // stays released while the door is open
  r.in.weight_g = 3200;
  r.in.front_closed = true;
  r.run(1900);
  CHECK(!r.m.outputs().latch_on);  // relocked once the door closed
  CHECK_EQ(r.m.state(), State::FrontOpen);  // settling: 2000 ms closed not reached yet
  r.run(200);
  CHECK_EQ(r.m.state(), State::BabyInside);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Baby);
  r.in.back_closed = false;
  r.run(100);
  CHECK_EQ(r.m.state(), State::Retrieval);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::None);
  r.in.weight_g = 0;
  r.run(3000);
  CHECK_EQ(r.m.state(), State::Retrieval);  // waits for reset, no matter how long
  r.in.reset_pressed = true;
  r.in.now_ms += 50;
  r.m.step(r.in);
  CHECK(r.m.outputs().tare_request);
  CHECK_EQ(r.m.state(), State::WaitBackClose);
  r.in.reset_pressed = false;
  r.run(100);
  CHECK(!r.m.outputs().tare_request);  // one step only
  r.in.back_closed = true;
  r.run(100);
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK(!r.m.outputs().recording);

  auto ev = r.events();
  std::vector<EventType> types;
  std::vector<State> to;
  for (auto &e : ev) {
    types.push_back(e.type);
    if (e.type == EventType::StateChange) to.push_back(e.to);
  }
  CHECK_EQ(countEvents(ev, EventType::CycleStart), 1);
  CHECK_EQ(countEvents(ev, EventType::TareRequested), 1);
  CHECK_EQ(countEvents(ev, EventType::CycleEnd), 1);
  std::vector<State> want = {State::Unlocked, State::FrontOpen, State::BabyInside, State::Retrieval,
                             State::WaitBackClose, State::Idle};
  CHECK(to == want);
  CHECK_EQ(types.front(), EventType::CycleStart);
  CHECK_EQ(ev.back().type, EventType::CycleEnd);
  CHECK(std::string(ev.back().reason) == "complete");
}

TEST(reopening_front_door_restarts_settle) {
  Rig r;
  r.press(&Inputs::call_pressed);
  r.in.front_closed = false;
  r.run(100);
  r.in.weight_g = 3000;
  r.in.front_closed = true;
  r.run(1500);
  r.in.front_closed = false;  // parent opens it again before settling
  r.run(500);
  CHECK_EQ(r.m.state(), State::FrontOpen);
  r.in.front_closed = true;
  r.run(1900);
  CHECK_EQ(r.m.state(), State::FrontOpen);  // 2000 ms counted from the LAST close
  r.run(200);
  CHECK_EQ(r.m.state(), State::BabyInside);
}

TEST(back_door_can_close_and_reopen_during_retrieval) {
  Rig r;
  r.dropOff(3000);
  r.in.back_closed = false;
  r.run(100);
  CHECK_EQ(r.m.state(), State::Retrieval);
  r.in.back_closed = true;
  r.run(5000);
  CHECK_EQ(r.m.state(), State::Retrieval);  // only reset moves on
  r.in.back_closed = false;
  r.run(100);
  CHECK_EQ(r.m.state(), State::Retrieval);
}
