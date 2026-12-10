// Two-colour state LED (green GPIO31, red GPIO34, yellow = both): one look per state.
#include "check.h"
#include "cradle_logic.h"

using namespace cradle;

static bool is(LedLook l, LedColor c, bool blink) { return l.color == c && l.blink == blink; }

TEST(led_idle_off) { CHECK(is(ledLook(State::Idle, false), LedColor::Off, false)); }
TEST(led_idle_fault_red_blink) { CHECK(is(ledLook(State::Idle, true), LedColor::Red, true)); }
TEST(led_unlocked_green_blink) { CHECK(is(ledLook(State::Unlocked, false), LedColor::Green, true)); }
TEST(led_front_open_yellow) { CHECK(is(ledLook(State::FrontOpen, false), LedColor::Yellow, false)); }
TEST(led_baby_inside_green) { CHECK(is(ledLook(State::BabyInside, false), LedColor::Green, false)); }
TEST(led_object_inside_yellow_blink) { CHECK(is(ledLook(State::ObjectInside, false), LedColor::Yellow, true)); }
TEST(led_retrieval_red_blink) { CHECK(is(ledLook(State::Retrieval, false), LedColor::Red, true)); }
TEST(led_wait_back_close_red) { CHECK(is(ledLook(State::WaitBackClose, false), LedColor::Red, false)); }
TEST(led_cycle_states_ignore_faults) {  // during a cycle the state matters more than a fault
  CHECK(is(ledLook(State::BabyInside, true), LedColor::Green, false));
}
