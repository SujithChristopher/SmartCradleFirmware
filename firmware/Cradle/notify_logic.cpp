#include "notify_logic.h"
#include <stdio.h>
#include <string.h>


namespace cradle {

bool notifyText(const Event &e, const NotifyInfo &info, char *buf, size_t n) {
  if (!n) return false;
  const unsigned long c = (unsigned long)info.cycle;
  const double kg = info.weight_g / 1000.0;
  switch (e.type) {
    case EventType::CycleStart:
      snprintf(buf, n, "Call button pressed, front door unlocked (cycle %lu).", c);
      return true;
    case EventType::StateChange: {
      const char *after = (e.reason && !strcmp(e.reason, "restored")) ? " (after a restart)" : "";
      switch (e.to) {
        case State::BabyInside:
          if (info.unverified)
            snprintf(buf, n,
                     "\xF0\x9F\x9A\xA8 Something was placed in the cradle%s and the scale could not weigh it: "
                     "treat it as a BABY. Please come now (cycle %lu).", after, c);
          else
            snprintf(buf, n, "\xF0\x9F\x9A\xA8 BABY in the cradle%s (%.2f kg). Please come now (cycle %lu).", after,
                     kg, c);
          return true;
        case State::ObjectInside:
          snprintf(buf, n, "\xE2\x9A\xA0 An object (%.2f kg) was left in the cradle%s. Please check (cycle %lu).",
                   kg, after, c);
          return true;
        case State::Retrieval:
          snprintf(buf, n, "Back door opened: staff at the cradle (cycle %lu).", c);
          return true;
        default:
          return false;
      }
    }
    case EventType::CycleEnd: {
      const char *r = e.reason ? e.reason : "";
      if (!strcmp(r, "complete"))
        snprintf(buf, n, "\xE2\x9C\x85 Cradle ready again (cycle %lu complete).", c);
      else if (!strcmp(r, "aborted"))
        snprintf(buf, n, "Front door was not opened in time and locked again (cycle %lu).", c);
      else if (!strcmp(r, "reset"))
        snprintf(buf, n, "\xE2\x9A\xA0 Reset button pressed: cycle %lu cancelled (was %s). Alarm and lock are off.", c,
                 stateName(e.from));
      else if (!strcmp(r, "nothing_left"))
        snprintf(buf, n, "Front door closed and nothing was left inside (cycle %lu).", c);
      else
        snprintf(buf, n, "cycle %lu ended.", c);
      return true;
    }
    case EventType::FaultRaised:
    case EventType::FaultCleared: {
      if (severity(e.fault, e.to) == Severity::Warning) return false;
      if (e.type == EventType::FaultRaised)
        snprintf(buf, n, "\xE2\x9A\xA0 Fault %s (state %s).", faultName(e.fault), stateName(e.to));
      else
        snprintf(buf, n, "Cleared: %s.", faultName(e.fault));
      return true;
    }
    default:
      return false;
  }
}

size_t jsonEscape(const char *s, char *out, size_t n) {
  size_t o = 0;
  if (!n) return 0;
  for (; *s; s++) {
    const char *rep = *s == '"' ? "\\\"" : *s == '\\' ? "\\\\" : *s == '\n' ? "\\n" : nullptr;
    const size_t len = rep ? 2 : 1;
    if (o + len >= n) break;
    if (rep) {
      out[o++] = rep[0];
      out[o++] = rep[1];
    } else {
      out[o++] = *s;
    }
  }
  out[o] = 0;
  return o;
}

}  // namespace cradle
