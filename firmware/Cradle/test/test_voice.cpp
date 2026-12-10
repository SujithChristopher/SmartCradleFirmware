// Voice prompts: "welcome" when the call button unlocks the door, "baby detected" when a baby's
// weight lies on the platform for 1 s while the front door is still open. Each is a one-step
// output (like tare_request), played at most once per cycle.
#include "check.h"
#include "fixture.h"

using namespace cradle;

// Steps once (50 ms) and returns the voice output of that step.
static Voice stepVoice(Rig &r) {
  r.in.now_ms += 50;
  r.m.step(r.in);
  return r.m.outputs().voice;
}

// Counts the steps with each voice over `ms`.
static int countVoice(Rig &r, uint32_t ms, Voice v) {
  int n = 0;
  for (uint32_t t = 0; t < ms; t += 50) n += stepVoice(r) == v;
  return n;
}

// Call pressed, front door opened: FRONT_OPEN with an empty platform.
static void openFront(Rig &r) {
  r.press(&Inputs::call_pressed);
  r.in.front_closed = false;
  r.run(100);
}

TEST(voice_welcome_once_on_call_press) {
  Rig r;
  r.run(200);
  r.in.call_pressed = true;
  CHECK_EQ(stepVoice(r), Voice::Welcome);
  CHECK_EQ(r.m.state(), State::Unlocked);
  CHECK_EQ(stepVoice(r), Voice::None);  // one step only
  r.in.call_pressed = false;
  CHECK_EQ(countVoice(r, 2000, Voice::Welcome), 0);
}

TEST(voice_no_welcome_when_call_blocked) {
  Rig r;
  r.in.back_closed = false;  // E05 blocks the call button
  r.run(200);
  r.in.call_pressed = true;
  CHECK_EQ(countVoice(r, 300, Voice::Welcome), 0);
  CHECK_EQ(r.m.state(), State::Idle);
}

TEST(voice_baby_detected_after_1s_with_door_open) {
  Rig r;
  openFront(r);
  CHECK_EQ(r.m.state(), State::FrontOpen);
  r.in.weight_g = 3200;
  CHECK_EQ(countVoice(r, 950, Voice::BabyDetected), 0);  // not yet 1 s
  CHECK_EQ(countVoice(r, 100, Voice::BabyDetected), 1);
  CHECK_EQ(countVoice(r, 3000, Voice::BabyDetected), 0);  // once
}

TEST(voice_no_baby_detected_for_object_weight) {
  Rig r;
  openFront(r);
  r.in.weight_g = 200;  // above object_g (100), below baby_g (500)
  CHECK_EQ(countVoice(r, 3000, Voice::BabyDetected), 0);
}

TEST(voice_no_baby_detected_when_scale_unusable) {
  Rig r;
  r.in.scale_ok = false;
  r.run(100);
  openFront(r);
  r.in.weight_g = 3200;
  CHECK_EQ(countVoice(r, 3000, Voice::BabyDetected), 0);
}

TEST(voice_no_baby_detected_once_door_closed) {
  Rig r;
  openFront(r);
  r.in.weight_g = 3200;
  r.run(500);
  r.in.front_closed = true;  // closed before the prompt: "please close the door" makes no sense
  CHECK_EQ(countVoice(r, 3000, Voice::BabyDetected), 0);
}

TEST(voice_baby_detected_once_per_cycle) {
  Rig r;
  openFront(r);
  r.in.weight_g = 3200;
  CHECK_EQ(countVoice(r, 1500, Voice::BabyDetected), 1);
  r.in.weight_g = 0;  // lifted out again, then put back
  r.run(500);
  r.in.weight_g = 3200;
  CHECK_EQ(countVoice(r, 2000, Voice::BabyDetected), 0);
}

TEST(voice_baby_detected_again_next_cycle) {
  Rig r;
  r.dropOff(3200);  // cycle 1 (front door closed quickly: no prompt needed)
  r.in.back_closed = false;
  r.run(100);
  r.in.weight_g = 0;
  r.press(&Inputs::reset_pressed);
  r.in.back_closed = true;
  r.run(200);
  CHECK_EQ(r.m.state(), State::Idle);
  openFront(r);
  r.in.weight_g = 3200;
  CHECK_EQ(countVoice(r, 1500, Voice::BabyDetected), 1);
}
