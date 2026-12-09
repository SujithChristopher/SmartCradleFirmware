// Staff phone messages (Telegram): which events send one, and what it says.
#include <string>
#include "check.h"
#include "notify_logic.h"

using namespace cradle;

static Event ev(EventType t, State to = State::Idle, uint8_t fault = 0, const char *reason = nullptr) {
  return Event{t, State::Idle, to, fault, reason};
}

// The message for e, or "-" when there is none.
static std::string text(const Event &e, float weight_g = 0, bool unverified = false, uint32_t cycle = 7) {
  NotifyInfo info;
  info.cycle = cycle;
  info.weight_g = weight_g;
  info.unverified = unverified;
  char buf[300];
  return notifyText(e, info, buf, sizeof buf) ? std::string(buf) : std::string("-");
}

static bool has(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }

TEST(notify_cycle_start) {
  std::string s = text(ev(EventType::CycleStart));
  CHECK(has(s, "Call button pressed"));
  CHECK(has(s, "cycle 7"));
}

TEST(notify_baby_inside_with_weight) {
  std::string s = text(ev(EventType::StateChange, State::BabyInside), 3240);
  CHECK(has(s, "BABY"));
  CHECK(has(s, "3.24 kg"));
  CHECK(has(s, "come now"));
}

TEST(notify_baby_inside_unverified) {
  std::string s = text(ev(EventType::StateChange, State::BabyInside), 0, true);
  CHECK(has(s, "could not weigh"));
  CHECK(has(s, "come now"));
  CHECK(!has(s, "kg"));
}

TEST(notify_baby_inside_after_restart) {
  std::string s = text(ev(EventType::StateChange, State::BabyInside, 0, "restored"), 3240);
  CHECK(has(s, "BABY"));
  CHECK(has(s, "restart"));
}

TEST(notify_object_inside) {
  std::string s = text(ev(EventType::StateChange, State::ObjectInside), 250);
  CHECK(has(s, "object"));
  CHECK(has(s, "0.25 kg"));
}

TEST(notify_retrieval) {
  CHECK(has(text(ev(EventType::StateChange, State::Retrieval)), "Back door opened"));
}

TEST(notify_cycle_end_reasons) {
  CHECK(has(text(ev(EventType::CycleEnd, State::Idle, 0, "complete")), "ready again"));
  CHECK(has(text(ev(EventType::CycleEnd, State::Idle, 0, "aborted")), "not opened"));
  CHECK(has(text(ev(EventType::CycleEnd, State::Idle, 0, "nothing_left")), "nothing was left"));
  CHECK(has(text(ev(EventType::CycleEnd, State::Idle, 0, nullptr)), "cycle 7 ended"));
}

TEST(notify_cycle_cancelled_by_reset) {
  Event e = ev(EventType::CycleEnd, State::Idle, 0, "reset");
  e.from = State::BabyInside;
  std::string s = text(e);
  CHECK(has(s, "Reset button"));
  CHECK(has(s, "BABY_INSIDE"));
  CHECK(has(s, "cycle 7"));
}

TEST(notify_serious_faults_only) {
  std::string s = text(ev(EventType::FaultRaised, State::BabyInside, 6));  // front door forced
  CHECK(has(s, "E06 front door forced"));
  CHECK(has(s, "BABY_INSIDE"));
  CHECK(has(text(ev(EventType::FaultRaised, State::Idle, 5)), "E05"));  // blocking: box unusable
  CHECK_EQ(text(ev(EventType::FaultRaised, State::Idle, 2)), std::string("-"));   // warning
  CHECK_EQ(text(ev(EventType::FaultRaised, State::Idle, 11)), std::string("-"));  // camera
}

TEST(notify_fault_cleared) {
  CHECK(has(text(ev(EventType::FaultCleared, State::Idle, 5)), "Cleared: E05"));
  CHECK_EQ(text(ev(EventType::FaultCleared, State::Idle, 10)), std::string("-"));
}

TEST(notify_quiet_events) {
  CHECK_EQ(text(ev(EventType::StateChange, State::Unlocked)), std::string("-"));
  CHECK_EQ(text(ev(EventType::StateChange, State::FrontOpen)), std::string("-"));
  CHECK_EQ(text(ev(EventType::StateChange, State::WaitBackClose)), std::string("-"));
  CHECK_EQ(text(ev(EventType::StateChange, State::Idle)), std::string("-"));
  CHECK_EQ(text(ev(EventType::ButtonIgnored, State::Idle, 0, "call")), std::string("-"));
  CHECK_EQ(text(ev(EventType::TareRequested)), std::string("-"));
}

TEST(notify_text_cut_to_buffer) {
  NotifyInfo info;
  char buf[12];
  CHECK(notifyText(ev(EventType::CycleStart), info, buf, sizeof buf));
  CHECK_EQ(std::string(buf).size(), (size_t)11);
}

TEST(notify_json_escape) {
  char out[64];
  CHECK_EQ(jsonEscape("a\"b\\c\nd", out, sizeof out), (size_t)10);
  CHECK_EQ(std::string(out), std::string("a\\\"b\\\\c\\nd"));
  char small[4];
  jsonEscape("ab\"cd", small, sizeof small);  // never splits an escape
  CHECK_EQ(std::string(small), std::string("ab"));
}
