# Tablet App Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Run the SmartCradle viewer on the Android tablet with a state banner, a weight card and a Settings tab, and let staff move the box to another Wi-Fi router over BLE during a button-opened setup mode.

**Architecture:** Firmware: hardware-free logic (`setup_logic.*`: setup window, network switch, JSON, PIN) is host-tested like `cradle_logic`; thin adapters do NVS + Wi-Fi (`net_config.cpp`) and the BLE GATT service (`ble_setup.cpp`); the controller feeds the setup window every tick. App: the existing Tauri 2 + Svelte 5 viewer gains an Android target, `tauri-plugin-blec` for BLE, and three new components (banner, weight card, settings).

**Tech Stack:** ESP32-P4 Arduino core esp32 4.0.0 (`BLE.h` new API, NimBLE over esp-hosted), `Preferences`, `WiFi`; Tauri 2, Svelte 5 runes, TypeScript, `tauri-plugin-blec` 0.20 / `@mnlphlp/plugin-blec` 0.20; Android SDK + NDK 29, JDK 21.

**Spec:** `docs/superpowers/specs/2026-12-09-tablet-app-design.md`

## Global Constraints

- Firmware FQBN `esp32:esp32:dfrobot_firebeetle2_esp32p4:PartitionScheme=huge_app`, `--libraries .\libraries`, run from `firmware/`; arduino-cli at `C:\Users\Pintu\Documents\CableScope\tools\arduino-cli\arduino-cli.exe`; board on COM3.
- Host tests: `sh firmware/Cradle/test/run_tests.sh` (Git Bash); the whole suite stays green (60 tests before this plan).
- The safety logic must not block: nothing new runs inside the controller tick except `SetupWindow::step` and flag writes; Wi-Fi switching and BLE run in their own task.
- No HTTP endpoint that unlocks the door, resets a cycle, or changes Wi-Fi; the Wi-Fi change exists only over BLE.
- BLE Wi-Fi characteristics need an encrypted, authenticated (passkey) link; the service advertises only while setup mode is open.
- Setup mode: reset held 5000 ms while IDLE opens it for 300000 ms; closes 30000 ms after a successful switch; USB `setup` opens it too.
- `apply` refused unless IDLE ("box busy"); switch timeout 20000 ms, then revert to the previous network.
- PIN: 6 digits, 100000..999999, from `esp_random`, NVS, changed only by USB `pin new`.
- BLE name `SmartCradle-XXXX` (last 4 hex digits of the BLE address, uppercase).
- UUID base `5c0a1xxx-7a1e-4f6b-9c2d-3e1b8a4d0c01`: service `5c0a1000-…`, `networks` `5c0a1001-…`, `ssid` `5c0a1002-…`, `password` `5c0a1003-…`, `apply` `5c0a1004-…`, `result` `5c0a1005-…`.
- NVS namespace for networks: `net` (keys `ssid`, `pass`, `pin`).
- App keeps the current dark theme (`--bg #0b1020`, `--card #141b2d`, `--accent #5cc8d8`), still builds for Windows, `npm run check` clean.
- Wi-Fi secrets file `firmware/libraries/WifiSecrets/src/wifi_secrets.h` is never printed or committed. Commit only with the user's go-ahead (they approved this plan's commit steps when they approve the plan).

## Review Focus

1. SSIDs containing `"`, `\`, control bytes or UTF-8 (e.g. `Café "Hope"`) must come out as valid JSON in `networks` and `result` — test `json_escapes_ssid` (Task 2).
2. A password of 1–7 bytes (impossible for WPA2) is rejected before Wi-Fi is touched, with "bad password" — test `apply_rejects_short_password` (Task 2).
3. Reset held through boot, or a cycle starting while reset is held, must not open setup mode — tests `held_from_boot_does_not_open` and `hold_cancelled_when_state_leaves_idle` (Task 2).
4. A second `apply` while one is connecting is refused ("already switching"), and a network list that does not fit 512 bytes is truncated to whole entries — tests `apply_while_connecting_refused`, `networks_truncated_to_fit` (Task 2).
5. The tablet losing the box mid-switch: the banner must show "box not reachable" rather than the last state as current — checked on the tablet in Task 7, step "pull Wi-Fi".

---

### Task 1: Android build and BLE plugin proof on the tablet

Risk first: the app must run on the tablet and `tauri-plugin-blec` must scan, connect, read, write, subscribe and trigger Android's pairing dialog.

**Files:**
- Modify: `firmware/BleSpike/BleSpike.ino` (throwaway, uncommitted): add a characteristic `5c0a0004-7a1e-4f6b-9c2d-3e1b8a4d0c01` with `BLEProperty::Read | BLEProperty::Write` and an encrypted+authenticated permission (see the core's `ServerSecure` example for the exact `BLEPermission` names), `BLESecurity` static passkey `123456`, IO capability `DisplayOnly`, bonding on.
- Modify: `app/src-tauri/Cargo.toml` (`tauri-plugin-blec = "0.20"`), `app/src-tauri/src/lib.rs` (`.plugin(tauri_plugin_blec::init())`), `app/src-tauri/capabilities/default.json` (`"blec:default"`), `app/package.json` (`@mnlphlp/plugin-blec` `^0.20.0`).
- Create: `app/src-tauri/gen/android/**` via `npm run tauri android init`; add to its `AndroidManifest.xml`: `BLUETOOTH_SCAN` (`android:usesPermissionFlags="neverForLocation"`), `BLUETOOTH_CONNECT`, `ACCESS_FINE_LOCATION` with `android:maxSdkVersion="30"`, `INTERNET`, `CHANGE_WIFI_MULTICAST_STATE`, and `android:usesCleartextTraffic="true"` on `<application>`.
- Create (temporary, removed in Task 6): `app/src/lib/BleProbe.svelte`, a button on the Live tab that scans 5 s for names starting `SmartCradle`, connects, reads `5c0a0002`, writes `"hello from tablet"`, subscribes to `5c0a0003` for 3 s, reads `5c0a0004`, and lists each result.

**Interfaces:**
- Produces: a working Android build command (`cd app; npm run tauri android dev` with the tablet attached), and the knowledge whether blec triggers pairing. If it does not, Task 6 uses a Kotlin plugin instead (ledger ruling).

- [ ] **Step 1:** Ask the user to accept the "Allow USB debugging" prompt; `adb devices` shows the tablet as `device` (not `offline`).
- [ ] **Step 2:** `npm run tauri android init`, add the manifest entries above, `npm run tauri android dev`. Expected: the existing app opens on the tablet; video plays (if no frames arrive, add a `WifiManager.MulticastLock` acquire in the generated `MainActivity.kt` and retry); `/api/status` works (temperature shows).
- [ ] **Step 3:** Add the blec plugin + BleProbe, flash the extended BleSpike, run on the tablet. Expected: scan finds `SmartCradle-BLE`, read gives `hello from cradle`, the P4 log shows `BLE write: "hello from tablet"`, ≥2 notifications, and reading `5c0a0004` makes Android show its PIN dialog; after entering `123456` the read succeeds.
- [ ] **Step 4:** `npm run check` clean; `npm run tauri dev` still runs on Windows.
- [ ] **Step 5:** Commit (`app/` changes incl. `gen/android`, without build outputs; not BleSpike): `git commit -m "app: Android target and BLE plugin"`.

---

### Task 2: Setup logic (host-tested)

**Files:**
- Create: `firmware/Cradle/setup_logic.h`, `firmware/Cradle/setup_logic.cpp`, `firmware/Cradle/test/test_setup.cpp`
- Modify: `firmware/Cradle/test/run_tests.sh` (compile `../setup_logic.cpp`)

**Interfaces:**
- Consumes: `cradle::State` from `cradle_logic.h`.
- Produces (namespace `cradle`):
  - `class SetupWindow { public: static const uint32_t kHoldMs = 5000, kWindowMs = 300000, kCloseAfterOkMs = 30000; bool step(bool reset_pressed, State st, uint32_t now_ms); /* true on the tick it opens */ void open(uint32_t now_ms); void closeSoon(uint32_t now_ms); bool isOpen() const; uint32_t remainingMs(uint32_t now_ms) const; };`
  - `enum class NetPhase : uint8_t { Idle, Connecting, Connected, Failed };`
  - `enum class NetAction : uint8_t { None, BeginNew, SaveNew, RevertOld };`
  - `class NetSwitch { public: static const uint32_t kTimeoutMs = 20000; void setSsid(const char *s, size_t n); void setPassword(const char *p, size_t n); const char *apply(State st, uint32_t now_ms); /* nullptr = accepted (phase Connecting), else "box busy" | "bad ssid" | "bad password" | "already switching" */ NetAction takeAction(); /* BeginNew once after apply */ void step(bool wifi_connected, bool wrong_password, bool not_found, uint32_t now_ms); NetPhase phase() const; const char *ssid() const; const char *password() const; const char *error() const; /* "wrong password" | "not found" | "timeout" | apply errors */ };` — `step` sets Connected + action SaveNew, or Failed + action RevertOld.
  - `struct NetEntry { char ssid[33]; int8_t rssi; bool open; };`
  - `size_t formatNetworks(char *buf, size_t cap, NetEntry *e, size_t n);` — sorts strongest first, drops empty SSIDs and duplicates (keeps strongest), at most 12, only whole entries that fit, always valid JSON (`[]` minimum).
  - `size_t formatResult(char *buf, size_t cap, const NetSwitch &s, const char *ip);` — `{"state":"idle|connecting|connected|failed","ssid":"…","ip":"…","error":"…"}` (`ip` only when connected, `error` only when failed).
  - `uint32_t pinFromRandom(uint32_t r);` → `100000 + r % 900000`.

- [ ] **Step 1: Write the failing tests** in `test_setup.cpp` (fixture style of `test/fixture.h`: step every 50 ms):
  - `hold_5s_in_idle_opens` — reset held, Idle, 4950 ms → closed; 5000 ms → `step` returns true once, `isOpen()`.
  - `held_from_boot_does_not_open` — pressed on the first step, held 10 s → closed; release, hold 5 s → opens.
  - `hold_cancelled_when_state_leaves_idle` — held 3 s Idle, then state `CallReceived` (use any non-Idle state) for 3 s → closed.
  - `hold_outside_idle_ignored` — non-Idle, 10 s held → closed.
  - `window_closes_after_5_min` / `close_soon_after_success` (30 s) / `usb_open`.
  - `apply_refused_unless_idle` → `"box busy"`; `apply_rejects_short_password` (`"abc"` → `"bad password"`; length 0 and 8..63 accepted; 64 rejected); `apply_rejects_bad_ssid` (empty, 33 bytes).
  - `apply_while_connecting_refused` → `"already switching"`.
  - `switch_success_saves` — apply, `takeAction()==BeginNew`, `step(true,…)` → Connected, `takeAction()==SaveNew`.
  - `switch_timeout_reverts` — no connection for 20000 ms → Failed, error `"timeout"`, `RevertOld`; `switch_wrong_password_reverts`; `switch_not_found_reverts`.
  - `networks_sorted_dedup_max12`, `networks_truncated_to_fit` (cap 120, long SSIDs → valid JSON, whole entries), `networks_empty` → `[]`.
  - `json_escapes_ssid` — SSID `Ca\xC3\xA9 "Hope"\\x` with a `\x01` byte → `formatResult` contains `Ca\xC3\xA9 \"Hope\"\\\\x\\u0001`, valid JSON.
  - `result_json_states` — idle / connecting / connected with ip / failed with error, exact strings.
  - `pin_range` — `pinFromRandom(0)==100000`, `pinFromRandom(899999)==999999`, `pinFromRandom(900000)==100000`.
- [ ] **Step 2:** `sh firmware/Cradle/test/run_tests.sh` → fails to compile (no `setup_logic.h`).
- [ ] **Step 3:** Implement `setup_logic.h/.cpp` to the interfaces above (no Arduino includes, like `cradle_logic`).
- [ ] **Step 4:** Run the suite → all pass (60 old + new).
- [ ] **Step 5:** Commit `git commit -m "cradle: setup window, network switch and BLE JSON logic"`.

---

### Task 3: Wi-Fi network in NVS and the switch adapter

**Files:**
- Create: `firmware/Cradle/net_config.cpp`
- Modify: `firmware/Cradle/cradle.h` (declarations), `firmware/Cradle/Cradle.ino` (replace `connectWiFi()` with `netBegin()`), `firmware/Cradle/controller.cpp` (USB `net` prints saved SSID, never the password)

**Interfaces:**
- Consumes: `NetSwitch`, `NetAction`, `NetEntry`, `formatNetworks`, `formatResult` (Task 2).
- Produces (`cradle.h`):
  - `void netBegin();` — blocking at boot (≤ 2×20 s): NVS network first, then the compiled-in `WIFI_SSID` if NVS fails or is empty; same `WiFi.mode/setSleep(false)/setAutoReconnect(true)` as today; prints `Wi-Fi OK ip=… ssid=…`.
  - `const char *netApply(const char *ssid, size_t ssid_len, const char *pwd, size_t pwd_len, cradle::State st);` — thread-safe, returns `NetSwitch::apply`'s error or nullptr; the work happens in task `net` (core 0, priority 2, 4096 stack, 100 ms loop) which performs `NetAction`s (`WiFi.disconnect(); WiFi.begin(new)`, Preferences `net` save of `ssid`/`pass`, revert = `WiFi.begin(previous)`).
  - `size_t netResultJson(char *buf, size_t cap);` and `size_t netScanJson(char *buf, size_t cap, uint32_t max_age_ms);` — scan via `WiFi.scanNetworks(true)` in the `net` task (async), cached; a call with an older cache starts a rescan and returns the cached list.
  - `void netResultListener(void (*fn)());` — called from the `net` task whenever the result JSON changes (BLE notify in Task 4).
  - `wrong_password`/`not_found` come from `WiFi.status()` (`WL_CONNECT_FAILED` / `WL_NO_SSID_AVAIL`); if the hosted driver never reports them, the 20 s timeout covers it (note it in the ledger).

- [ ] **Step 1:** Add a USB bench command in `controller.cpp`: `net set <ssid> <password>` calls `netApply` (only for bench verification; documented), and `net` prints phase/ssid/ip.
- [ ] **Step 2:** Compile + upload Cradle. Expected boot log: `Wi-Fi OK ip=192.168.0.179 ssid=<compiled-in>` (NVS empty).
- [ ] **Step 3:** `net set <real ssid> wrongpass1` → within 20 s `net` shows `failed` (`wrong password` or `timeout`) and the box is back on the old network (HTTP `/api/status` answers).
- [ ] **Step 4:** `net set <real ssid> <real password>` → `connected`, IP shown; reboot → boot log shows the NVS network connected. Clear with `net forget` (removes NVS keys) and reboot → compiled-in network.
- [ ] **Step 5:** During steps 3–4 the controller keeps ticking (USB `status` answers, no task-watchdog reset in the log).
- [ ] **Step 6:** Host suite green; commit `git commit -m "cradle: Wi-Fi network in NVS with safe switching"`.

---

### Task 4: BLE setup service and setup mode on the box

**Files:**
- Create: `firmware/Cradle/ble_setup.cpp`
- Modify: `firmware/Cradle/cradle.h`, `firmware/Cradle/controller.cpp` (feed `SetupWindow`, USB `setup`, `pin new`, PIN in `status`), `firmware/Cradle/Cradle.ino` (`bleSetupBegin()` after `netBegin()`), `firmware/Cradle/http_api.cpp` (`"setup_mode"` in `cradle`, `"critical"` per fault)

**Interfaces:**
- Consumes: `SetupWindow` (Task 2), `netApply`, `netResultJson`, `netScanJson`, `netResultListener` (Task 3), `speakerPlayTone(1000, 150)`.
- Produces:
  - `void bleSetupBegin();` — `BLE.begin("SmartCradle-XXXX")`, security (static passkey = NVS PIN, `DisplayOnly`, bonding), the service and five characteristics with encrypted+authenticated permissions matching their properties, advertising **off**. A BLE task (core 0, priority 2) applies open/close requests.
  - `void bleSetupSetOpen(bool open);` — non-blocking request from the controller; close also disconnects clients.
  - `bool bleSetupIsOpen();`, `uint32_t bleSetupPin();`, `void bleSetupNewPin();`
  - `/api/status` → `cradle.setup_mode` (bool) and each fault `{"code":12,"name":"…","critical":true}` (`cradle::severity(code, state) == Severity::Critical`).
  - Writing `apply` calls `netApply(ssid, password, controller state)`; the refusal text goes into `result` as `failed`.
  - On a `Connected` result the controller calls `SetupWindow::closeSoon`.

- [ ] **Step 1:** Wire `SetupWindow` into the controller tick (`step(in.reset_pressed, machine.state(), in.now_ms)`; on open → `bleSetupSetOpen(true)`, `speakerPlayTone(1000,150)`, `logf("SETUP open")`; on close → `bleSetupSetOpen(false)`, `logf("SETUP closed")`).
- [ ] **Step 2:** Compile + upload. USB `status` shows `pin 123456`-style line; boot log `BLE ready SmartCradle-XXXX (not advertising)`.
- [ ] **Step 3:** From the PC (`uv run --no-project --with bleak python` script in the scratchpad): the box is **not** found while closed; USB `setup` → found; reading `networks` without pairing fails; after Windows pairing with the PIN, `networks` returns JSON; writing a wrong password + apply → `result` notifies `failed` and the box stays reachable; correct one → `connected`.
- [ ] **Step 4:** Hold the physical reset 5 s in IDLE → beep, `SETUP open` in `/sdcard/cycles/system.log`; hold while not IDLE (use bench: press call so state leaves IDLE) → nothing.
- [ ] **Step 5:** `curl http://<ip>/api/status` shows `setup_mode` and `critical`.
- [ ] **Step 6:** Host suite green; commit `git commit -m "cradle: BLE Wi-Fi setup service and setup mode"`.

---

### Task 5: Live tab: state banner and weight card

**Files:**
- Create: `app/src/lib/StateBanner.svelte`, `app/src/lib/WeightCard.svelte`
- Modify: `app/src/lib/board.svelte.ts` (types), `app/src/routes/+page.svelte` (banner above `<main>`, WeightCard under TempCard, poll 1000 ms while the Live tab is visible, else 2000 ms)

**Interfaces:**
- Consumes: `/api/status` (`cradle.state`, `cycle`, `weight_g`, `scale_ok`, `alarm_link`, `bench_mode`, `setup_mode`, `faults[{code,name,critical}]`).
- Produces: `export interface CradleStatus { state: string; cycle: number; cycle_dir: string; weight_g: number; scale_ok: boolean; alarm_link: boolean; bench_mode: boolean; setup_mode: boolean; faults: { code: number; name: string; critical: boolean }[] }` and `Status.cradle: CradleStatus` in `board.svelte.ts`.

- [ ] **Step 1:** Banner: one line `STATE · cycle N (if state ≠ IDLE) · faults "E05 front door open, …" or "no faults" · alarm link OK/lost · bench mode · setup mode`; background calm (card colour) / amber `#5a4410` with any fault / red `#5a1820` with any critical fault; "box not reachable" (red) when `board.statusError` is set or status is null.
- [ ] **Step 2:** WeightCard in TempCard's style: big number `weight_g` rounded to 1 g with unit `g`, "scale fault" label when `!scale_ok`, 60 s sparkline (same SVG approach as TempCard, `WINDOW_MS = 60_000`).
- [ ] **Step 3:** `npm run check` clean; Windows `npm run tauri dev` shows banner + card against the box; tablet `npm run tauri android dev` same.
- [ ] **Step 4:** Commit `git commit -m "app: state banner and weight card"`.

---

### Task 6: Settings tab with the BLE Wi-Fi flow

**Files:**
- Create: `app/src/lib/SettingsView.svelte`, `app/src/lib/BoxWifi.svelte`, `app/src/lib/boxwifi.ts`
- Modify: `app/src/routes/+page.svelte` (third tab `settings`; header pill switches to it; remove the pop-up), `app/src/lib/board.svelte.ts` (`ControllerSettings` type)
- Delete: `app/src/lib/BleProbe.svelte`

**Interfaces:**
- Consumes: blec JS API (`checkPermissions`, `startScan`, `stopScan`, `connect`, `readString`, `sendString`, `subscribeString`, `disconnect`, `setAndroidMtu`), the UUIDs from Global Constraints, `GET /api/settings`.
- Produces (`boxwifi.ts`): `findBoxes(onFound: (d: BleDevice[]) => void, ms = 8000): Promise<void>` (names starting `SmartCradle-`), `openBox(address: string): Promise<void>` (connect, `setAndroidMtu(247)`), `listNetworks(): Promise<{ ssid: string; rssi: number; open: boolean }[]>`, `applyNetwork(ssid: string, password: string, onResult: (r: NetResult) => void): Promise<void>` (write ssid, password, then `apply` = `"1"`, subscribe to `result`), `closeBox(): Promise<void>`; `type NetResult = { state: 'idle'|'connecting'|'connected'|'failed'; ssid?: string; ip?: string; error?: string }`.

- [ ] **Step 1:** SettingsView: card "Cradle address" (moved from the pop-up, same `setManualHost` behaviour, plus the uptime/RSSI/heap line), card "Box Wi-Fi" (BoxWifi), card "Thresholds" (read-only table from `/api/settings`: baby/object weight in g, times in s, over-temperature in °C, cal factor; refresh on tab open).
- [ ] **Step 2:** BoxWifi steps: 1 "Hold the reset button inside the box for 5 seconds (it beeps)" + Search button → list of boxes found → tap → connect (Android PIN dialog on first use; on a pairing error show "Wrong PIN or pairing cancelled") → network list (tap fills the name; manual entry allowed) → password field (show/hide) → Apply → progress "Connecting…" → result: connected shows "Box is now on <ssid> at <ip>. If this tablet is not on <ssid>, switch the tablet's Wi-Fi to it." then `setManualHost('')` and `board.status = null` so discovery runs again; failed shows the error and keeps the form. Disconnect BLE on leaving the tab.
- [ ] **Step 3:** `npm run check` clean.
- [ ] **Step 4:** Tablet: full flow against the box from Task 4 (wrong password → failed, box still reachable; correct → connected, app finds the box again).
- [ ] **Step 5:** Commit `git commit -m "app: Settings tab with Wi-Fi change over Bluetooth"`.

---

### Task 7: End-to-end on the tablet and documentation

**Files:**
- Modify: `docs/cradle-status.md` (setup mode, PIN label, `net`/`setup`/`pin new` commands, tablet build), `CLAUDE.md` (new modules, USB commands, app Android build: `cd app; npm run tauri android dev`), `app/README.md` (replace the template text with build/run for Windows and Android)

- [ ] **Step 1:** Tablet session: Live tab banner/weight/temperature/video; press the call button → banner changes state; put weight on the platform → card follows.
- [ ] **Step 2:** Pull Wi-Fi (switch the box to a wrong network via BLE with a typo, or unplug the router briefly): banner shows "box not reachable" within 3 s and recovers.
- [ ] **Step 3:** Setup window closes by itself after 5 min (box disappears from the scan).
- [ ] **Step 4:** Update the three docs; host suite green; `npm run check` clean.
- [ ] **Step 5:** Commit `git commit -m "docs: tablet app, setup mode and BLE Wi-Fi change"`.
