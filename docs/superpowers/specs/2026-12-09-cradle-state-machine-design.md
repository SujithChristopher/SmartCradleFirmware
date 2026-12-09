# Cradle state machine: design

Date: 2026-12-09. Status: approved by the user on 2026-12-09.

## Intent

The SmartCradle is a baby safe-haven box. A parent presses a button outside, the front door
unlocks, they place the baby in the basket and close the door. The box then calls staff by
sounding an alarm in the staff room over the HC-12 radio. Staff open the back door, which
silences the alarm, and take the basket out. They clean the basket, put it back and press
reset inside the box. The box zeroes the scale, and the cycle ends when the back door is
closed. The camera records the whole cycle.

The one thing that must never happen is **a baby inside the box and no alarm in the staff
room**. Every design choice below favours a false alarm over silence.

## Goals

- Run the cycle above reliably as a state machine in the main firmware (`firmware/Cradle`).
- Record every cycle as H.264 video in 1-minute chunks, with an event log, in one folder per cycle.
- Detect hardware problems and report them as numbered error codes. A fault that puts a baby
  at risk raises the staff-room alarm.
- Survive a power cut or restart in the middle of a cycle without losing track of a baby inside.

## Non-goals (for this version)

- Phone or SMS messages (the user deferred them).
- Light, exhaust fan, RGB status LED and the back-door buzzer from `docs/Smart_cradle_algorithm.md`.
  They aren't wired yet. The output module gets one function per device so adding them later
  only touches that module.
- Firmware for the alarm unit itself. This design only defines the radio protocol it must speak.
- Fixing the live-view packet loss found in the H.264 spike (recordings are unaffected).
- Face recognition.

## Anti-goals (failures even if everything "works")

- A baby, or anything else, inside with no alarm, for any reason: lost radio message, restart,
  sensor fault.
- The front door unlocking when the box isn't ready for a drop-off (back door open, not reset).
- Any way to unlock the front door remotely (no API endpoint for it).

## Hardware

| Function | Pin | Notes |
|---|---|---|
| Call button (outside) | GPIO49 | to GND, internal pull-up, LOW = pressed |
| Front door limit switch | GPIO33 | to GND, pull-up. Polarity is a constant, assumed LOW = door closed; checked at bring-up by reading the pins while each door is opened and closed |
| Back door limit switch | GPIO51 | same as front |
| Reset button (inside) | GPIO48 | to GND, pull-up, LOW = pressed |
| Latch relay (solenoid) | GPIO35 | output, active HIGH. GPIO35 is the BOOT_MODE strapping pin: the relay input must not pull it LOW at power-up |
| State LED (two-colour, common GND) | green GPIO31, red GPIO34 | yellow = both on; colours per state in the table below |
| Load cell | HX711 SCK 52 / DT 50 | channel A, gain 128 |
| Temperature | DS18B20 GPIO5 | existing `temp_probe.cpp` |
| Alarm radio | HC-12 on `Serial0` (TX 37 / RX 38) | 9600 8N1 |
| Status LED | onboard LED GPIO3 | blink codes until the RGB LED exists |
| Camera | IMX219 on MIPI-CSI | 1632x1232 H.264, see "Recording" |

Prerequisite: the load cell isn't calibrated yet; the user will supply the calibration factor
(counts per gram). Calibration converts counts to grams but doesn't move the zero point: with
nothing on it the cell reads about 7.45M of the HX711's +8.39M limit, leaving about 930k counts
of headroom if weight pushes the reading up. Headroom in grams = 930,000 / factor. It must
exceed basket + heaviest baby + margin (about 8 kg); if it doesn't, the cell's wiring or mounting
has to change. E02 (saturation) catches it at runtime either way.

## Approaches considered

- **A. One controller task with an explicit `switch (state)` (chosen by the user).** Inputs
  become events, each state sets its outputs on entry, and supporting jobs live in small modules.
  It's easy to read and debug, and matches how `Cradle` is already organised (one task per job).
- B. Table-driven transitions (state + event + condition → action + next state). Compact, but
  the conditions and actions are still code, so following one path means jumping between the
  table and the functions. Too much indirection for about 8 states.
- C. Hierarchical state machine (fault and service parent states). Handles faults elegantly,
  but needs a framework and is harder to follow. Overkill at this size.

Recording format: the user chose **H.264 only** (no JPEG), for both live view and recordings.
The spike (`firmware/StreamH264`) measured about 27 fps at 1632x1232, streaming and SD recording
together, with 0 dropped frames.

## How inputs are read (user's decision: interrupts for the switches)

- The four switches use GPIO interrupts on both edges. The interrupt handler only records the
  time and wakes the controller task (`xTaskNotifyFromISR`). It never changes state or touches
  outputs.
- When the task wakes, it waits out a 20 ms debounce and then acts on the **pin level**, not on
  how many edges fired. Switch bounce and electrical noise from the relay or solenoid can't
  create false events.
- The task also wakes on a 50 ms timer, for the load cell (about 10 readings/s), timeouts,
  temperature and the fault checks. The load cell and the other sensors are polled, not
  interrupt-driven.

## States

```
IDLE ──call button──► UNLOCKED ──front opens──► FRONT_OPEN ──front closes, weight settled──┐
 ▲      (no blocking fault)  │ 30 s, door never opened                                      │
 │                           ▼                                    ≥ BABY_G ─► BABY_INSIDE ─┤
 │◄──────────────────── cycle ends (aborted)          OBJECT_G..BABY_G ─► OBJECT_INSIDE ─┤
 │◄──────────────────── < OBJECT_G: cycle ends (nothing left)                              │
 │                                                                     back door opens     │
 └── back door closes ── WAIT_BACK_CLOSE ◄── reset (tare) ── RETRIEVAL ◄───────────────────┘
```

| State | Latch | Alarm | Recording | LED | Leaves when |
|---|---|---|---|---|---|
| IDLE | locked | off | off | off (red blink: serious fault) | call button pressed and no blocking fault → UNLOCKED |
| UNLOCKED | released | off | **starts** (new cycle folder) | green blink | front door opens → FRONT_OPEN; `UNLOCK_WINDOW` (5 min) → cycle ends "aborted", IDLE |
| FRONT_OPEN | released until the door closes | off | on | yellow | front door closed and weight stable for `SETTLE` (2 s) → classify weight; open longer than `HOLD_OPEN_LIMIT` (120 s) → fault E07 |
| BABY_INSIDE | locked | **ON (baby)** | on | green | back door opens → RETRIEVAL |
| OBJECT_INSIDE | locked | **ON (object)** | on | yellow blink | back door opens → RETRIEVAL |
| RETRIEVAL | locked | **off** (stopped on entry) | on | red blink | reset pressed → tare → WAIT_BACK_CLOSE |
| WAIT_BACK_CLOSE | locked | off | on | red | back door closed → cycle ends "complete", IDLE |

Weight classification when the front door closes (thresholds in grams, configurable). If the
load cell is faulty (E01/E02), there is nothing to classify: the box goes to BABY_INSIDE and
sends `ON UNVERIFIED`, so every drop-off raises the alarm (see "Fault policy").
- At or above `BABY_G` (proposal: 500 g) → BABY_INSIDE.
- At or above `OBJECT_G` (proposal: 100 g) but below `BABY_G` → OBJECT_INSIDE. The alarm still
  sounds, with a different code, because staff must check anything left in the box.
- Below `OBJECT_G` → nothing was left (the parent changed their mind). The cycle ends and the
  box returns to IDLE.

Latch (changed 2026-12-09 at the user's request): the relay is released when UNLOCKED is
entered and stays released while the front door is open, so the parent has both hands for the
baby. It relocks at the first step with the front door closed again, or after `UNLOCK_WINDOW`
(5 min) if the door is never opened. Check that the solenoid tolerates being powered that long.

Reset (changed 2026-12-09 at the user's request): in RETRIEVAL with a platform the scale shows
empty (below `OBJECT_G`), reset tares and goes to WAIT_BACK_CLOSE as before. Anywhere else in a
cycle, with weight still on the platform, or with a scale that can't be trusted (E01/E02), reset
cancels the cycle ("reset": IDLE, latch locked, alarm off, no tare) and staff get a Telegram
message naming the state it cancelled. Reset never tares a platform it can't show to be empty:
a 5 kg test weight became the zero that way on 2026-12-09. The first zero is set over USB (`tare`).
In IDLE reset is logged and ignored (the 5 s hold still opens setup mode).

## Restart and power cuts

Saved in flash (NVS): current state, cycle number and folder, tare offset, calibration factor.
Saved on every state change; never re-tared at boot.

On boot:
- Saved state BABY_INSIDE or OBJECT_INSIDE → go back to it and send the alarm again.
- Saved state UNLOCKED or FRONT_OPEN → read the door and the weight. Front door closed and
  weight ≥ `OBJECT_G` → classify as above (alarm). Otherwise → end the cycle as "interrupted"
  and go to IDLE.
- Saved state RETRIEVAL or WAIT_BACK_CLOSE → resume.
- Saved state IDLE but weight ≥ `OBJECT_G` → fault E12 (critical, alarm).
- Recording restarts in a new chunk of the same cycle folder.
- No startup failure stops the firmware. Today `Cradle` halts in `fail()` when the camera or
  Wi-Fi doesn't come up; that becomes a fault (E11) or a logged warning and the controller runs
  anyway. *(Added while planning.)*
- The controller task is registered with the task watchdog: if it stalls, the board restarts and
  resumes from the saved state. *(Added while planning.)*

## Alarm radio protocol (HC-12)

Text frames, one per line, with a checksum so the board's boot junk and radio noise are ignored:

```
$SC,<seq>,<cmd>[,<arg>]*<XX>\n      cradle -> alarm unit     XX = CRC-8 of the text between $ and *, hex
$AU,<seq>,ACK*<XX>\n                 alarm unit -> cradle
```

| cmd | arg | Meaning |
|---|---|---|
| `ON` | `BABY`, `OBJECT`, `UNVERIFIED` (load cell faulty) or `FAULT:Exx` | start the alarm |
| `OFF` | — | stop the alarm |
| `PING` | state name | link check every 5 s |

- The cradle resends `ON`/`OFF` every 1 s until it gets the matching `ACK`. After 30 s with no
  `ACK` it raises fault E09.
- Requirement for the future alarm unit: if it hears no frame for 20 s, it sounds its own
  "link lost" alarm. That covers the cradle losing power or the radio failing, which the cradle
  can't report itself.

## Recording and logs

- The recorder runs on core 1 (camera → H.264), as in the spike. A writer task on core 0 empties
  a PSRAM ring buffer to the SD card.
- One folder per cycle: `/cycles/NNNN_YYYYMMDD-HHMMSS/` (just `NNNN` if the clock isn't set).
- Video: `video_000.mp4`, `video_001.mp4`, … one per minute, written as **fragmented MP4**, about
  1 s per fragment, so a power cut loses at most the last second. This needs an extension of
  `firmware/VideoToSD/mp4_writer.cpp`, which currently buffers whole clips in memory.
- `events.log` in the same folder: one line per event, with time, state, event, weight and
  temperature (state changes, switch edges, alarm sent/acknowledged, faults raised/cleared).
- `/cycles/system.log` for events outside a cycle (boot, faults while IDLE).
- The clock comes from NTP over Wi-Fi.
- The live view stays as in the spike (H.264 over UDP), recording takes priority, and the bitrate
  is fixed during a cycle.

## Error codes

The fault monitor runs every tick and keeps a set of active faults. Each fault has a code, a
severity and a message. Faults are cleared automatically when the condition goes away, except
"latched" ones, which clear on reset.

| Code | Condition | Severity |
|---|---|---|
| E01 | Load cell gives no data for 2 s | warning; drop-offs alarm as `UNVERIFIED` |
| E02 | Load cell saturated (raw within 2% of the HX711 limit) or not stable at tare | warning; drop-offs alarm as `UNVERIFIED` |
| E03 | Temperature sensor gives no valid reading for 10 s | warning |
| E04 | Temperature ≥ 40 °C | blocking; critical if a baby or object is inside |
| E05 | Back door open while IDLE | blocking (clears when closed) |
| E06 | Front door opens while the latch is locked (forced, or the latch failed) | critical, latched |
| E07 | Front door held open longer than `HOLD_OPEN_LIMIT` (jammed) | critical |
| E08 | Unlocked but the front door never opened within `UNLOCK_WINDOW` | warning (logged) |
| E09 | No `ACK` from the alarm unit for 30 s | critical; the local speaker also sounds |
| E10 | SD card missing, full or write error | warning |
| E11 | Camera stopped delivering frames | warning |
| E12 | Weight ≥ `OBJECT_G` with no active cycle (not checked while E01/E02 are active) | critical, latched |
| E13 | Weight drops below `OBJECT_G` while BABY/OBJECT_INSIDE and the back door is closed (not checked while E01/E02 are active) | critical, latched |
| E14 | Not reset: the call button is pressed while the box is in RETRIEVAL or WAIT_BACK_CLOSE | blocking (logged) |

### Fault policy (user's decision)

The box refuses a drop-off **only** when it would be unsafe for the baby: back door open (E05),
cabin at 40 °C or more (E04), or the previous cycle not reset (E14). A broken camera, SD card,
temperature sensor or load cell does **not** lock the box: a parent finding it locked might leave
the baby somewhere worse. Without a working load cell, every drop-off is treated as a baby and
sounds the alarm (`ON UNVERIFIED`).

Severity:
- **Blocking:** the call button is ignored; the box won't accept a drop-off.
- **Critical:** sends `ON FAULT:Exx` to the staff room.
- **Warning:** logged and reported only.

Faults are reported through the event log, `/api/status` (`state`, `cycle`, `weight_g`,
`faults: [...]`), the LED (red-phase blink count = code number, repeated) and the HC-12 for
critical faults.

## Code layout (in `firmware/Cradle`)

- `controller.cpp`: the task, the states and the transitions.
- `inputs.cpp`: switch ISRs, debounce, load-cell reading and weight classification.
- `outputs.cpp`: latch relay, LED. Light, fan and RGB LED later.
- `alarm_link.cpp`: HC-12 framing, sequence numbers, resend, ACK, PING.
- `faults.cpp`: fault table and checks.
- `recorder.cpp`: H.264 capture, fragmented MP4 writer, chunking (replaces the JPEG preview path).
- `cycle_log.cpp`: cycle folders, `events.log`, `system.log`.
- `settings.cpp`: NVS for state, tare, calibration and thresholds.
- `/api/status` gains the fields above; settings (thresholds, timeouts) can be read and written
  through the API. There is no API for unlocking or resetting.

## Left to the builder

- Exact debounce and settle timings within the ranges above.
- The fragmented-MP4 box layout.
- Task priorities and stack sizes.
- Port of the app's live viewer from JPEG to WebCodecs (as in `scripts/h264_view.html`).

## Decisions and calls

- Fault policy: the user chose the proposal above (refuse only when unsafe; degrade to always alarm).
- Latch: locked by default, opens while powered (confirmed by the user). The relay is driven as a
  pulse: on when UNLOCKED is entered, off when the door opens or after 10 s at most. The relay
  isn't wired yet; its pin and active level are constants.
- Door switch polarity: a constant, assumed LOW = closed, checked at bring-up. *My call.*
- Thresholds `BABY_G` 500 g and `OBJECT_G` 100 g, and the timeouts: *my proposals*, configurable
  through the API.
- Light, fan, RGB LED and buzzer are out of this version; the user will add them next.
