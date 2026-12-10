# Cradle State Machine Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Run the safe-haven drop-off cycle (call button → unlock → drop-off → staff alarm → retrieval → reset) as a fault-aware state machine in `firmware/Cradle`, with an HC-12 alarm link, per-cycle logs and status/settings over the HTTP API.

**Architecture:** All decisions live in two hardware-free C++ files (`cradle_logic`, `alarm_proto`) that are unit-tested on the PC with g++. Thin adapters on the board turn switches (GPIO interrupts + level debounce), the HX711, the DS18B20 and the HC-12 into `Inputs`, run `Machine::step()` every 50 ms in a controller task on core 0, and apply `Outputs` (latch relay, LED, buzzer, alarm commands, recording hooks, logs).

**Tech Stack:** Arduino core esp32 4.0.0 (ESP32-P4), FreeRTOS, HX711_ADC 1.2.12, Preferences (NVS), WebServer; host tests with g++ 13.2 (`C:\Strawberry\c\bin\g++`), no test framework.

**Spec:** `docs/superpowers/specs/2026-12-09-cradle-state-machine-design.md`

**Scope:** This is plan 1 of 2. Video stays out of this plan: `recorder.cpp` is a logging stub with the final interface. Plan 2 (written after this one ships) replaces the JPEG preview with the H.264 recorder (fragmented MP4 chunks in the cycle folder, live view over UDP) and ports the app viewer, based on the `firmware/StreamH264` spike.

## Global Constraints

- Build: `C:\Users\Pintu\Documents\CableScope\tools\arduino-cli\arduino-cli.exe compile --upload -p COM3 --fqbn esp32:esp32:dfrobot_firebeetle2_esp32p4:PartitionScheme=huge_app --libraries .\libraries Cradle`, run from `firmware/`.
- `cradle_logic.*` and `alarm_proto.*` must not include `Arduino.h` or any ESP-IDF header (they build on the PC). Only `<stdint.h>`, `<stddef.h>`, `<string.h>`, `<stdio.h>`.
- Pins: call button GPIO48, front door GPIO33, back door GPIO51, reset GPIO49 (all to GND, `INPUT_PULLUP`); HX711 DT 50 / SCK 52, channel A, `begin(128)`; DS18B20 GPIO5 (existing `temp_probe.cpp`); HC-12 on `Serial0`, RX 38 / TX 37, 9600 8N1; speaker GPIO4 (existing `speaker.cpp`); LED GPIO3 (`LED_BUILTIN`); latch relay pin **not wired**: constant `PIN_LATCH = -1` means "don't drive".
- Door switch polarity: constant `DOOR_CLOSED_LEVEL = LOW` (assumed, verified in Task 6).
- Defaults (all in `cradle::Settings`): `baby_g` 500, `object_g` 100, `unlock_window_ms` 10000, `settle_ms` 2000, `hold_open_limit_ms` 120000, `over_temp_c` 40.0, `weight_persist_ms` 2000.
- Alarm link timing: resend every 1000 ms until ACK, PING every 5000 ms, link lost after 30000 ms without any ACK.
- Frame format: `$SC,<seq>,<cmd>[,<arg>]*<XX>\n`, ACK `$AU,<seq>,ACK*<XX>`; `XX` = CRC-8 (poly 0x07, init 0x00, not reflected; check value "123456789" → 0xF4) of the text between `$` and `*`, two uppercase hex digits.
- No API endpoint may unlock the latch or reset the cycle.
- Never tare at boot. Tare only on the reset button in RETRIEVAL.
- Commits: the user commits; don't run `git commit` unless asked.

## Review Focus

1. **Door switch polarity or wiring inverted** → back door reads "open" in IDLE (E05 blocks every drop-off) or the front reads "forced" (E06). Expect a boot log line with all four switch levels, and the bring-up check in Task 6 Step 6.
2. **Restart with a baby inside** (power cut, watchdog, brown-out from the solenoid) → alarm must resume. The host tests cover `restore()`; Task 6 Step 7 restarts the board in BABY_INSIDE and checks that `ON` is sent again.
3. **Wi-Fi or camera missing at boot** → today's `fail()` halts the whole firmware, including the safety logic. Task 6 Step 3 removes every halt; Task 6 Step 8 boots with the camera ribbon unplugged or a wrong Wi-Fi password.
4. **No alarm unit on the bench** → E09 and the local buzzer would sound forever. `alarm_required` (NVS, default true) disables E09 for bench work; Task 7 Step 4 checks both settings.
5. **SD card missing or removed mid-cycle** → logging must fall back to Serial without blocking the controller. Task 8 Step 4 runs a cycle with no card inserted.

---

### Task 1: Logic core and host test harness — the normal cycle

**Files:**
- Create: `firmware/Cradle/cradle_logic.h`, `firmware/Cradle/cradle_logic.cpp`
- Create: `firmware/Cradle/test/check.h`, `firmware/Cradle/test/test_main.cpp`, `firmware/Cradle/test/test_cycle.cpp`, `firmware/Cradle/test/fixture.h`, `firmware/Cradle/test/run_tests.sh`

**Interfaces:**
- Produces (namespace `cradle`, in `cradle_logic.h`):
  - `enum class State : uint8_t { Idle, Unlocked, FrontOpen, BabyInside, ObjectInside, Retrieval, WaitBackClose };`
  - `const char *stateName(State)` → `"IDLE"`, `"UNLOCKED"`, `"FRONT_OPEN"`, `"BABY_INSIDE"`, `"OBJECT_INSIDE"`, `"RETRIEVAL"`, `"WAIT_BACK_CLOSE"`.
  - `enum class AlarmKind : uint8_t { None, Baby, Object, Unverified, Fault };`
  - `struct Settings { int32_t baby_g = 500, object_g = 100; uint32_t unlock_window_ms = 10000, settle_ms = 2000, hold_open_limit_ms = 120000, weight_persist_ms = 2000; float over_temp_c = 40.0f; };`
  - `struct Inputs { uint32_t now_ms = 0; bool front_closed = true, back_closed = true, call_pressed = false, reset_pressed = false; bool scale_ok = true, scale_saturated = false, tare_failed = false; float weight_g = 0; bool temp_ok = true; float temp_c = 25; bool alarm_link_ok = true, sd_ok = true, camera_ok = true; };` (switch fields are debounced levels; the machine detects press edges itself).
  - `struct Outputs { bool latch_on = false, recording = false, local_buzzer = false, tare_request = false; AlarmKind alarm = AlarmKind::None; uint8_t alarm_fault = 0; };` (`tare_request` is true for exactly one step).
  - `enum class EventType : uint8_t { StateChange, FaultRaised, FaultCleared, CycleStart, CycleEnd, ButtonIgnored, TareRequested };`
  - `struct Event { EventType type; State from, to; uint8_t fault; const char *reason; };` (`reason` is a string literal or `nullptr`; CycleEnd reasons: `"complete"`, `"aborted"`, `"nothing_left"`, `"interrupted"`).
  - `class Machine { public: explicit Machine(const Settings &s = Settings()); void setSettings(const Settings &s); void step(const Inputs &in); State state() const; uint32_t cycle() const; const Outputs &outputs() const; bool popEvent(Event *out); /* Task 3 adds faults(), Task 4 adds restore() */ };` Event queue: fixed ring of 32; on overflow the oldest is dropped.

- [ ] **Step 1: Write the test harness**

`test/check.h`: `TEST(name)` registers a `void()` function in a static list; `CHECK(cond)` and `CHECK_EQ(a, b)` print `file:line` plus both values on failure and mark the test failed (continue running). `test/test_main.cpp` runs every registered test, prints `PASS name` / `FAIL name`, and returns non-zero if any failed. `test/run_tests.sh`:

```bash
#!/bin/sh
# Host unit tests for the hardware-free Cradle logic. Run from anywhere.
set -e
cd "$(dirname "$0")"
mkdir -p build
g++ -std=c++17 -Wall -Wextra -Werror -I.. -o build/tests.exe \
  ../cradle_logic.cpp $( [ -f ../alarm_proto.cpp ] && echo ../alarm_proto.cpp ) test_*.cpp
./build/tests.exe
```

`test/fixture.h`: struct `Rig { cradle::Machine m; cradle::Inputs in; void run(uint32_t ms); void press(bool cradle::Inputs::*button); std::vector<cradle::Event> events(); }`. `run` steps every 50 ms, advancing `in.now_ms` (starting at 1000); `press` sets the button true for 100 ms, then false for 100 ms; `events()` drains `popEvent`.

- [ ] **Step 2: Write the failing tests** in `test/test_cycle.cpp`

```cpp
TEST(full_cycle_with_baby) {
  Rig r;  r.run(200);
  CHECK_EQ(r.m.state(), State::Idle);
  r.press(&Inputs::call_pressed);
  CHECK_EQ(r.m.state(), State::Unlocked);
  CHECK(r.m.outputs().latch_on);
  CHECK(r.m.outputs().recording);
  CHECK_EQ(r.m.cycle(), 1u);
  r.in.front_closed = false; r.run(100);
  CHECK_EQ(r.m.state(), State::FrontOpen);
  CHECK(!r.m.outputs().latch_on);
  r.in.weight_g = 3200; r.in.front_closed = true; r.run(1900);
  CHECK_EQ(r.m.state(), State::FrontOpen);          // settling: 2000 ms closed not reached yet
  r.run(200);
  CHECK_EQ(r.m.state(), State::BabyInside);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::Baby);
  r.in.back_closed = false; r.run(100);
  CHECK_EQ(r.m.state(), State::Retrieval);
  CHECK_EQ(r.m.outputs().alarm, AlarmKind::None);
  r.in.weight_g = 0; r.run(3000);
  CHECK_EQ(r.m.state(), State::Retrieval);           // waits for reset, no matter how long
  r.in.reset_pressed = true; r.in.now_ms += 50; r.m.step(r.in);
  CHECK(r.m.outputs().tare_request);
  CHECK_EQ(r.m.state(), State::WaitBackClose);
  r.in.reset_pressed = false; r.run(100);
  CHECK(!r.m.outputs().tare_request);                // one step only
  r.in.back_closed = true; r.run(100);
  CHECK_EQ(r.m.state(), State::Idle);
  CHECK(!r.m.outputs().recording);
  // events: CycleStart, StateChange x6, TareRequested, CycleEnd "complete"
}

TEST(reopening_front_door_restarts_settle) {
  // FrontOpen, close 1500 ms, open again, close: classification happens 2000 ms after the LAST close.
}

TEST(back_door_can_close_and_reopen_during_retrieval) {
  // Retrieval, back_closed true for 5 s -> still Retrieval (only reset moves on).
}
```

(Fill in the two sketched tests with the assertions their comments state; assert the event sequence in `full_cycle_with_baby` by type and `to` state.)

- [ ] **Step 3: Run the tests and see them fail**

Run: `sh firmware/Cradle/test/run_tests.sh`
Expected: compile error, `cradle_logic.h` missing.

- [ ] **Step 4: Implement `Machine` in `cradle_logic.cpp`** for the states and transitions of the spec's state table (normal path only):
  - Press edge = `call_pressed`/`reset_pressed` going from false to true between steps.
  - IDLE + call press → UNLOCKED: `cycle++`, CycleStart event, `latch_on` true.
  - UNLOCKED: front opens → FRONT_OPEN (latch off).
  - FRONT_OPEN: track `front_closed_since`. After `settle_ms` closed: weight ≥ `baby_g` → BABY_INSIDE; ≥ `object_g` → OBJECT_INSIDE; else CycleEnd `"nothing_left"` → IDLE.
  - BABY/OBJECT_INSIDE: back opens → RETRIEVAL.
  - RETRIEVAL: reset press → `tare_request` + TareRequested → WAIT_BACK_CLOSE.
  - WAIT_BACK_CLOSE: back closed → CycleEnd `"complete"` → IDLE.
  - `recording` is true in every state except IDLE. `alarm` = Baby/Object in the two INSIDE states, otherwise None.
  - Every state change pushes a StateChange event.

- [ ] **Step 5: Run the tests and see them pass**

Run: `sh firmware/Cradle/test/run_tests.sh`
Expected: `PASS` for all three, exit code 0.

---

### Task 2: Logic — side paths and timeouts

**Files:**
- Modify: `firmware/Cradle/cradle_logic.cpp`
- Create: `firmware/Cradle/test/test_paths.cpp`

**Interfaces:**
- Consumes: Task 1 types.
- Produces: no new API. Transient fault codes 8 and 14 appear only as `FaultRaised` events (they are never in the active set).

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(unlock_window_expires)   // Unlocked, door stays closed 10000 ms -> Idle; latch_on false;
                              // events contain FaultRaised fault==8 and CycleEnd "aborted"; recording false
TEST(latch_stays_on_until_window_end)  // at 9900 ms latch_on still true, at 10050 ms false
TEST(object_below_baby_threshold)      // weight 250 -> ObjectInside, alarm Object
TEST(nothing_left_returns_to_idle)     // weight 40 -> Idle, CycleEnd "nothing_left", alarm None
TEST(thresholds_are_inclusive)         // weight exactly 500 -> BabyInside; exactly 100 -> ObjectInside
TEST(reset_ignored_outside_retrieval)  // reset press in Idle, BabyInside, Unlocked -> no state change,
                                       // ButtonIgnored event, no tare_request
TEST(call_ignored_during_cycle)        // call press in Retrieval and WaitBackClose -> FaultRaised fault==14,
                                       // ButtonIgnored; call press in FrontOpen/BabyInside -> ButtonIgnored only
TEST(holding_call_button_unlocks_once) // call_pressed held true 5 s -> exactly one CycleStart
TEST(settings_change_applies)          // setSettings baby_g 1000: weight 800 -> ObjectInside
```

- [ ] **Step 2: Run and see them fail**

Run: `sh firmware/Cradle/test/run_tests.sh`
Expected: the new tests FAIL; Task 1's still pass.

- [ ] **Step 3: Implement** the unlock window (UNLOCKED entered at `t0`; at `t0 + unlock_window_ms` → `latch_on` off, E08 event, CycleEnd `"aborted"`, IDLE), ignored-button events, and E14.

- [ ] **Step 4: Run and see all pass**

Run: `sh firmware/Cradle/test/run_tests.sh`
Expected: all PASS.

---

### Task 3: Logic — faults, blocking, critical alarms, degraded weight

**Files:**
- Modify: `firmware/Cradle/cradle_logic.h`, `firmware/Cradle/cradle_logic.cpp`
- Create: `firmware/Cradle/test/test_faults.cpp`

**Interfaces:**
- Produces:
  - `using FaultSet = uint32_t;` bit `1u << code`.
  - `enum class Severity : uint8_t { Warning, Blocking, Critical };`
  - `Severity severity(uint8_t code, State s);`
  - `const char *faultName(uint8_t code);` → `"E01 load cell no data"`, `"E02 load cell saturated or tare failed"`, `"E03 temperature sensor"`, `"E04 over temperature"`, `"E05 back door open"`, `"E06 front door forced"`, `"E07 front door held open"`, `"E08 unlock window expired"`, `"E09 alarm link lost"`, `"E10 SD card"`, `"E11 camera"`, `"E12 unexpected weight"`, `"E13 weight lost"`, `"E14 not reset"`; `"E?? unknown"` otherwise.
  - `Machine::faults() const -> FaultSet`; `Machine::blocking() const -> bool`; `Machine::unverified() const -> bool` (true while in an INSIDE state that was entered without a usable weight).

Fault rules (from the spec's error table; *weight usable* = `scale_ok && !scale_saturated && !tare_failed`):

| Code | Active while | Severity |
|---|---|---|
| 1 | `!scale_ok` | Warning |
| 2 | `scale_saturated \|\| tare_failed` | Warning |
| 3 | `!temp_ok` | Warning |
| 4 | `temp_ok && temp_c >= over_temp_c` | Critical in BabyInside/ObjectInside, else Blocking |
| 5 | state Idle and `!back_closed` | Blocking |
| 6 | latched: the front door opens while the state is not Unlocked or FrontOpen | Critical |
| 7 | FrontOpen with the door open ≥ `hold_open_limit_ms` | Critical |
| 9 | `!alarm_link_ok` | Critical (sets `local_buzzer`) |
| 10 | `!sd_ok` | Warning |
| 11 | `!camera_ok` | Warning |
| 12 | latched: Idle, weight usable, weight ≥ `object_g` for `weight_persist_ms` | Critical |
| 13 | latched: BabyInside/ObjectInside, back closed, weight usable, weight < `object_g` for `weight_persist_ms` | Critical |

- Latched faults (6, 12, 13) clear on a reset press in any state (the press still does its normal job in RETRIEVAL).
- `blocking()` = any active fault with Blocking severity; IDLE ignores the call button while blocking (ButtonIgnored, reason `"blocked"`).
- `outputs().alarm`: INSIDE state → Baby / Object / Unverified; otherwise, if any Critical fault other than 9 is active → `Fault` with `alarm_fault` = the lowest such code; otherwise None.
- When FrontOpen settles with the weight **not** usable → BabyInside with `unverified() == true` and alarm Unverified.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(back_door_open_blocks_drop_off)    // Idle, back open -> faults has bit 5, blocking(); call press -> still Idle
TEST(over_temp_blocks_then_clears)      // temp 40.0 -> blocking; temp 39.9 -> not blocking
TEST(over_temp_with_baby_is_critical)   // BabyInside + temp 41 -> severity(4, BabyInside) == Critical; alarm stays Baby
TEST(warnings_do_not_block)             // scale_ok false, sd_ok false, camera_ok false, temp_ok false -> call press unlocks
TEST(broken_scale_alarms_unverified)    // scale_ok false through the drop-off -> BabyInside, unverified(), alarm Unverified
TEST(saturated_scale_alarms_unverified) // scale_saturated true at settle -> alarm Unverified
TEST(forced_front_door_raises_e06)      // Idle, front opens -> bit 6, alarm Fault, alarm_fault 6; front closes -> bit 6 still set;
                                        // reset press -> cleared
TEST(front_held_open_raises_e07)        // FrontOpen 119 s -> no bit 7; 120 s -> bit 7, alarm Fault 7; close -> cleared
TEST(weight_in_idle_raises_e12)         // Idle weight 300 for 1900 ms -> no; 2100 ms -> bit 12, alarm Fault 12
TEST(weight_lost_while_inside_raises_e13)  // BabyInside, back closed, weight 0 for 2100 ms -> bit 13; alarm stays Baby
TEST(e12_not_checked_with_broken_scale) // Idle, scale_ok false, weight 300 -> no bit 12
TEST(alarm_link_lost_sounds_buzzer)     // alarm_link_ok false -> bit 9, local_buzzer true, alarm None (link itself is down)
TEST(fault_events_raise_and_clear)      // FaultRaised then FaultCleared events for code 5 when the back door opens and closes in Idle
```

- [ ] **Step 2: Run and see them fail**

Run: `sh firmware/Cradle/test/run_tests.sh`
Expected: compile errors for `faults()`, `blocking()`, `unverified()`, `severity()`.

- [ ] **Step 3: Implement** the fault table above as a function that computes the active set every step from `Inputs` + state + latched bits, then diffs it against the previous set to emit FaultRaised/FaultCleared.

- [ ] **Step 4: Run and see all pass**

Run: `sh firmware/Cradle/test/run_tests.sh`
Expected: all PASS.

---

### Task 4: Logic — restore after restart

**Files:**
- Modify: `firmware/Cradle/cradle_logic.h`, `firmware/Cradle/cradle_logic.cpp`
- Create: `firmware/Cradle/test/test_restore.cpp`

**Interfaces:**
- Produces: `void Machine::restore(State saved, uint32_t cycle, const Inputs &in);` called once before the first `step()`. It emits a StateChange event with `reason = "restored"` (`from` = saved, `to` = result).

Rules (spec, "Restart and power cuts"):
- BabyInside / ObjectInside / Retrieval / WaitBackClose → resume as saved (INSIDE states: `unverified` = weight not usable).
- Unlocked / FrontOpen → front closed and weight usable and ≥ `object_g` → classify as at settle; front closed and weight not usable → BabyInside unverified; otherwise CycleEnd `"interrupted"` → Idle.
- Idle → Idle (E12 then follows from `step()` if weight is present).
- Latch is never on after restore (`latch_on` false even when restoring into Unlocked).

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(restore_baby_inside_resumes_alarm)        // restore(BabyInside, 7, in) -> state BabyInside, cycle 7, alarm Baby
TEST(restore_front_open_with_baby_alarms)      // restore(FrontOpen, 3, weight 2800) -> BabyInside
TEST(restore_front_open_empty_ends_cycle)      // restore(Unlocked, 3, weight 0) -> Idle, CycleEnd "interrupted", latch off
TEST(restore_front_open_broken_scale_alarms)   // restore(FrontOpen, 3, scale_ok false) -> BabyInside, alarm Unverified
TEST(restore_retrieval_resumes)                // restore(Retrieval, 4, ...) -> Retrieval, reset press still tares
TEST(restore_idle_with_weight_raises_e12)      // restore(Idle, 4, weight 500) then run 2100 ms -> bit 12
TEST(restore_next_cycle_number_continues)      // restore(Idle, 9, ...) then a call press -> cycle() == 10
```

- [ ] **Step 2: Run and see them fail**

Run: `sh firmware/Cradle/test/run_tests.sh`
Expected: compile error, `restore` missing.

- [ ] **Step 3: Implement `restore()`.**

- [ ] **Step 4: Run and see all pass**

Run: `sh firmware/Cradle/test/run_tests.sh`
Expected: all PASS.

---

### Task 5: Alarm protocol and link logic (host-tested)

**Files:**
- Create: `firmware/Cradle/alarm_proto.h`, `firmware/Cradle/alarm_proto.cpp`
- Create: `firmware/Cradle/test/test_alarm.cpp`

**Interfaces:**
- Consumes: `cradle::AlarmKind`.
- Produces (namespace `cradle`):
  - `uint8_t crc8(const char *s, size_t n);`
  - `size_t formatFrame(char *buf, size_t cap, uint16_t seq, const char *cmd, const char *arg);` writes `$SC,<seq>,<cmd>[,<arg>]*XX\n` and returns its length; 0 if it doesn't fit. `arg == nullptr` → no `,<arg>`.
  - `bool parseAck(const char *line, uint16_t *seq);` accepts `$AU,<seq>,ACK*XX` with optional trailing `\r` / `\n`; checks the CRC; rejects anything else.
  - `class AlarmLink { public: using WriteFn = void (*)(const char *frame, size_t len); explicit AlarmLink(WriteFn w); void setDesired(AlarmKind kind, uint8_t fault, uint32_t now_ms); void onLine(const char *line, uint32_t now_ms); void tick(const char *state_name, uint32_t now_ms); bool linkOk(uint32_t now_ms) const; bool pending() const; uint32_t lastAckMs() const; };`
- Command mapping: None → `OFF` (no arg); Baby → `ON,BABY`; Object → `ON,OBJECT`; Unverified → `ON,UNVERIFIED`; Fault → `ON,FAULT:E07` (two-digit code).
- `setDesired` with a value different from the last one gets a new `seq` (incrementing, starting at 1), is sent immediately and replaces any older pending command. `tick` resends the pending command every 1000 ms with the same `seq`, and sends `PING,<state_name>` with its own new `seq` every 5000 ms. Any valid ACK updates `lastAckMs`; an ACK whose seq matches the pending command clears `pending()`. `linkOk` = `now_ms < 30000` (grace after boot) or `now_ms - lastAckMs < 30000`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(crc8_check_value)       { CHECK_EQ(crc8("123456789", 9), 0xF4); }
TEST(format_on_baby)         { char b[64]; CHECK_EQ(std::string(b, formatFrame(b, sizeof b, 1, "ON", "BABY")), "$SC,1,ON,BABY*59\n"); }
TEST(format_too_small)       // cap 8 -> returns 0
TEST(parse_ack_ok)           { uint16_t s; CHECK(parseAck("$AU,7,ACK*05\r\n", &s)); CHECK_EQ(s, 7); }
TEST(parse_ack_bad_crc)      // "$AU,7,ACK*06" -> false
TEST(parse_ack_garbage)      // "", "\xff\xfe$A", "$SC,7,ACK*05", "$AU,x,ACK*.." -> false
TEST(link_sends_on_change_and_resends)   // setDesired(Baby) at t=0 -> 1 frame; tick at 999 -> none; at 1000 -> same frame again
TEST(link_ack_stops_resend)              // ACK seq 1 -> pending() false; tick at 2000 -> no ON frame
TEST(link_new_command_replaces_pending)  // Baby then None before ACK -> next resend is OFF with seq 2
TEST(link_same_desired_not_resent)       // setDesired(Baby) twice -> one frame, same seq
TEST(link_ping_every_5s)                 // ticks to 5000 -> a "PING,IDLE" frame
TEST(link_ok_grace_then_timeout)         // no ACK: linkOk(29999) true, linkOk(30000) false; ACK at 31000 -> true until 60999
```

- [ ] **Step 2: Run and see them fail**

Run: `sh firmware/Cradle/test/run_tests.sh`
Expected: compile error, `alarm_proto.h` missing.

- [ ] **Step 3: Implement** `alarm_proto.cpp` (CRC-8 bitwise, MSB first; `snprintf` for frames).

- [ ] **Step 4: Run and see all pass**

Run: `sh firmware/Cradle/test/run_tests.sh`
Expected: all PASS.

---

### Task 6: Board adapters — settings, inputs, outputs, controller task

**Files:**
- Create: `firmware/Cradle/settings.cpp`, `firmware/Cradle/inputs.cpp`, `firmware/Cradle/outputs.cpp`, `firmware/Cradle/controller.cpp`, `firmware/Cradle/recorder.cpp`
- Modify: `firmware/Cradle/cradle.h` (declarations below), `firmware/Cradle/Cradle.ino` (setup order, remove halts)

**Interfaces:**
- Consumes: `cradle::Machine`, `cradle::Settings`, `cradle::Inputs`, `cradle::Outputs` (Tasks 1–4); `tempValid()`, `tempCelsius()`, `sdMounted()`, `speakerPlayTone()`.
- Produces (in `cradle.h`):
  - Pins: `PIN_CALL 48`, `PIN_FRONT 33`, `PIN_BACK 51`, `PIN_RESET 49`, `PIN_LATCH -1`, `LATCH_ACTIVE_LEVEL HIGH`, `DOOR_CLOSED_LEVEL LOW`, `HX_DT 50`, `HX_SCK 52`.
  - `struct HwSettings { float cal_factor = 1.0f; int32_t tare_offset = 0; bool alarm_required = true; };`
  - `void settingsBegin(); cradle::Settings settingsLogic(); void settingsSaveLogic(const cradle::Settings &); HwSettings settingsHw(); void settingsSaveHw(const HwSettings &); bool settingsLoadState(uint8_t *state, uint32_t *cycle, char *dir, size_t cap); void settingsSaveState(uint8_t state, uint32_t cycle, const char *dir);` — Preferences namespace `"cradle"`; keys `baby_g`, `object_g`, `unlock_ms`, `settle_ms`, `hold_ms`, `persist_ms`, `over_temp`, `cal`, `tare`, `alarm_req`, `state`, `cycle`, `dir`.
  - `void inputsBegin(TaskHandle_t notify); void inputsRead(cradle::Inputs *in); bool inputsTare(uint32_t timeout_ms);` (ISR on CHANGE for the four switches → `vTaskNotifyGiveFromISR(notify)`; HX711_ADC `begin(128)`, `start(2000, false)`, `setCalFactor(cal)`, `setTareOffset(tare)`, `setSamplesInUse(8)`; `scale_ok` false if no new sample for 2000 ms; `scale_saturated` if the raw value `getData()*cal + offset` is beyond ±98% of 8388607; `inputsTare` waits for 5 s of samples within ±20 g and returns false otherwise (then `tare_failed` stays true until the next successful tare); a successful tare saves the new offset with `settingsSaveHw`).
  - `void outputsBegin(); void outputsApply(const cradle::Outputs &o, cradle::State s, cradle::FaultSet f, uint32_t now_ms);` — latch (no-op while `PIN_LATCH < 0`), LED pattern (IDLE slow blink 1 Hz; UNLOCKED/FRONT_OPEN 4 Hz; other states solid; any active fault: repeat [code × 200 ms flashes, 1500 ms off]), buzzer (`speakerPlayTone(2000, 200)` once per second while `local_buzzer`).
  - `void recorderStart(const char *dir); void recorderStop(); bool recorderOk();` — stub for plan 2: logs the call, `recorderOk()` returns true.
  - `void controllerBegin(); struct ControllerSnapshot { cradle::State state; uint32_t cycle; float weight_g; bool scale_ok; cradle::FaultSet faults; bool alarm_link_ok; char cycle_dir[48]; }; void controllerSnapshot(ControllerSnapshot *out); void controllerSetSettings(const cradle::Settings &s);` — task `"ctrl"`, core 0, priority 4, stack 6144, registered with `esp_task_wdt` (timeout 5 s). Loop: `ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50))`; if notified, `vTaskDelay(20 ms)` before reading levels; `inputsRead`; `machine.step`; drain events to `logf` (Task 8; `Serial.printf` until then); on StateChange `settingsSaveState`; on `tare_request` call `inputsTare(5000)`; on recording rising/falling edge call `recorderStart`/`recorderStop`; `outputsApply`; snapshot under a `portMUX` spinlock.

- [ ] **Step 1: Write `settings.cpp`, `inputs.cpp`, `outputs.cpp`, `recorder.cpp`, `controller.cpp`** with the interfaces above. `controllerBegin()` loads settings and the saved state, reads inputs once and calls `machine.restore(saved, cycle, in)`; with no saved state it starts in Idle with cycle 0.

- [ ] **Step 2: Boot log of switch levels** — `controllerBegin()` prints one line: `switches: call=<0|1> front=<closed|open> back=<closed|open> reset=<0|1> scale=<ok|no data> weight=<g>`.

- [ ] **Step 3: Remove every halt in `Cradle.ino`** — `fail()` is deleted. Camera init failure → print the error, set a flag that `inputsRead` reports as `camera_ok = false`, skip the camera in `loop()` (`loop()` then just `delay(100)`). Wi-Fi failure after 20 s → print and continue (auto-reconnect stays on; HTTP/UDP start anyway). New setup order: camera → `sdBegin` → `tempBegin` → `speakerBegin` → `settingsBegin` → `outputsBegin` → `controllerBegin` (safety logic runs before Wi-Fi) → Wi-Fi → `initSocket` → `httpBegin`.

- [ ] **Step 4: Run host tests and compile**

Run: `sh firmware/Cradle/test/run_tests.sh` then the Global Constraints build command without `--upload`.
Expected: all PASS; `Sketch uses ...` with no errors.

- [ ] **Step 5: Upload and read the boot log**

Run: the build command with `--upload`, then read COM3 for 15 s (PowerShell `SerialPort`, `DtrEnable=$true`).
Expected: the `switches:` line, `state IDLE` (or the restored state), no `ERROR` halt, the HTTP API line.

- [ ] **Step 6: Switch polarity check (with the user)** — ask the user to open and close the front door, the back door, press the call button and press reset while you read the serial log. Expected: each action logs one change in the right direction (door "open" when it is open). If the doors read inverted, flip `DOOR_CLOSED_LEVEL` and repeat.

- [ ] **Step 7: Restart-with-baby check (with the user)** — walk a cycle into BABY_INSIDE (call button, open the front door, put ≥ 500 g on the platform, close), then reset the board via the serial port (DTR toggle). Expected: after boot the log shows `restored BABY_INSIDE` and the alarm state is Baby again.

- [ ] **Step 8: Degraded boot check** — boot with a wrong Wi-Fi password (temporarily edit `wifi_secrets.h`) and confirm the controller still logs `state IDLE` and reacts to the call button; restore the password.

---

### Task 7: HC-12 alarm link on the board

**Files:**
- Create: `firmware/Cradle/alarm_link.cpp`
- Modify: `firmware/Cradle/controller.cpp`, `firmware/Cradle/cradle.h`

**Interfaces:**
- Consumes: `cradle::AlarmLink` (Task 5), `HwSettings::alarm_required`.
- Produces: `void alarmLinkBegin(); void alarmLinkUpdate(cradle::AlarmKind kind, uint8_t fault, const char *state_name, uint32_t now_ms); bool alarmLinkOk(uint32_t now_ms);` — `Serial0.begin(9600, SERIAL_8N1, 38, 37)`; every frame written to `Serial0` is also echoed to USB `Serial` as `HC12> <frame>`; lines read from `Serial0` **and** lines starting with `$AU` typed on USB `Serial` go to `AlarmLink::onLine` (bench testing without an alarm unit). `alarmLinkOk` returns true when `alarm_required` is false.
- The controller calls `alarmLinkUpdate` every step with `outputs().alarm` / `alarm_fault`, and feeds `alarmLinkOk()` into `Inputs::alarm_link_ok`.

- [ ] **Step 1: Write `alarm_link.cpp` and wire it into the controller.**

- [ ] **Step 2: Compile, upload, and watch the frames**

Run: build + upload, read COM3 for 12 s.
Expected: `HC12> $SC,<n>,PING,IDLE*XX` about every 5 s.

- [ ] **Step 3: Acknowledge from the PC** — write `$AU,<n>,ACK*XX` (compute `XX` with the CRC rule) to COM3 for a PING seq; expected: no E09 after 30 s. Without ACKs, expected: `FaultRaised E09` at 30 s and the speaker beeping once per second.

- [ ] **Step 4: Bench mode** — set `alarm_required` false (through the API in Task 9, or temporarily in code for this step); expected: no E09 and no buzzer without ACKs. Leave `alarm_required` true by default.

---

### Task 8: Cycle folders and the event log

**Files:**
- Create: `firmware/Cradle/cycle_log.cpp`
- Modify: `firmware/Cradle/controller.cpp`, `firmware/Cradle/Cradle.ino` (NTP after Wi-Fi), `firmware/Cradle/cradle.h`

**Interfaces:**
- Produces: `void logBegin(); void logf(const char *fmt, ...); bool logStartCycle(uint32_t cycle, char *dir_out, size_t cap); void logResumeCycle(const char *dir); void logEndCycle(); bool logSdOk();`
  - `logf` formats a line `YYYY-MM-DD HH:MM:SS.mmm <text>` (or `+<uptime>s <text>` before the clock is set), prints it to `Serial`, and queues it (FreeRTOS queue, 64 × 192 bytes; full queue → the line is only printed, and a counter is reported at the next write) to a writer task (core 0, priority 1) that appends to `/sdcard/cycles/system.log` or, during a cycle, `<dir>/events.log`, flushing after every line.
  - `logStartCycle` creates `/sdcard/cycles/NNNN_YYYYMMDD-HHMMSS` (`NNNN` = zero-padded cycle; only `NNNN` if the clock isn't set) and returns the path relative to `/sdcard`, e.g. `/cycles/0007_20261209-113005`.
  - `logSdOk()` → false if the card isn't mounted or the last write failed; feeds `Inputs::sd_ok`.
- Controller: CycleStart → `logStartCycle` + `recorderStart(dir)` + `settingsSaveState`; CycleEnd → `recorderStop` + `logEndCycle`; `restore` into a cycle state → `logResumeCycle(saved_dir)`. Every Event becomes one `logf` line: `STATE FRONT_OPEN -> BABY_INSIDE w=3120g t=27.5C`, `FAULT+ E05 back door open`, `FAULT- E05`, `CYCLE START 7`, `CYCLE END 7 complete`, `IGNORED call (blocked)`, `TARE ok|failed`, plus `ALARM ON BABY seq=12` / `ALARM ACK seq=12` from the alarm link.
- NTP: `configTzTime("IST-5:30", "pool.ntp.org")` after Wi-Fi connects; the clock counts as set when the year ≥ 2026.

- [ ] **Step 1: Write `cycle_log.cpp`, replace the controller's `Serial.printf` with `logf`, add NTP.**

- [ ] **Step 2: Compile, upload, run one cycle (with the user)** — call button, open the front door, add weight, close, open the back door, reset, close.

- [ ] **Step 3: Check the files** — `GET /api/files?path=/cycles` lists the new folder; `GET /api/file?path=/cycles/<dir>/events.log` contains, in order: CYCLE START, STATE lines through IDLE, ALARM ON/OFF, TARE, CYCLE END complete.

- [ ] **Step 4: No-card check** — power off, remove the SD card, boot, run the call button → front door → close cycle. Expected: log lines still on Serial, E10 raised (warning), the cycle still runs.

---

### Task 9: HTTP API — status and settings

**Files:**
- Modify: `firmware/Cradle/http_api.cpp`

**Interfaces:**
- Consumes: `controllerSnapshot`, `controllerSetSettings`, `settingsLogic`, `settingsSaveLogic`, `settingsHw`, `settingsSaveHw`, `cradle::faultName`, `cradle::stateName`.
- Produces:
  - `GET /api/status` gains `"cradle":{"state":"IDLE","cycle":7,"cycle_dir":"","weight_g":12.3,"scale_ok":true,"alarm_link":true,"faults":[{"code":5,"name":"E05 back door open"}]}`.
  - `GET /api/settings` → `{"baby_g":500,"object_g":100,"unlock_window_ms":10000,"settle_ms":2000,"hold_open_limit_ms":120000,"weight_persist_ms":2000,"over_temp_c":40.0,"cal_factor":1.0,"alarm_required":true}`.
  - `POST /api/settings?<any of those keys>` → validates (`0 < object_g < baby_g`, every `*_ms` > 0, `cal_factor` ≠ 0, `over_temp_c` between 20 and 60), saves to NVS, applies live, and returns the new settings; 400 `{"error":"..."}` on a bad value, with nothing changed.
  - Header comment of `http_api.cpp` lists the new endpoints.

- [ ] **Step 1: Implement the two handlers and the status fields.**

- [ ] **Step 2: Compile and upload.**

- [ ] **Step 3: Check with curl**

Run: `curl -s http://192.168.0.179/api/status`, `curl -s http://192.168.0.179/api/settings`, `curl -s -X POST "http://192.168.0.179/api/settings?baby_g=600"`, `curl -s -X POST "http://192.168.0.179/api/settings?object_g=700"`.
Expected: status contains the `cradle` object; settings JSON as above; `baby_g` becomes 600; the last call returns 400 and settings are unchanged. Set `baby_g` back to 500.

- [ ] **Step 4: Persistence** — reset the board; `GET /api/settings` shows the saved values.

---

## Self-review notes

- Spec coverage: states and transitions (Tasks 1–2), fault table and policy (Task 3), restart rules (Task 4 + Task 6 Step 7), alarm protocol (Tasks 5, 7), interrupts + 20 ms level debounce + 50 ms tick (Task 6), cycle folders and logs (Task 8), status/settings API without unlock/reset (Task 9), non-fatal startup and watchdog (Task 6). Recording is plan 2; `recorder.cpp` keeps its interface.
- Spec fix made while planning: the unlock timeout and the latch pulse are one value, `unlock_window_ms` (10 s), because the latch relocks when the relay switches off. The spec is updated.
