// Staff phone messages (sent by telegram.cpp): which cradle events are worth a message, and
// the text. No hardware access (unit-tested on the PC, see test/run_tests.sh).
#pragma once
#include <stddef.h>
#include "cradle_logic.h"

namespace cradle {

struct NotifyInfo {
  uint32_t cycle = 0;
  float weight_g = 0;
  bool unverified = false;  // inside, but the scale could not weigh it
};

// Writes the message for e into buf (NUL-terminated, cut to fit) and returns true, or returns
// false when e is not worth a message.
bool notifyText(const Event &e, const NotifyInfo &info, char *buf, size_t n);

// Escapes s for a JSON string (", \, newline); never splits an escape. Returns the length.
size_t jsonEscape(const char *s, char *out, size_t n);

}  // namespace cradle
