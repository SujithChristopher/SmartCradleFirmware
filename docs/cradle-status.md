# Cradle firmware: status (2026-12-09)

Plan 1 of 2 (drop-off state machine) is built and running on the bench board. Plan 2 (H.264
cycle recording + app viewer) has not started; `firmware/Cradle/recorder.cpp` is a stub that only
logs. Design: `docs/superpowers/specs/2026-12-09-cradle-state-machine-design.md`; plan:
`docs/superpowers/plans/2026-12-09-cradle-state-machine.md`. This file records what changed from
them and what is still unverified.

## Not yet tested on the box (do these before trusting it)

1. **Door switch polarity.** Both doors read "open" on the bench (E05). Either the switches are
   not connected or `DOOR_CLOSED_LEVEL` in `cradle.h` is inverted. Watch the boot line
   `switches: call=.. front=.. back=.. reset=..` while pressing each switch.
2. **Full cycle with weight.** Call, front door open/close with ~3 kg, back door open, take the
   basket out, reset, back door close. Check `/cycles/NNNN_YYYYMMDD-HHMMSS/events.log` on the SD.
3. **Restart in BABY_INSIDE.** Power-cut with weight inside; after boot the alarm must resume
   (and say BABY, not UNVERIFIED, once the scale is calibrated).
4. **No SD card.** A cycle without a card must still run, logging to USB only (E10).
5. **E15 / reset refusal** on real hardware (see below).

## Commissioning

- **Load cell:** set the calibration factor over USB, `cal <factor>`, then `tare` with the empty
  basket (IDLE only). Until both are done E02 stays on and every drop-off alarms UNVERIFIED.
  Open question: the firmware reads HX711 **channel A** (x128); `LoadCellCalibration.ino` uses
  channel B. Confirm the wiring.
- **Temperature:** the DS18B20 on GPIO5 is not reading on the bench board (E03).
- **Alarm unit:** the bench board is in **bench mode** (`alarm_required = false`, stored in NVS, so
  it survives reflashing). Type `bench off` over USB when the staff-room unit is installed;
  `/api/status` shows `"bench_mode"`.
- **Latch relay:** `PIN_LATCH` is -1 (not wired). When wired, drive the pin to the locked level
  first thing in `setup()`.

## Decisions made beyond the spec (review before deployment)

- **E15 "not retrieved"** (critical, latched, re-sends ON:FAULT:E15): in RETRIEVAL, the back door is
  closed again with weight >= `object_g` for `weight_persist_ms`, or 15 min pass without a reset.
- **Reset is refused** in RETRIEVAL while the scale reads >= `object_g` (it would tare the baby's
  weight to zero). With a broken scale reset is allowed. The USB `tare` is refused while E12 is on.
- **PING carries the desired alarm:** `$SC,<seq>,PING,<STATE>:<desired>*XX`, e.g.
  `PING,IDLE:ON:FAULT:E12` or `PING,BABY_INSIDE:ON:BABY`, so a restarted alarm unit relearns the
  alarm. The alarm-unit firmware must act on this field.
- **Settings API is bounded:** object_g 20..300, baby_g > object_g and <= 2000, unlock_window_ms
  3000..15000, settle_ms 500..10000, hold_open_limit_ms 30000..600000, weight_persist_ms
  500..10000, over_temp_c 20..60. `cal_factor` and `alarm_required` are read-only over HTTP (a
  single LAN request could otherwise switch the alarm off); set them over USB.
- Restore from UNLOCKED/FRONT_OPEN with the front door open resumes FRONT_OPEN.
- Switch debounce: a level counts once it has been stable 20 ms after the last edge.
- An uncalibrated scale counts as E02 (drop-offs alarm UNVERIFIED).
- At boot the firmware waits up to 2.5 s for 12 HX711 conversions before restoring the saved
  state; E01 means no conversion for 2 s.
- The time zone (IST) is set at boot; without NTP the logs use uptime (`+12.345s`) and cycle
  folders are named `NNNN` only.

## Known minor issues (deferred)

- Creating the cycle folder runs in the controller task; a dying SD card could stall it into
  the 10 s watchdog.
- SD remount from the HTTP task races the log writer; a pulled card is not detected (E10 stays
  off) until reboot.
- Hardware settings saved from HTTP/USB and by a tare at the same moment can overwrite each other.
- FRONT_OPEN classifies after the door has been closed 2 s, without waiting for the weight to
  settle (the spec says "and weight stable").
- One failed tare keeps E02 on until the next good tare.
- E14 is only logged, never part of the fault set or `/api/status`.
- E11/E03 flash briefly at every boot (`loop()` starts after Wi-Fi).
- Boot log prints interpreted door states, not raw pin levels.
- The LED blink code shows only the lowest active fault.
- A tare blocks the controller for up to 5 s.
- Boot/IDF output on UART0 goes out over the HC-12.
