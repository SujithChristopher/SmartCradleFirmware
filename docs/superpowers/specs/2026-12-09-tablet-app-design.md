# SmartCradle tablet app: overview, weight, and Wi-Fi change over Bluetooth

Date: 2026-12-09
Status: approved in conversation (approach A, setup mode on a long reset press while IDLE, per-box PIN)

## Intent

Staff in the same building need a quick overview of the safe-haven box on an Android tablet that sits
near the box and is on the same Wi-Fi. The existing Tauri + Svelte viewer (`app/`) already shows live
video, temperature, the speaker and SD files on Windows; the user likes its look. This work brings it to
the Android tablet, adds what the overview is missing (the box's state, faults and the load cell), and
adds a Settings tab from which the box can be moved to a different Wi-Fi router.

All day-to-day monitoring goes over Wi-Fi (the existing HTTP API and UDP video stream). Bluetooth (BLE)
is used only to change the router the box is connected to.

## Goals

- The app builds and runs on the user's Android tablet (USB debugging is enabled), and still runs on Windows.
- Live tab: a state banner (state, active faults, alarm link, bench mode), a weight card next to the
  temperature card, the video as today.
- Settings tab: the cradle address field (moved out of the header pop-up), the box's Wi-Fi change over
  BLE, and the controller thresholds shown read-only.
- The box keeps its Wi-Fi network in NVS, so a changed router survives reboots and reflashing.

## Non-goals

- A troubleshooting tab (the user wants one later; not now).
- Editing thresholds, tare or calibration from the app.
- Anything over the internet, notifications, or multiple boxes.
- Monitoring over BLE.

## Anti-goals (a failure even if it technically works)

- Anyone within Bluetooth range can change the box's network. The Wi-Fi service must only exist during
  setup mode, and only a tablet paired with the box's PIN can read or write it.
- A typo in the new password strands the box off-line. The box must fall back to its previous network
  when the new one does not connect.
- The BLE work disturbs the safety logic: the state machine, alarm and logs keep running unchanged
  throughout setup mode and the Wi-Fi switch.

## Constraints

- Board: FireBeetle 2 ESP32-P4; Wi-Fi and BLE both go through the onboard ESP32-C6 (esp-hosted).
  Arduino core esp32 4.0.0, new `BLE.h` API, NimBLE stack, `PartitionScheme=huge_app`.
- Spike (2026-12-09, `firmware/BleSpike`, throwaway) showed on this board: advertising, connect from a
  PC, read, write, and notifications, while Wi-Fi stayed connected (RSSI around -40 dBm). Characteristic
  permissions must match properties (e.g. a read+notify characteristic takes `BLEPermission::ReadOpen`,
  not `ReadWriteOpen`, or creation fails silently). The library supports a static passkey with
  `BLESecurity` (`setIOCapability(DisplayOnly)`, see the core's `ServerSecure` example) and
  `ReadEncrypted`/`WriteEncrypted`-style permissions.
- Build machine has the Android SDK, NDK 29, JDK 21 and the Rust Android targets. The Tauri Android
  project has not been initialised yet (`app/src-tauri/gen/android` does not exist).
- The firmware has deliberately no HTTP endpoint that unlocks the door or resets a cycle; this work adds none.
- The reset button (GPIO48) already means "baby retrieved / acknowledge" in the state machine.

## Approaches considered

- **A. Own small BLE service (chosen).** One custom GATT service on the box for the network name,
  password, apply, and the result. The app uses an existing Tauri BLE plugin. Fully under our control,
  least code. Chosen by the user.
- B. Espressif's standard Wi-Fi provisioning protocol. Proven protocol with built-in security, but the
  app would need a hand-written Kotlin plugin around Espressif's Android library or a reimplementation
  of its message format, and it is unclear whether that provisioning manager runs on the P4's hosted BLE.
- C. No BLE: the box opens its own hotspot in setup mode. Avoids BLE, but the tablet has to leave the
  building Wi-Fi during setup, and it is not what the user asked for.

## Decisions

### Setup mode (firmware)

- Holding the reset button for 5 s **while the state is IDLE** opens setup mode for 5 minutes. In any
  other state the long press is ignored and the button keeps its normal meaning. The initial press
  still reaches the state machine exactly as today (in IDLE it is logged as an ignored button); only the
  hold time is new.
- On opening: one short beep on the box speaker (GPIO4), a `logf` line, and BLE advertising starts.
  On closing (timeout, or 30 s after a successful change): advertising stops and any BLE client is
  disconnected. `/api/status` reports `setup_mode` true/false.
- The BLE stack is initialised at boot (so hosted BLE is known to work before anyone needs it) but does
  not advertise outside setup mode.
- USB command `setup` opens setup mode too (bench use), and `status` prints the pairing PIN.

### Pairing PIN (firmware)

- Each box creates a random 6-digit PIN on first boot (`esp_random`, 100000..999999), keeps it in NVS,
  and never changes it unless `pin new` is sent over USB. It is printed by the USB `status` command and
  goes on a label on the box.
- `BLESecurity` with a static passkey, IO capability DisplayOnly, bonding on. Android shows its own
  system pairing dialog asking for the PIN the first time.

### BLE service (firmware), all characteristics need an encrypted, authenticated link

| Characteristic | Properties | Content |
|---|---|---|
| `networks` | read | JSON list of networks the box can see, strongest first, at most 12: `[{"ssid":"Hope","rssi":-48,"open":false}]`. Scanned when setup mode opens and again on each read older than 10 s. |
| `ssid` | write | New network name, UTF-8, 1..32 bytes. |
| `password` | write | New password, 0..63 bytes (0 = open network). Never readable. |
| `apply` | write | Any write starts the switch with the last written ssid/password. |
| `result` | read, notify | JSON: `{"state":"idle|connecting|connected|failed","ssid":"...","ip":"192.168.1.40","error":"wrong password|not found|timeout"}` |

UUIDs: one base `5c0a1xxx-7a1e-4f6b-9c2d-3e1b8a4d0c01` (service `...1000...`, characteristics
`...1001...` onwards), fixed in a shared header and in the app.

### Switching networks (firmware)

- `apply` is refused (`result` = failed, error "box busy") unless the state machine is IDLE, so a cycle
  that starts during the setup window never loses its Wi-Fi monitoring (my call, not discussed).
- On `apply`: `result` = connecting; disconnect and `WiFi.begin(new)`; wait up to 20 s.
- Success: save ssid/password to NVS (Preferences namespace `net`), `result` = connected with the new IP.
- Failure: `result` = failed with the reason, reconnect to the previous network (NVS, or the compiled-in
  `WIFI_SSID` when nothing was ever saved). NVS keeps the previous network.
- At boot: connect to the NVS network if there is one, otherwise the compiled-in one. If the NVS network
  does not connect within 20 s, also try the compiled-in one, so a box that moves back to the original
  building still comes up.
- The switch runs in its own task or as a non-blocking state machine: the controller task (core 0, 50 ms
  tick, task watchdog) and the camera loop must not block on it.

### Live tab (app)

```
┌ SmartCradle   [Live] [Files] [Settings]       🌡 24.1 °C   ● 192.168.0.179 ┐
│ IDLE · no faults · alarm link OK                                          │
│ ┌──────────────────────────────┐  ┌ TEMPERATURE ─┐                        │
│ │                              │  │ 24.1 °C      │                        │
│ │         live video           │  ├ WEIGHT ──────┤                        │
│ │                              │  │ 0 g  ▁▁▂▁▁   │                        │
│ └──────────────────────────────┘  └──────────────┘                        │
└───────────────────────────────────────────────────────────────────────────┘
```

- State banner from `/api/status` `cradle`: state name, cycle number when one is running, active faults
  by code and name (colour by severity: none = calm, any fault = amber, Critical = red), alarm link
  OK/lost, and "bench mode" when the alarm is not required. Shows "box not reachable" when status fails.
- Weight card: current `weight_g`, "scale fault" when `scale_ok` is false, and a sparkline of the last
  60 s built in the app from polling (status poll moves from 2 s to 1 s while the Live tab is visible).
  Until the calibration factor is set the box reports raw counts; the card shows the number as given
  (no special casing; calibration is a firmware commissioning step).
- Speaker card stays; temperature card stays.

### Settings tab (app)

- **Cradle address**: the field from today's header pop-up (empty = discover automatically). The header
  connection pill opens this tab instead of the pop-up.
- **Box Wi-Fi (Bluetooth)**: shows the steps: "hold the reset button on the box for 5 seconds" → scan for
  the box (name `SmartCradle-xxxx`, last 4 hex of the BLE address) → connect (Android asks for the PIN on
  first use) → pick a network from `networks` or type one → password → Apply → live result. On success
  the app shows the new IP and, if the tablet is not on that network, says to move the tablet to it.
  The app then forgets the old address and rediscovers.
- **Thresholds**: `GET /api/settings` shown read-only with units.
- On Windows the same BLE flow works if the PC has Bluetooth (the spike connected from this PC).

### App platform

- Tauri 2 Android target (`tauri android init`), debug builds installed to the tablet over USB
  (`tauri android dev` / `build` + `adb install`).
- BLE through `tauri-plugin-blec` (btleplug-based, Android + desktop). First plan task verifies that it
  scans, connects, reads, writes and subscribes on the tablet, and that Android's pairing dialog appears
  for encrypted characteristics; if it cannot, fall back to a small Kotlin Tauri plugin using Android's
  `BluetoothGatt` directly.
- Android permissions: `BLUETOOTH_SCAN` (neverForLocation), `BLUETOOTH_CONNECT`, plus
  `ACCESS_FINE_LOCATION` for Android 11 and older; `INTERNET` and cleartext HTTP to the box are already
  needed for the existing API (the Rust `reqwest` path), and UDP receive for the video stream.

## Left to the builder

- File layout of the new firmware module (e.g. `ble_setup.cpp`, `net_config.cpp`) and of the app
  components, following the existing patterns (`board.svelte.ts`, one component per card).
- Long-press timing goes through the existing debounced inputs; the 5 s hold and the 5 min window are
  constants. Whether the hold detection lives in `cradle_logic` (host-testable) or `controller.cpp`;
  host tests are expected for anything that can live in pure logic (hold timing, IDLE-only rule,
  window timeout, JSON for `result`, ssid/password validation).
- Colours and exact wording, within the current theme.

## Risks

- Android BLE plugin maturity (handled by the first plan task and the Kotlin fallback).
- esp-hosted: Wi-Fi reconnect and BLE share the C6; the switch is tested with a BLE client connected.
- UDP video on Android (multicast/broadcast discovery may need a `WifiManager.MulticastLock`); checked
  when the app first runs on the tablet.
