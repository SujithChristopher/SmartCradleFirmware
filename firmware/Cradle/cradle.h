// Shared declarations between the Cradle sketch's modules.
#pragma once
#include <Arduino.h>
#include "cradle_logic.h"

// --- SD card (sd_card.cpp) ---
void sdBegin();
bool sdMounted();
bool sdEnsureMounted();     // retries the mount (card inserted after boot)

// --- DS18B20 temperature probe on GPIO5 (temp_probe.cpp) ---
void tempBegin();
bool tempValid();           // a reading with good CRC within the last 10 s
float tempCelsius();
uint32_t tempAgeMs();

// --- Speaker on GPIO4 (speaker.cpp) ---
void speakerBegin();
int  speakerMelodyCount();
const char *speakerMelodyName(int i);
bool speakerPlayMelody(const char *name, bool repeat);
bool speakerPlayTone(uint32_t freq_hz, uint32_t ms);
void speakerStop();
void speakerSetVolume(int percent);   // 0..100 (PWM duty; the module's pot sets the maximum)
int  speakerVolume();
const char *speakerNowPlaying();      // "" when silent
// Built-in voice prompts (voice_clips.cpp): by name ("welcome", "baby_detected") or by Voice.
bool speakerPlayVoice(const char *name);
void speakerSay(cradle::Voice v);
int  speakerVoiceCount();
const char *speakerVoiceName(int i);

// --- Wi-Fi network, saved in NVS and switched safely (net_config.cpp) ---
void netBegin();            // blocking at boot: saved network, then the compiled-in one (20 s each)
// Starts a switch (setup_logic.h NetSwitch rules); nullptr = accepted, else the refusal text.
const char *netApply(const char *ssid, size_t ssid_len, const char *pwd, size_t pwd_len, cradle::State st);
size_t netResultJson(char *buf, size_t cap);                    // BLE "result" JSON
size_t netScanJson(char *buf, size_t cap, uint32_t max_age_ms); // BLE "networks" JSON (rescans if older)
void netResultListener(void (*fn)());                           // called when the result changes
const char *netCurrentSsid();
void netForget();                                               // clears the saved network (USB)
bool netTakeSwitchOk();                                         // true once after a saved switch

// --- BLE Wi-Fi setup service, advertised only in setup mode (ble_setup.cpp) ---
void bleSetupBegin();       // after netBegin(); stack up, not advertising
void bleSetupSetOpen(bool open);  // non-blocking request (closing also disconnects clients)
bool bleSetupIsOpen();
bool bleSetupReady();
uint32_t bleSetupPin();     // 6-digit pairing PIN (NVS)
const char *bleSetupName(); // "SmartCradle-XXXX"
void bleSetupNewPin();

// --- Staff phone messages via a Telegram bot (telegram.cpp; texts in notify_logic.cpp) ---
void telegramBegin();                   // before controllerBegin(): events at boot are queued
void telegramNotify(const char *text);  // never blocks; sent when the network is up
void telegramCommand(const char *line); // USB "tg ..." commands

// --- HTTP API on port 80 (http_api.cpp) ---
void httpBegin();

// --- Camera health (Cradle.ino) ---
bool cameraOk();            // initialised and delivered a frame in the last 2 s

// ============ Drop-off state machine (design: docs/superpowers/specs/...-cradle-state-machine-design.md) ============
#include "cradle_logic.h"

// Pins. All switches go to GND with the internal pull-up.
#define PIN_CALL           49   // call button outside ("parent switch"), LOW = pressed
#define PIN_FRONT          33   // front ("parent") door limit switch
#define PIN_BACK           51   // back ("authority") door limit switch
#define PIN_RESET          48   // reset button inside, LOW = pressed
#define PIN_LATCH          35   // door latch solenoid relay (GPIO35 is the BOOT_MODE strapping pin: the relay
                                // input must not pull it LOW at power-up, or the board boots to download mode)
#define LATCH_ACTIVE_LEVEL HIGH
#define PIN_LED_GREEN      31   // state LED green (two-colour LED, common to GND; yellow = both)
#define PIN_LED_RED        34   // state LED red
#define DOOR_CLOSED_LEVEL  LOW  // assumed: switch pressed when the door is closed
#define HX_DT              50
#define HX_SCK             52

// --- Settings and saved state in NVS (settings.cpp) ---
struct HwSettings {
  float cal_factor = 1.0f;    // HX711 counts per gram; 1.0 = not calibrated
  int32_t tare_offset = 0;
  bool tare_set = false;      // a tare has been done at least once
  bool alarm_required = true; // false = bench mode, no alarm unit expected (no E09)
};
void settingsBegin();
cradle::Settings settingsLogic();
void settingsSaveLogic(const cradle::Settings &s);
HwSettings settingsHw();
void settingsSaveHw(const HwSettings &h);
bool settingsLoadState(uint8_t *state, uint32_t *cycle, char *dir, size_t cap);
void settingsSaveState(uint8_t state, uint32_t cycle, const char *dir);

// --- Switches, load cell, temperature -> Inputs (inputs.cpp) ---
void inputsBegin(TaskHandle_t notify);
void inputsRead(cradle::Inputs *in);   // called by the controller every tick
bool inputsTare(uint32_t timeout_ms);  // blocks; saves the new offset on success
void inputsSetCalFactor(float cal);
float inputsWeightG();

// --- Latch relay, LED, buzzer (outputs.cpp) ---
void outputsBegin();
void outputsApply(const cradle::Outputs &o, cradle::State s, cradle::FaultSet f, uint32_t now_ms);
bool outputsLedTest(const char *color);  // "off|green|red|yellow" forces a colour, "auto" = state

// --- HC-12 alarm link (alarm_link.cpp) ---
void alarmLinkBegin();
void alarmLinkUpdate(cradle::AlarmKind kind, uint8_t fault, const char *state_name, uint32_t now_ms);
void alarmLinkOnLine(const char *line, uint32_t now_ms);  // also used for "$AU..." typed on USB
bool alarmLinkOk(uint32_t now_ms);                         // always true in bench mode
void alarmLinkSetRequired(bool required);

// --- Event log and cycle folders on the SD card (cycle_log.cpp) ---
void logBegin();
void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool logStartCycle(uint32_t cycle, char *dir_out, size_t cap);  // dir_out e.g. "/cycles/0007_20261209-113005"
void logResumeCycle(const char *dir);
void logEndCycle();
bool logSdOk();
bool logClockSet();

// --- Recording hooks (recorder.cpp; plan 2 replaces the stub with H.264 recording) ---
void recorderStart(const char *dir);
void recorderStop();
bool recorderOk();

// --- Controller task (controller.cpp) ---
struct ControllerSnapshot {
  cradle::State state;
  uint32_t cycle;
  float weight_g;
  bool scale_ok;
  cradle::FaultSet faults;
  bool alarm_link_ok;
  bool setup_mode;
  char cycle_dir[48];
};
void controllerBegin();
void controllerSnapshot(ControllerSnapshot *out);
void controllerSetSettings(const cradle::Settings &s);
