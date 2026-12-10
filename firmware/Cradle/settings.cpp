// Settings and the saved controller state, in NVS (Preferences namespace "cradle").
#include "cradle.h"
#include <Preferences.h>

static Preferences prefs;

void settingsBegin() { prefs.begin("cradle", false); }

cradle::Settings settingsLogic() {
  cradle::Settings d, s;
  s.baby_g = prefs.getInt("baby_g", d.baby_g);
  s.object_g = prefs.getInt("object_g", d.object_g);
  s.unlock_window_ms = prefs.getUInt("unlock_ms", d.unlock_window_ms);
  s.settle_ms = prefs.getUInt("settle_ms", d.settle_ms);
  s.hold_open_limit_ms = prefs.getUInt("hold_ms", d.hold_open_limit_ms);
  s.weight_persist_ms = prefs.getUInt("persist_ms", d.weight_persist_ms);
  s.over_temp_c = prefs.getFloat("over_temp", d.over_temp_c);
  return s;
}

void settingsSaveLogic(const cradle::Settings &s) {
  prefs.putInt("baby_g", s.baby_g);
  prefs.putInt("object_g", s.object_g);
  prefs.putUInt("unlock_ms", s.unlock_window_ms);
  prefs.putUInt("settle_ms", s.settle_ms);
  prefs.putUInt("hold_ms", s.hold_open_limit_ms);
  prefs.putUInt("persist_ms", s.weight_persist_ms);
  prefs.putFloat("over_temp", s.over_temp_c);
}

HwSettings settingsHw() {
  HwSettings d, h;
  h.cal_factor = prefs.getFloat("cal", d.cal_factor);
  h.tare_set = prefs.isKey("tare");
  h.tare_offset = prefs.getInt("tare", d.tare_offset);
  h.alarm_required = prefs.getBool("alarm_req", d.alarm_required);
  return h;
}

void settingsSaveHw(const HwSettings &h) {
  prefs.putFloat("cal", h.cal_factor);
  if (h.tare_set) prefs.putInt("tare", h.tare_offset);
  prefs.putBool("alarm_req", h.alarm_required);
}

bool settingsLoadState(uint8_t *state, uint32_t *cycle, char *dir, size_t cap) {
  if (!prefs.isKey("state")) return false;
  *state = prefs.getUChar("state", 0);
  *cycle = prefs.getUInt("cycle", 0);
  prefs.getString("dir", dir, cap);
  return true;
}

void settingsSaveState(uint8_t state, uint32_t cycle, const char *dir) {
  prefs.putUChar("state", state);
  prefs.putUInt("cycle", cycle);
  prefs.putString("dir", dir ? dir : "");
}
