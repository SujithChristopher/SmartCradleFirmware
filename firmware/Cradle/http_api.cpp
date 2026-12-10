// HTTP API on port 80, served by its own task on core 0. All responses carry CORS headers.
//
//   GET    /api/status                      board, temperature, SD, speaker and drop-off controller
//                                           state ("cradle": state, cycle, weight, faults)
//   GET    /api/settings                    controller settings
//   POST   /api/settings?baby_g=600&...     change settings (validated, saved to NVS, applied live)
//                                           keys: baby_g object_g unlock_window_ms settle_ms
//                                           hold_open_limit_ms weight_persist_ms over_temp_c
//                                           (bounded, see validateSettings). cal_factor and
//                                           alarm_required are read-only here: USB `cal`/`bench`.
//   There is deliberately no endpoint that unlocks the door or resets a cycle.
//   GET    /api/files?path=/dir             directory listing
//   GET    /api/file?path=/x.jpg            file download (Content-Length set)
//   DELETE /api/file?path=/x.jpg            delete a file
//   POST   /api/audio/play?melody=twinkle[&repeat=1]
//   POST   /api/audio/tone?freq=1000&ms=500
//   POST   /api/audio/voice?name=welcome|baby_detected   (built-in voice prompts)
//   POST   /api/led?color=off|green|red|yellow|auto        (state LED test; auto = show state)
//   POST   /api/audio/stop
//   POST   /api/audio/volume?value=0..100
#include "cradle.h"
#include <WiFi.h>
#include <WebServer.h>
#include <SD_MMC.h>

static WebServer server(80);

static void cors() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "*");
}

static void sendJson(int code, const String &body) {
  cors();
  server.send(code, "application/json", body);
}

static void sendError(int code, const char *msg) {
  sendJson(code, String("{\"error\":\"") + msg + "\"}");
}

static String jsonEscape(const String &s) {
  String o;
  o.reserve(s.length() + 2);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
    else o += c;
  }
  return o;
}

// Validated absolute SD path from ?path=, or "" if invalid.
static String argPath() {
  String p = server.arg("path");
  if (p.isEmpty()) p = "/";
  if (p[0] != '/' || p.indexOf("..") >= 0) return "";
  if (p.length() > 1 && p.endsWith("/")) p.remove(p.length() - 1);
  return p;
}

static const char *mimeFor(const String &path) {
  String p = path;
  p.toLowerCase();
  if (p.endsWith(".jpg") || p.endsWith(".jpeg")) return "image/jpeg";
  if (p.endsWith(".png")) return "image/png";
  if (p.endsWith(".mp4")) return "video/mp4";
  if (p.endsWith(".h264")) return "video/h264";
  if (p.endsWith(".wav")) return "audio/wav";
  if (p.endsWith(".txt") || p.endsWith(".log")) return "text/plain";
  if (p.endsWith(".csv")) return "text/csv";
  if (p.endsWith(".json")) return "application/json";
  return "application/octet-stream";
}

static void handleStatus() {
  String j = "{";
  j += "\"uptime_s\":" + String(millis() / 1000);
  j += ",\"ip\":\"" + WiFi.localIP().toString() + "\"";
  j += ",\"rssi\":" + String(WiFi.RSSI());
  j += ",\"free_heap\":" + String(ESP.getFreeHeap());
  if (tempValid()) j += ",\"temp_c\":" + String(tempCelsius(), 2) + ",\"temp_age_ms\":" + String(tempAgeMs());
  else j += ",\"temp_c\":null";
  bool sd = sdEnsureMounted();
  j += ",\"sd\":{\"mounted\":" + String(sd ? "true" : "false");
  if (sd) {
    j += ",\"total_mb\":" + String(SD_MMC.totalBytes() / 1048576.0, 1);
    j += ",\"used_mb\":" + String(SD_MMC.usedBytes() / 1048576.0, 1);
  }
  j += "},\"audio\":{\"playing\":\"" + String(speakerNowPlaying()) + "\",\"volume\":" + String(speakerVolume());
  j += ",\"melodies\":[";
  for (int i = 0; i < speakerMelodyCount(); i++) {
    if (i) j += ",";
    j += "\"" + String(speakerMelodyName(i)) + "\"";
  }
  j += "]}";
  ControllerSnapshot c;
  controllerSnapshot(&c);
  j += ",\"cradle\":{\"state\":\"" + String(cradle::stateName(c.state)) + "\"";
  j += ",\"cycle\":" + String(c.cycle);
  j += ",\"cycle_dir\":\"" + String(c.cycle_dir) + "\"";
  j += ",\"weight_g\":" + String(c.weight_g, 1);
  j += ",\"scale_ok\":" + String(c.scale_ok ? "true" : "false");
  j += ",\"alarm_link\":" + String(c.alarm_link_ok ? "true" : "false");
  j += ",\"bench_mode\":" + String(settingsHw().alarm_required ? "false" : "true");
  j += ",\"setup_mode\":" + String(c.setup_mode ? "true" : "false");
  j += ",\"faults\":[";
  bool first = true;
  for (uint8_t code = 1; code < 32; code++) {
    if (!((c.faults >> code) & 1u)) continue;
    if (!first) j += ",";
    first = false;
    j += "{\"code\":" + String(code) + ",\"name\":\"" + String(cradle::faultName(code)) + "\",\"critical\":" +
         (cradle::severity(code, c.state) == cradle::Severity::Critical ? "true" : "false") + "}";
  }
  j += "]}}";
  sendJson(200, j);
}

static String settingsJson() {
  cradle::Settings s = settingsLogic();
  HwSettings h = settingsHw();
  String j = "{\"baby_g\":" + String(s.baby_g);
  j += ",\"object_g\":" + String(s.object_g);
  j += ",\"unlock_window_ms\":" + String(s.unlock_window_ms);
  j += ",\"settle_ms\":" + String(s.settle_ms);
  j += ",\"hold_open_limit_ms\":" + String(s.hold_open_limit_ms);
  j += ",\"weight_persist_ms\":" + String(s.weight_persist_ms);
  j += ",\"over_temp_c\":" + String(s.over_temp_c, 1);
  j += ",\"cal_factor\":" + String(h.cal_factor, 4);
  j += ",\"alarm_required\":" + String(h.alarm_required ? "true" : "false") + "}";
  return j;
}

static void handleSettingsGet() { sendJson(200, settingsJson()); }

static void handleSettingsPost() {
  cradle::Settings s = settingsLogic();
  if (server.hasArg("cal_factor") || server.hasArg("alarm_required"))
    return sendError(400, "cal_factor and alarm_required are set over USB (cal, bench)");
  struct Num { const char *key; uint32_t *u; int32_t *i; };
  const Num nums[] = {
      {"baby_g", nullptr, &s.baby_g},
      {"object_g", nullptr, &s.object_g},
      {"unlock_window_ms", &s.unlock_window_ms, nullptr},
      {"settle_ms", &s.settle_ms, nullptr},
      {"hold_open_limit_ms", &s.hold_open_limit_ms, nullptr},
      {"weight_persist_ms", &s.weight_persist_ms, nullptr},
  };
  for (const Num &n : nums) {
    if (!server.hasArg(n.key)) continue;
    uint32_t v;
    if (!cradle::parseSettingNumber(server.arg(n.key).c_str(), &v) || v > 0x7FFFFFFFu)
      return sendError(400, (String(n.key) + " must be a whole number >= 0").c_str());
    if (n.u) *n.u = v;
    else *n.i = (int32_t)v;
  }
  // toFloat("abc") is 0, which the 20..60 bound below rejects.
  if (server.hasArg("over_temp_c")) s.over_temp_c = server.arg("over_temp_c").toFloat();
  if (const char *err = cradle::validateSettings(s)) return sendError(400, err);

  settingsSaveLogic(s);
  controllerSetSettings(s);
  logf("SETTINGS changed via API");
  sendJson(200, settingsJson());
}

static void handleFiles() {
  String path = argPath();
  if (path.isEmpty()) return sendError(400, "bad path");
  if (!sdEnsureMounted()) return sendError(503, "no SD card");
  File dir = SD_MMC.open(path);
  if (!dir || !dir.isDirectory()) return sendError(404, "not a directory");
  String j = "{\"path\":\"" + jsonEscape(path) + "\",\"entries\":[";
  bool first = true;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    String name = f.name();
    int slash = name.lastIndexOf('/');
    if (slash >= 0) name = name.substring(slash + 1);
    if (!first) j += ",";
    first = false;
    j += "{\"name\":\"" + jsonEscape(name) + "\",\"dir\":" + (f.isDirectory() ? "true" : "false");
    j += ",\"size\":" + String((unsigned long)f.size()) + "}";
    f.close();
  }
  dir.close();
  j += "]}";
  sendJson(200, j);
}

static void handleFileGet() {
  String path = argPath();
  if (path.isEmpty() || path == "/") return sendError(400, "bad path");
  if (!sdEnsureMounted()) return sendError(503, "no SD card");
  File f = SD_MMC.open(path, FILE_READ);
  if (!f || f.isDirectory()) return sendError(404, "not found");
  cors();
  uint32_t t0 = millis();
  size_t sent = server.streamFile(f, mimeFor(path));
  Serial.printf("HTTP sent %s: %u of %u bytes in %lu ms\n", path.c_str(), (unsigned)sent,
                (unsigned)f.size(), millis() - t0);
  f.close();
}

static void handleFileDelete() {
  String path = argPath();
  if (path.isEmpty() || path == "/") return sendError(400, "bad path");
  if (!sdEnsureMounted()) return sendError(503, "no SD card");
  if (!SD_MMC.remove(path)) return sendError(404, "delete failed");
  sendJson(200, "{\"ok\":true}");
}

static void handlePlay() {
  bool repeat = server.arg("repeat") == "1" || server.arg("repeat") == "true";
  if (!speakerPlayMelody(server.arg("melody").c_str(), repeat)) return sendError(400, "unknown melody");
  sendJson(200, "{\"ok\":true}");
}

static void handleTone() {
  if (!speakerPlayTone(server.arg("freq").toInt(), server.arg("ms").toInt()))
    return sendError(400, "freq 50..10000 Hz, ms 1..10000");
  sendJson(200, "{\"ok\":true}");
}

static void handleVoice() {
  if (!speakerPlayVoice(server.arg("name").c_str())) return sendError(400, "unknown voice");
  sendJson(200, "{\"ok\":true}");
}

static void handleLed() {
  if (!outputsLedTest(server.arg("color").c_str())) return sendError(400, "color: off|green|red|yellow|auto");
  sendJson(200, "{\"ok\":true}");
}

static void handleStop() {
  speakerStop();
  sendJson(200, "{\"ok\":true}");
}

static void handleVolume() {
  if (!server.hasArg("value")) return sendError(400, "value required");
  speakerSetVolume(server.arg("value").toInt());
  sendJson(200, "{\"volume\":" + String(speakerVolume()) + "}");
}

static void handleNotFound() {
  if (server.method() == HTTP_OPTIONS) {  // CORS preflight
    cors();
    server.send(204);
    return;
  }
  sendError(404, "no such endpoint");
}

static void httpTask(void *) {
  while (true) {
    server.handleClient();
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

void httpBegin() {
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/settings", HTTP_GET, handleSettingsGet);
  server.on("/api/settings", HTTP_POST, handleSettingsPost);
  server.on("/api/files", HTTP_GET, handleFiles);
  server.on("/api/file", HTTP_GET, handleFileGet);
  server.on("/api/file", HTTP_DELETE, handleFileDelete);
  server.on("/api/audio/play", HTTP_POST, handlePlay);
  server.on("/api/audio/tone", HTTP_POST, handleTone);
  server.on("/api/audio/stop", HTTP_POST, handleStop);
  server.on("/api/audio/voice", HTTP_POST, handleVoice);
  server.on("/api/led", HTTP_POST, handleLed);
  server.on("/api/audio/volume", HTTP_POST, handleVolume);
  server.onNotFound(handleNotFound);
  server.begin();
  xTaskCreatePinnedToCore(httpTask, "http", 8192, nullptr, 2, nullptr, 0);
  Serial.printf("HTTP API on http://%s/api/status\n", WiFi.localIP().toString().c_str());
}
