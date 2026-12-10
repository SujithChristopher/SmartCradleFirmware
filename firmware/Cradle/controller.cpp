// Controller task: runs the drop-off state machine (cradle_logic) every 50 ms on core 0.
//
//   wake on a switch interrupt or every 50 ms -> inputsRead -> Machine::step -> outputs, events
//
// The state is saved to NVS on every change, so after a restart the machine resumes where it
// was (e.g. BABY_INSIDE keeps the alarm on). The task is watched by the task watchdog: if it
// stalls for 10 s the board restarts and resumes from the saved state.
//
// USB serial commands (commissioning, needs physical access):
//   status        print state, weight, faults
//   cal <factor>  set the load-cell calibration factor (counts per gram)
//   tare          zero the scale with the empty basket (IDLE only, refused while E12 is on)
//   say <name>    play a voice prompt: welcome, baby_detected
//   tg ...        Telegram staff messages (see telegram.cpp)
//   led <color>   test the state LED: off|green|red|yellow, "auto" = show the state again
//   bench on|off  bench mode: no alarm unit, E09 off (alarm_required = 0). Turn it off when the
//                 staff-room alarm unit is installed. Shown in /api/status as "bench_mode".
// cal and bench are USB-only on purpose: over HTTP they could switch off the alarm.
#include <WiFi.h>
#include "cradle.h"
#include "notify_logic.h"
#include "setup_logic.h"
#include "esp_task_wdt.h"

using cradle::Event;
using cradle::EventType;
using cradle::State;

static const uint32_t TICK_MS = 50;
static const uint32_t WDT_TIMEOUT_MS = 10000;

static cradle::Machine machine;
static TaskHandle_t s_task;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static ControllerSnapshot s_snap;
static char s_dir[48];
static volatile bool s_settings_dirty;
static cradle::Settings s_new_settings;
static cradle::Inputs s_last_in;
static volatile bool s_ready;  // set once restore() has run
static cradle::SetupWindow s_setup;  // BLE Wi-Fi setup mode (reset held 5 s in IDLE, or USB "setup")
static bool s_setup_was_open = false;

// Opens/closes the BLE service when the setup window changes; beeps on opening.
// st = the state before this step: a reset press that just cancelled a cycle (and so left the
// machine in IDLE) must not count as the start of a setup hold.
static void updateSetup(const cradle::Inputs &in, State st) {
  s_setup.step(in.reset_pressed, st, in.now_ms);
  if (netTakeSwitchOk()) s_setup.closeSoon(in.now_ms);
  const bool open = s_setup.isOpen();
  if (open == s_setup_was_open) return;
  s_setup_was_open = open;
  bleSetupSetOpen(open);
  if (open) {
    speakerPlayTone(1000, 150);
    logf("SETUP open (%s, PIN on the label)", bleSetupName());
  } else {
    logf("SETUP closed");
  }
}

void controllerSnapshot(ControllerSnapshot *out) {
  portENTER_CRITICAL(&s_mux);
  *out = s_snap;
  portEXIT_CRITICAL(&s_mux);
}

void controllerSetSettings(const cradle::Settings &s) {
  portENTER_CRITICAL(&s_mux);
  s_new_settings = s;
  s_settings_dirty = true;
  portEXIT_CRITICAL(&s_mux);
}

static void logEvent(const Event &e, const cradle::Inputs &in) {
  switch (e.type) {
    case EventType::StateChange:
      logf("STATE %s -> %s%s%s w=%.0fg t=%.1fC", cradle::stateName(e.from), cradle::stateName(e.to),
           e.reason ? " " : "", e.reason ? e.reason : "", in.weight_g, in.temp_c);
      break;
    case EventType::FaultRaised: logf("FAULT+ %s", cradle::faultName(e.fault)); break;
    case EventType::FaultCleared: logf("FAULT- E%02u", e.fault); break;
    case EventType::CycleStart: logf("CYCLE START %lu", (unsigned long)machine.cycle()); break;
    case EventType::CycleEnd: logf("CYCLE END %lu %s", (unsigned long)machine.cycle(), e.reason ? e.reason : ""); break;
    case EventType::ButtonIgnored: logf("IGNORED %s", e.reason ? e.reason : ""); break;
    case EventType::TareRequested: logf("TARE requested"); break;
  }
}

// Logs one event; switches the log file at cycle start and end.
static void handleEvent(const Event &e, const cradle::Inputs &in) {
  if (e.type == EventType::CycleStart) logStartCycle(machine.cycle(), s_dir, sizeof s_dir);
  logEvent(e, in);
  cradle::NotifyInfo ni;
  ni.cycle = machine.cycle();
  ni.weight_g = in.weight_g;
  ni.unverified = machine.unverified();
  char msg[300];
  if (cradle::notifyText(e, ni, msg, sizeof msg)) telegramNotify(msg);
  if (e.type == EventType::CycleEnd) {
    logEndCycle();
    s_dir[0] = 0;
  }
}

static void printStatus() {
  Serial.printf("state %s cycle %lu weight %.1fg scale_ok %d temp %.1fC faults:", cradle::stateName(machine.state()),
                (unsigned long)machine.cycle(), s_last_in.weight_g, s_last_in.scale_ok, s_last_in.temp_c);
  for (uint8_t c = 1; c < 32; c++)
    if ((machine.faults() >> c) & 1u) Serial.printf(" E%02u", c);
  Serial.println();
  Serial.printf("ble %s pin %06lu setup %s\n", bleSetupReady() ? bleSetupName() : "unavailable",
                (unsigned long)bleSetupPin(), s_setup.isOpen() ? "open" : "closed");
}

// "net" bench commands: show the network, switch it, or forget the saved one.
static void handleNetCommand(const char *line) {
  if (!strcmp(line, "net")) {
    char j[200];
    netResultJson(j, sizeof j);
    Serial.printf("net: in use '%s' ip %s, last switch %s\n", netCurrentSsid(),
                  WiFi.localIP().toString().c_str(), j);
  } else if (!strcmp(line, "net forget")) {
    netForget();
    Serial.println("net: saved network cleared (compiled-in one is used from the next boot)");
  } else if (!strncmp(line, "net set ", 8)) {
    // "net set <ssid> <password>": the password is after the last space (bench use only)
    const char *a = line + 8, *sp = strrchr(a, ' ');
    const char *err = sp ? netApply(a, (size_t)(sp - a), sp + 1, strlen(sp + 1), machine.state())
                         : netApply(a, strlen(a), "", 0, machine.state());
    Serial.printf("net set: %s\n", err ? err : "switching (see \"net\")");
  }
}

static void handleSerial() {
  static char line[128];
  static size_t n = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n' && c != '\r') {
      if (n < sizeof(line) - 1) line[n++] = c;
      continue;
    }
    line[n] = 0;
    n = 0;
    if (line[0] == '$') {
      alarmLinkOnLine(line, millis());
    } else if (!strncmp(line, "net", 3) && (line[3] == 0 || line[3] == ' ')) {
      handleNetCommand(line);
    } else if (!strncmp(line, "tg", 2) && (line[2] == 0 || line[2] == ' ')) {
      telegramCommand(line);
    } else if (!strncmp(line, "led ", 4)) {
      Serial.println(outputsLedTest(line + 4) ? "led: ok" : "led: off|green|red|yellow|auto");
    } else if (!strcmp(line, "setup")) {
      s_setup.open(millis());
      Serial.println("setup: open for 5 min (bench command)");
    } else if (!strcmp(line, "pin new")) {
      bleSetupNewPin();
      Serial.printf("pin: new PIN %06lu (update the label; paired tablets must pair again)\n",
                    (unsigned long)bleSetupPin());
    } else if (!strcmp(line, "status")) {
      printStatus();
    } else if (!strncmp(line, "cal ", 4)) {
      float f = atof(line + 4);
      if (f != 0) {
        inputsSetCalFactor(f);
        logf("SETTINGS cal factor %.4f (serial)", f);
      }
    } else if (!strcmp(line, "bench on") || !strcmp(line, "bench off")) {
      HwSettings h = settingsHw();
      h.alarm_required = !strcmp(line, "bench off");
      settingsSaveHw(h);
      alarmLinkSetRequired(h.alarm_required);
      logf("SETTINGS bench mode %s (serial)", h.alarm_required ? "off" : "on");
    } else if (!strncmp(line, "say ", 4)) {
      Serial.println(speakerPlayVoice(line + 4) ? "playing" : "unknown voice (welcome, baby_detected)");
    } else if (!strcmp(line, "tare")) {
      if (machine.state() != State::Idle) {
        Serial.println("tare: only in IDLE");
      } else if ((machine.faults() >> 12) & 1u) {
        Serial.println("tare: refused, E12 (something is on the platform)");
      } else {
        logf(inputsTare(5000) ? "TARE ok (serial)" : "TARE failed (serial, scale not steady)");
      }
    }
  }
}

static void controllerTask(void *) {
  while (!s_ready) vTaskDelay(pdMS_TO_TICKS(10));
  esp_task_wdt_add(nullptr);
  cradle::Inputs in;
  bool was_recording = machine.outputs().recording;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TICK_MS));
    esp_task_wdt_reset();

    if (s_settings_dirty) {
      portENTER_CRITICAL(&s_mux);
      cradle::Settings s = s_new_settings;
      s_settings_dirty = false;
      portEXIT_CRITICAL(&s_mux);
      machine.setSettings(s);
    }

    inputsRead(&in);
    in.alarm_link_ok = alarmLinkOk(in.now_ms);
    const State before = machine.state();
    machine.step(in);
    const cradle::Outputs &o = machine.outputs();
    alarmLinkUpdate(o.alarm, o.alarm_fault, cradle::stateName(machine.state()), in.now_ms);

    Event e;
    while (machine.popEvent(&e)) handleEvent(e, in);
    if (machine.state() != before) settingsSaveState((uint8_t)machine.state(), machine.cycle(), s_dir);
    if (o.tare_request) logf(inputsTare(5000) ? "TARE ok" : "TARE failed");
    if (o.voice != cradle::Voice::None) {
      speakerSay(o.voice);
      logf("VOICE %s", speakerVoiceName((int)o.voice - 1));
    }
    if (o.recording && !was_recording) recorderStart(s_dir);
    if (!o.recording && was_recording) recorderStop();
    was_recording = o.recording;
    outputsApply(o, machine.state(), machine.faults(), in.now_ms);
    updateSetup(in, before);
    handleSerial();

    s_last_in = in;
    portENTER_CRITICAL(&s_mux);
    s_snap.state = machine.state();
    s_snap.cycle = machine.cycle();
    s_snap.weight_g = in.weight_g;
    s_snap.scale_ok = in.scale_ok;
    s_snap.faults = machine.faults();
    s_snap.alarm_link_ok = in.alarm_link_ok;
    s_snap.setup_mode = s_setup.isOpen();
    memcpy(s_snap.cycle_dir, s_dir, sizeof s_dir);
    portEXIT_CRITICAL(&s_mux);
  }
}

void controllerBegin() {
  esp_task_wdt_config_t wdt = {};
  wdt.timeout_ms = WDT_TIMEOUT_MS;
  wdt.idle_core_mask = 0;
  wdt.trigger_panic = true;  // restart; the saved state brings the cycle back
  if (esp_task_wdt_reconfigure(&wdt) != ESP_OK) esp_task_wdt_init(&wdt);

  machine.setSettings(settingsLogic());
  alarmLinkBegin();
  xTaskCreatePinnedToCore(controllerTask, "ctrl", 6144, nullptr, 4, &s_task, 0);
  // The task waits for s_ready, so it never steps before restore() below.
  inputsBegin(s_task);

  cradle::Inputs in;
  inputsRead(&in);
  Serial.printf("switches: call=%d front=%s back=%s reset=%d scale=%s weight=%.0fg\n", in.call_pressed,
                in.front_closed ? "closed" : "open", in.back_closed ? "closed" : "open", in.reset_pressed,
                in.scale_ok ? "ok" : "no data", in.weight_g);

  uint8_t st = 0;
  uint32_t cycle = 0;
  if (settingsLoadState(&st, &cycle, s_dir, sizeof s_dir) && st <= (uint8_t)State::WaitBackClose) {
    if ((State)st != State::Idle) logResumeCycle(s_dir);  // this boot's events go to the cycle's log
    else s_dir[0] = 0;
    machine.restore((State)st, cycle, in);
  }
  static const char *const kReset[] = {"unknown", "power-on", "external pin", "software", "panic",
                                       "interrupt watchdog", "task watchdog", "other watchdog",
                                       "deep sleep", "brownout", "SDIO", "USB", "JTAG", "eFuse",
                                       "power glitch", "CPU lockup"};
  const unsigned rr = (unsigned)esp_reset_reason();
  logf("BOOT state %s cycle %lu (reset: %s)", cradle::stateName(machine.state()), (unsigned long)machine.cycle(),
       rr < sizeof kReset / sizeof kReset[0] ? kReset[rr] : "?");
  machine.step(in);
  Event e;
  while (machine.popEvent(&e)) handleEvent(e, in);
  settingsSaveState((uint8_t)machine.state(), machine.cycle(), s_dir);
  if (machine.outputs().recording) recorderStart(s_dir);
  s_last_in = in;
  s_ready = true;
}
