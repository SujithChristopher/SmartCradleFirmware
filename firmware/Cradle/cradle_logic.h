// Cradle drop-off state machine: all decisions, no hardware access (unit-tested on the PC,
// see test/run_tests.sh). The controller task fills Inputs from the sensors every 50 ms,
// calls step(), and applies outputs() to the relay, LED, buzzer, alarm radio and recorder.
// Design: docs/superpowers/specs/2026-12-09-cradle-state-machine-design.md
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace cradle {

enum class State : uint8_t { Idle, Unlocked, FrontOpen, BabyInside, ObjectInside, Retrieval, WaitBackClose };
const char *stateName(State s);

enum class AlarmKind : uint8_t { None, Baby, Object, Unverified, Fault };
// Spoken prompts for the parent (voice_clips.h has the recordings, in this order after None).
enum class Voice : uint8_t { None, Welcome, BabyDetected };

// Two-colour state LED (green + red, yellow = both). serious_fault: blocking/critical fault
// active (shown only in IDLE; during a cycle the state is what people need to see).
enum class LedColor : uint8_t { Off, Green, Red, Yellow };
struct LedLook { LedColor color; bool blink; };
LedLook ledLook(State s, bool serious_fault);

// Error codes E01..E15 (see faultName). Active faults are a bit set: bit (1u << code).
using FaultSet = uint32_t;
enum class Severity : uint8_t { Warning, Blocking, Critical };
Severity severity(uint8_t code, State s);
const char *faultName(uint8_t code);

struct Settings {
  int32_t baby_g = 500, object_g = 100;
  uint32_t unlock_window_ms = 300000, settle_ms = 2000, hold_open_limit_ms = 120000, weight_persist_ms = 2000;
  float over_temp_c = 40.0f;
};

// nullptr if the settings are usable, else a short reason (for the settings API).
const char *validateSettings(const Settings &s);

// Parses a non-negative decimal setting ("2500"); false for "-1", "12abc", "", overflow.
bool parseSettingNumber(const char *text, uint32_t *out);

// HX711_ADC keeps samples offset-binary (0..0xFFFFFF, signed zero = 0x800000). True when a raw
// reading is within 2% of either rail.
bool hx711Saturated(float raw_offset_binary);

// Switch fields are debounced levels; the machine detects button press edges itself.
struct Inputs {
  uint32_t now_ms = 0;
  bool front_closed = true, back_closed = true, call_pressed = false, reset_pressed = false;
  bool scale_ok = true, scale_saturated = false, tare_failed = false;
  float weight_g = 0;
  bool temp_ok = true;
  float temp_c = 25;
  bool alarm_link_ok = true, sd_ok = true, camera_ok = true;
};

struct Outputs {
  bool latch_on = false, recording = false, local_buzzer = false;
  bool tare_request = false;  // true for exactly one step
  Voice voice = Voice::None;  // a prompt to start, for exactly one step
  AlarmKind alarm = AlarmKind::None;
  uint8_t alarm_fault = 0;
};

enum class EventType : uint8_t { StateChange, FaultRaised, FaultCleared, CycleStart, CycleEnd, ButtonIgnored, TareRequested };

struct Event {
  EventType type;
  State from, to;
  uint8_t fault;
  const char *reason;  // string literal or nullptr
};

class Machine {
 public:
  explicit Machine(const Settings &s = Settings());
  void setSettings(const Settings &s) { set_ = s; }
  void step(const Inputs &in);
  // Call once at boot, before the first step(), with the state saved before the restart.
  void restore(State saved, uint32_t cycle, const Inputs &in);
  State state() const { return st_; }
  uint32_t cycle() const { return cycle_; }
  const Outputs &outputs() const { return out_; }
  bool popEvent(Event *out);
  FaultSet faults() const { return faults_; }
  bool blocking() const;     // a fault that must keep the front door locked is active
  bool unverified() const { return unverified_; }  // inside, but the scale could not weigh it

 private:
  FaultSet computeFaults(const Inputs &in);
  bool weightUsable(const Inputs &in) const { return in.scale_ok && !in.scale_saturated && !in.tare_failed; }

  void enter(State s, uint32_t now, const char *reason = nullptr);
  void push(EventType t, uint8_t fault = 0, const char *reason = nullptr);
  void endCycle(uint32_t now, const char *reason);
  void classify(const Inputs &in);

  Settings set_;
  State st_ = State::Idle;
  uint32_t cycle_ = 0;
  Outputs out_;
  uint32_t entered_ms_ = 0;
  uint32_t front_closed_since_ = 0;
  bool prev_call_ = false, prev_reset_ = false, prev_front_closed_ = true;
  bool first_step_ = true;
  FaultSet faults_ = 0, latched_ = 0, faults_prev_ = 0;
  bool unverified_ = false;
  uint32_t front_opened_since_ = 0, idle_weight_since_ = 0, lost_weight_since_ = 0, left_since_ = 0;
  bool idle_weight_ = false, lost_weight_ = false, left_ = false;
  uint32_t baby_on_since_ = 0;  // FRONT_OPEN: baby's weight on the platform since (0 = not)
  bool baby_announced_ = false;  // "baby detected" already said in this cycle

 public:
  // "Baby detected" once a baby's weight has been on the platform this long, door still open.
  static const uint32_t kBabyPromptMs = 1000;

 private:

 public:
  // Re-alarm when the baby was not taken: RETRIEVAL this long without a reset press.
  static const uint32_t kRetrievalLimitMs = 15u * 60u * 1000u;

 private:

  static const int kQueue = 32;
  Event q_[kQueue];
  int q_head_ = 0, q_len_ = 0;
};

}  // namespace cradle
