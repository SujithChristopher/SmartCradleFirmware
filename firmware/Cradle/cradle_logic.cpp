#include "cradle_logic.h"

namespace cradle {

const char *stateName(State s) {
  switch (s) {
    case State::Idle: return "IDLE";
    case State::Unlocked: return "UNLOCKED";
    case State::FrontOpen: return "FRONT_OPEN";
    case State::BabyInside: return "BABY_INSIDE";
    case State::ObjectInside: return "OBJECT_INSIDE";
    case State::Retrieval: return "RETRIEVAL";
    case State::WaitBackClose: return "WAIT_BACK_CLOSE";
  }
  return "?";
}

LedLook ledLook(State s, bool serious_fault) {
  switch (s) {
    case State::Idle: return serious_fault ? LedLook{LedColor::Red, true} : LedLook{LedColor::Off, false};
    case State::Unlocked: return {LedColor::Green, true};     // door released: open it
    case State::FrontOpen: return {LedColor::Yellow, false};  // parent placing the baby
    case State::BabyInside: return {LedColor::Green, false};  // baby placed, staff called
    case State::ObjectInside: return {LedColor::Yellow, true};
    case State::Retrieval: return {LedColor::Red, true};      // authority door open
    case State::WaitBackClose: return {LedColor::Red, false}; // close the authority door
  }
  return {LedColor::Off, false};
}

const char *faultName(uint8_t code) {
  switch (code) {
    case 1: return "E01 load cell no data";
    case 2: return "E02 load cell saturated, uncalibrated or tare failed";
    case 3: return "E03 temperature sensor";
    case 4: return "E04 over temperature";
    case 5: return "E05 back door open";
    case 6: return "E06 front door forced";
    case 7: return "E07 front door held open";
    case 8: return "E08 unlock window expired";
    case 9: return "E09 alarm link lost";
    case 10: return "E10 SD card";
    case 11: return "E11 camera";
    case 12: return "E12 unexpected weight";
    case 13: return "E13 weight lost";
    case 14: return "E14 not reset";
    case 15: return "E15 not retrieved";
  }
  return "E?? unknown";
}

// Bounds keep one bad value (or a typo in the app) from switching off a safety check.
const char *validateSettings(const Settings &s) {
  if (s.object_g < 20 || s.object_g > 300) return "object_g must be 20..300";
  if (s.baby_g <= s.object_g || s.baby_g > 2000) return "baby_g must be > object_g and <= 2000";
  if (s.unlock_window_ms < 3000 || s.unlock_window_ms > 600000) return "unlock_window_ms must be 3000..600000";
  if (s.settle_ms < 500 || s.settle_ms > 10000) return "settle_ms must be 500..10000";
  if (s.hold_open_limit_ms < 30000 || s.hold_open_limit_ms > 600000) return "hold_open_limit_ms must be 30000..600000";
  if (s.weight_persist_ms < 500 || s.weight_persist_ms > 10000) return "weight_persist_ms must be 500..10000";
  if (s.over_temp_c < 20.0f || s.over_temp_c > 60.0f) return "over_temp_c must be 20..60";
  return nullptr;
}

bool parseSettingNumber(const char *text, uint32_t *out) {
  if (!text || !*text) return false;
  uint64_t v = 0;
  for (const char *p = text; *p; p++) {
    if (*p < '0' || *p > '9') return false;
    v = v * 10 + (uint64_t)(*p - '0');
    if (v > 0xFFFFFFFFull) return false;
  }
  *out = (uint32_t)v;
  return true;
}

bool hx711Saturated(float raw) {
  const float full = 16777215.0f;  // 0xFFFFFF
  return raw < 0.02f * full || raw > 0.98f * full;
}

static bool isInside(State s) { return s == State::BabyInside || s == State::ObjectInside; }

Severity severity(uint8_t code, State s) {
  switch (code) {
    case 4: return isInside(s) ? Severity::Critical : Severity::Blocking;
    case 5:
    case 14: return Severity::Blocking;
    case 6:
    case 7:
    case 9:
    case 12:
    case 13:
    case 15: return Severity::Critical;
  }
  return Severity::Warning;  // 1, 2, 3, 8, 10, 11
}

static const FaultSet kLatched = (1u << 6) | (1u << 12) | (1u << 13) | (1u << 15);

Machine::Machine(const Settings &s) : set_(s) {}

void Machine::push(EventType t, uint8_t fault, const char *reason) {
  Event e{t, st_, st_, fault, reason};
  if (q_len_ == kQueue) {  // full: drop the oldest
    q_head_ = (q_head_ + 1) % kQueue;
    q_len_--;
  }
  q_[(q_head_ + q_len_) % kQueue] = e;
  q_len_++;
}

bool Machine::popEvent(Event *out) {
  if (!q_len_) return false;
  *out = q_[q_head_];
  q_head_ = (q_head_ + 1) % kQueue;
  q_len_--;
  return true;
}

void Machine::enter(State s, uint32_t now, const char *reason) {
  State from = st_;
  st_ = s;
  entered_ms_ = now;
  push(EventType::StateChange, 0, reason);
  q_[(q_head_ + q_len_ - 1) % kQueue].from = from;
}

void Machine::endCycle(uint32_t now, const char *reason) {
  const State from = st_;
  unverified_ = false;
  enter(State::Idle, now);
  push(EventType::CycleEnd, 0, reason);
  q_[(q_head_ + q_len_ - 1) % kQueue].from = from;  // what ended (e.g. the state a reset cancelled)
}

void Machine::classify(const Inputs &in) {
  if (!weightUsable(in)) {  // can't weigh it: assume a baby, so staff are always called
    unverified_ = true;
    enter(State::BabyInside, in.now_ms);
  } else if (in.weight_g >= set_.baby_g) {
    enter(State::BabyInside, in.now_ms);
  } else if (in.weight_g >= set_.object_g) {
    enter(State::ObjectInside, in.now_ms);
  } else {
    endCycle(in.now_ms, "nothing_left");
  }
}

void Machine::restore(State saved, uint32_t cycle, const Inputs &in) {
  const uint32_t now = in.now_ms;
  cycle_ = cycle;
  st_ = saved;
  out_.latch_on = false;  // never re-release the latch after a restart
  const bool usable = weightUsable(in);
  if (saved == State::Unlocked || saved == State::FrontOpen) {
    if (!in.front_closed) {
      enter(State::FrontOpen, now, "restored");  // parent may still be there; settle rule decides
    } else if (!usable) {
      unverified_ = true;
      enter(State::BabyInside, now, "restored");
    } else if (in.weight_g >= set_.baby_g) {
      enter(State::BabyInside, now, "restored");
    } else if (in.weight_g >= set_.object_g) {
      enter(State::ObjectInside, now, "restored");
    } else {
      enter(State::Idle, now, "restored");
      push(EventType::CycleEnd, 0, "interrupted");
    }
  } else {
    if (isInside(saved)) unverified_ = !usable;
    enter(saved, now, "restored");
  }
}

bool Machine::blocking() const {
  for (uint8_t c = 1; c < 32; c++)
    if ((faults_ >> c) & 1u && severity(c, st_) == Severity::Blocking) return true;
  return false;
}

// Faults that follow directly from the inputs and the state, plus the latched ones.
// The timed checks (E07, E12, E13) keep their own "since" stamps.
FaultSet Machine::computeFaults(const Inputs &in) {
  const uint32_t now = in.now_ms;
  FaultSet f = latched_;
  if (!in.scale_ok) f |= 1u << 1;
  if (in.scale_saturated || in.tare_failed) f |= 1u << 2;
  if (!in.temp_ok) f |= 1u << 3;
  if (in.temp_ok && in.temp_c >= set_.over_temp_c) f |= 1u << 4;
  if (st_ == State::Idle && !in.back_closed) f |= 1u << 5;
  if (st_ == State::FrontOpen && !in.front_closed && now - front_opened_since_ >= set_.hold_open_limit_ms)
    f |= 1u << 7;
  if (!in.alarm_link_ok) f |= 1u << 9;
  if (!in.sd_ok) f |= 1u << 10;
  if (!in.camera_ok) f |= 1u << 11;

  const bool usable = weightUsable(in);
  const bool idle_weight = st_ == State::Idle && usable && in.weight_g >= set_.object_g;
  if (idle_weight && !idle_weight_) idle_weight_since_ = now;
  idle_weight_ = idle_weight;
  if (idle_weight && now - idle_weight_since_ >= set_.weight_persist_ms) latched_ |= 1u << 12;

  const bool lost = isInside(st_) && in.back_closed && usable && in.weight_g < set_.object_g;
  if (lost && !lost_weight_) lost_weight_since_ = now;
  lost_weight_ = lost;
  if (lost && now - lost_weight_since_ >= set_.weight_persist_ms) latched_ |= 1u << 13;

  // E15: the baby (or object) is still in the box after staff opened the back door — they closed
  // it again with the weight still there, or never pressed reset (e.g. a broken back-door wire
  // reads "open").
  const bool left = st_ == State::Retrieval && in.back_closed && usable && in.weight_g >= set_.object_g;
  if (left && !left_) left_since_ = now;
  left_ = left;
  if (left && now - left_since_ >= set_.weight_persist_ms) latched_ |= 1u << 15;
  if (st_ == State::Retrieval && now - entered_ms_ >= kRetrievalLimitMs) latched_ |= 1u << 15;

  return f | latched_;
}

void Machine::step(const Inputs &in) {
  const uint32_t now = in.now_ms;
  if (first_step_) {  // no press edge from a button already held at start
    prev_call_ = in.call_pressed;
    prev_reset_ = in.reset_pressed;
    prev_front_closed_ = in.front_closed;
    front_closed_since_ = front_opened_since_ = now;
    first_step_ = false;
  }
  const bool call_press = in.call_pressed && !prev_call_;
  const bool reset_press = in.reset_pressed && !prev_reset_;
  const bool front_opened = !in.front_closed && prev_front_closed_;
  if (in.front_closed && !prev_front_closed_) front_closed_since_ = now;
  if (front_opened) front_opened_since_ = now;
  out_.tare_request = false;
  out_.voice = Voice::None;

  // Reset in RETRIEVAL with a platform the scale shows to be empty completes the cycle and tares
  // the scale. Anywhere else in a cycle, with weight still on the platform, or with a scale that
  // can't be trusted (so can't show it empty), it cancels the cycle without taring: nothing on
  // the platform may ever become the new zero (user decision 2026-12-09; first zero = USB "tare").
  const bool reset_tare = reset_press && st_ == State::Retrieval && weightUsable(in) &&
                          in.weight_g < set_.object_g;
  const bool reset_cancel = reset_press && st_ != State::Idle && !reset_tare;
  if (reset_press) latched_ &= ~kLatched;  // staff acknowledged
  if (front_opened && st_ != State::Unlocked && st_ != State::FrontOpen) latched_ |= 1u << 6;
  faults_ = computeFaults(in);

  // Buttons that do nothing in the current state are logged, never silently dropped.
  if (call_press && st_ != State::Idle) {
    if (st_ == State::Retrieval || st_ == State::WaitBackClose) push(EventType::FaultRaised, 14);
    push(EventType::ButtonIgnored, 0, "call");
  }
  if (reset_press && st_ == State::Idle) push(EventType::ButtonIgnored, 0, "reset");
  if (reset_cancel) endCycle(now, "reset");  // the switch below then sees IDLE

  const FaultSet before = faults_prev_;
  switch (st_) {
    case State::Idle:
      if (call_press && blocking()) {
        push(EventType::ButtonIgnored, 0, "blocked");
      } else if (call_press) {
        cycle_++;
        push(EventType::CycleStart);
        enter(State::Unlocked, now);
        out_.latch_on = true;
        out_.voice = Voice::Welcome;
        baby_announced_ = false;
      }
      break;
    case State::Unlocked:
      if (!in.front_closed) {
        enter(State::FrontOpen, now);  // latch stays released: the parent needs both hands
      } else if (now - entered_ms_ >= set_.unlock_window_ms) {
        out_.latch_on = false;  // the latch relocks; nobody opened the door in time
        push(EventType::FaultRaised, 8);
        endCycle(now, "aborted");
      }
      break;
    case State::FrontOpen: {
      if (in.front_closed) out_.latch_on = false;  // door shut again: relock it
      // "Baby detected, please close the door": a baby's weight held for kBabyPromptMs while the
      // door is still open, once per cycle. No prompt when the scale can't weigh.
      const bool baby_on = !in.front_closed && weightUsable(in) && in.weight_g >= set_.baby_g;
      if (!baby_on) {
        baby_on_since_ = 0;
      } else if (!baby_on_since_) {
        baby_on_since_ = now ? now : 1;
      } else if (!baby_announced_ && now - baby_on_since_ >= kBabyPromptMs) {
        out_.voice = Voice::BabyDetected;
        baby_announced_ = true;
      }
      if (in.front_closed && now - front_closed_since_ >= set_.settle_ms) classify(in);
      break;
    }
    case State::BabyInside:
    case State::ObjectInside:
      if (!in.back_closed) enter(State::Retrieval, now);
      break;
    case State::Retrieval:
      if (reset_tare) {
        out_.tare_request = true;
        push(EventType::TareRequested);
        enter(State::WaitBackClose, now);
      }
      break;
    case State::WaitBackClose:
      if (in.back_closed) endCycle(now, "complete");
      break;
  }

  // Re-evaluate after the transition (e.g. E05 only applies in IDLE), then report changes.
  faults_ = computeFaults(in);
  for (uint8_t c = 1; c < 32; c++) {
    const bool was = (before >> c) & 1u, is = (faults_ >> c) & 1u;
    if (is && !was) push(EventType::FaultRaised, c);
    if (was && !is) push(EventType::FaultCleared, c);
  }
  faults_prev_ = faults_;
  // Guard: the latch is only ever released while a parent is placing the baby.
  if (st_ != State::Unlocked && st_ != State::FrontOpen) out_.latch_on = false;

  out_.recording = st_ != State::Idle;
  out_.local_buzzer = (faults_ >> 9) & 1u;
  if (isInside(st_)) {
    out_.alarm = unverified_ ? AlarmKind::Unverified
                 : st_ == State::BabyInside ? AlarmKind::Baby
                                             : AlarmKind::Object;
    out_.alarm_fault = 0;
  } else {
    out_.alarm = AlarmKind::None;
    out_.alarm_fault = 0;
    for (uint8_t c = 1; c < 32; c++) {
      if (c != 9 && (faults_ >> c) & 1u && severity(c, st_) == Severity::Critical) {
        out_.alarm = AlarmKind::Fault;
        out_.alarm_fault = c;
        break;
      }
    }
  }
  prev_call_ = in.call_pressed;
  prev_reset_ = in.reset_pressed;
  prev_front_closed_ = in.front_closed;
}

}  // namespace cradle
