// Test rig: a Machine plus the inputs it sees, stepped every 50 ms like the controller task.
#pragma once
#include <vector>
#include "cradle_logic.h"

struct Rig {
  cradle::Machine m;
  cradle::Inputs in;

  // One idle step first, as the controller does at boot (a button held at the very first
  // step is not a press).
  Rig() {
    in.now_ms = 1000;
    m.step(in);
  }

  void run(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 50) {
      in.now_ms += 50;
      m.step(in);
    }
  }

  // Holds a button for 100 ms, then releases it for 100 ms.
  void press(bool cradle::Inputs::*button) {
    in.*button = true;
    run(100);
    in.*button = false;
    run(100);
  }

  std::vector<cradle::Event> events() {
    std::vector<cradle::Event> v;
    cradle::Event e;
    while (m.popEvent(&e)) v.push_back(e);
    return v;
  }

  // Walks a cycle from Idle to an INSIDE state with the given weight on the platform.
  void dropOff(float weight_g) {
    press(&cradle::Inputs::call_pressed);
    in.front_closed = false;
    run(100);
    in.weight_g = weight_g;
    in.front_closed = true;
    run(2100);
  }
};

inline int countEvents(const std::vector<cradle::Event> &ev, cradle::EventType t) {
  int n = 0;
  for (const auto &e : ev) n += e.type == t;
  return n;
}
