// Staff phone messages through a Telegram bot. Which events send a message and the text:
// notify_logic.cpp. Here: the bot settings (NVS Preferences "telegram": token, chats), a queue,
// and a sender task on core 0 that posts to api.telegram.org over HTTPS (built-in CA bundle),
// retrying while the network is down, so the controller never waits for the internet.
//
// USB commands (the token is a secret, so there is no HTTP way to read or set it):
//   tg                  show the settings (token masked) and the last result
//   tg token <token>    the bot token from @BotFather
//   tg find             list the chats that wrote to the bot (send it a message first)
//   tg chat <id[,id]>   who gets the messages: chat ids from "tg find" (groups are negative)
//   tg test             send a test message
//   tg off              forget the token and chats
#include "cradle.h"
#include "notify_logic.h"
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <WiFi.h>

static const int kMaxChats = 4;
static const int kQueueLen = 8;
static const uint32_t kGiveUpMs = 30u * 60u * 1000u;  // keep retrying a message this long

struct Msg { char text[320]; };

static Preferences s_prefs;
static QueueHandle_t s_queue;
static SemaphoreHandle_t s_lock;  // guards s_token, s_chats, s_last
static char s_token[64] = "";
static char s_chats[kMaxChats][24];
static int s_nchats = 0;
static char s_last[96] = "nothing sent yet";
static volatile bool s_find = false;

static void setLast(const char *fmt, ...) {
  char tmp[96];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(tmp, sizeof tmp, fmt, ap);
  va_end(ap);
  xSemaphoreTake(s_lock, portMAX_DELAY);
  snprintf(s_last, sizeof s_last, "%s (uptime %lus)", tmp, (unsigned long)(millis() / 1000));
  xSemaphoreGive(s_lock);
}

// "123,-100456" -> s_chats; returns the count kept.
static int parseChats(const char *list) {
  int n = 0;
  const char *p = list;
  while (*p && n < kMaxChats) {
    while (*p == ',' || *p == ' ') p++;
    size_t len = strcspn(p, ", ");
    if (len && len < sizeof s_chats[0]) {
      bool ok = true;
      for (size_t i = 0; i < len; i++) ok = ok && (isdigit((unsigned char)p[i]) || (i == 0 && p[i] == '-'));
      if (ok) {
        memcpy(s_chats[n], p, len);
        s_chats[n][len] = 0;
        n++;
      }
    }
    p += len;
  }
  s_nchats = n;
  return n;
}

// One HTTPS request to the bot API. Returns the HTTP status (negative: no connection).
static int botRequest(const char *token, const char *method, const char *json, String *reply) {
  NetworkClientSecure tls;
  tls.useBuiltinCACertBundle();
  HTTPClient http;
  http.setTimeout(15000);
  http.setConnectTimeout(10000);
  String url = String("https://api.telegram.org/bot") + token + "/" + method;
  if (!http.begin(tls, url)) return -1;
  int code;
  if (json) {
    http.addHeader("Content-Type", "application/json");
    code = http.POST((uint8_t *)json, strlen(json));
  } else {
    code = http.GET();
  }
  if (reply && code > 0) *reply = http.getString();
  http.end();
  return code;
}

// Prints the chats in a getUpdates reply: "chat":{"id":N,..."title"/"first_name":"..."}.
static void printChats(const String &r) {
  int found = 0, at = 0;
  while ((at = r.indexOf("\"chat\":{\"id\":", at)) >= 0) {
    at += 13;
    long long id = atoll(r.c_str() + at);
    int end = r.indexOf('}', at);
    String obj = r.substring(at, end < 0 ? r.length() : end);
    String name = "?";
    for (const char *k : {"\"title\":\"", "\"first_name\":\""}) {
      int s = obj.indexOf(k);
      if (s >= 0) {
        s += strlen(k);
        name = obj.substring(s, obj.indexOf('"', s));
        break;
      }
    }
    Serial.printf("tg find: chat %lld  %s\n", id, name.c_str());
    found++;
  }
  if (!found) Serial.println("tg find: no messages yet. Send the bot a message (or add it to the group and write there), then try again.");
}

static void findChats() {
  char token[64];
  xSemaphoreTake(s_lock, portMAX_DELAY);
  strcpy(token, s_token);
  xSemaphoreGive(s_lock);
  if (!token[0]) return (void)Serial.println("tg find: set the token first (tg token <token>)");
  String r;
  int code = botRequest(token, "getUpdates", nullptr, &r);
  if (code != 200) return (void)Serial.printf("tg find: failed, HTTP %d %s\n", code, r.substring(0, 120).c_str());
  printChats(r);
}

// Sends one message to every chat, retrying while it can succeed. Returns when done or given up.
static void deliver(const Msg &m) {
  char token[64], chats[kMaxChats][24];
  int n;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  strcpy(token, s_token);
  n = s_nchats;
  memcpy(chats, s_chats, sizeof chats);
  xSemaphoreGive(s_lock);
  if (!token[0] || !n) return;

  const char *box = bleSetupReady() ? bleSetupName() : "SmartCradle";
  char text[360], esc[720], json[800];
  snprintf(text, sizeof text, "[%s] %s", box, m.text);
  cradle::jsonEscape(text, esc, sizeof esc);
  const uint32_t t0 = millis();
  for (int i = 0; i < n; i++) {
    snprintf(json, sizeof json, "{\"chat_id\":\"%s\",\"text\":\"%s\"}", chats[i], esc);
    uint32_t wait = 5000;
    for (;;) {
      if (WiFi.status() == WL_CONNECTED) {
        String r;
        int code = botRequest(token, "sendMessage", json, &r);
        if (code == 200) {
          setLast("ok to %s", chats[i]);
          break;
        }
        setLast("HTTP %d to %s", code, chats[i]);
        Serial.printf("tg: send to %s failed, HTTP %d %s\n", chats[i], code, r.substring(0, 100).c_str());
        // Bad token, unknown chat, blocked bot: retrying cannot help.
        if (code == 400 || code == 401 || code == 403 || code == 404) break;
      }
      if (millis() - t0 > kGiveUpMs) {
        logf("TELEGRAM gave up after 30 min: %s", m.text);
        return;
      }
      vTaskDelay(pdMS_TO_TICKS(wait));
      if (wait < 60000) wait *= 2;
    }
  }
}

static void senderTask(void *) {
  Msg m;
  for (;;) {
    if (s_find) {
      s_find = false;
      findChats();
    }
    if (xQueueReceive(s_queue, &m, pdMS_TO_TICKS(500)) == pdTRUE) deliver(m);
  }
}

void telegramBegin() {
  s_lock = xSemaphoreCreateMutex();
  s_queue = xQueueCreate(kQueueLen, sizeof(Msg));
  s_prefs.begin("telegram", false);
  s_prefs.getString("token", s_token, sizeof s_token);
  char list[128] = "";
  s_prefs.getString("chats", list, sizeof list);
  parseChats(list);
  // TLS needs a big stack; low priority, core 0 (never on the camera core).
  xTaskCreatePinnedToCore(senderTask, "telegram", 12288, nullptr, 1, nullptr, 0);
}

void telegramNotify(const char *text) {
  if (!s_queue || !s_token[0] || !s_nchats) return;
  Msg m;
  snprintf(m.text, sizeof m.text, "%s", text);
  if (xQueueSend(s_queue, &m, 0) != pdTRUE) {  // full: drop the oldest, keep the newest
    Msg old;
    xQueueReceive(s_queue, &old, 0);
    xQueueSend(s_queue, &m, 0);
  }
}

void telegramCommand(const char *line) {
  const char *arg = line[2] ? line + 3 : "";
  if (!strncmp(arg, "token ", 6)) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_token, sizeof s_token, "%s", arg + 6);
    xSemaphoreGive(s_lock);
    s_prefs.putString("token", s_token);
    Serial.println("tg: token saved. Next: send the bot a message, then \"tg find\".");
  } else if (!strncmp(arg, "chat ", 5)) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = parseChats(arg + 5);
    xSemaphoreGive(s_lock);
    String list;
    for (int i = 0; i < n; i++) list += (i ? "," : "") + String(s_chats[i]);
    s_prefs.putString("chats", list);
    Serial.printf("tg: %d chat(s) saved: %s\n", n, list.c_str());
  } else if (!strcmp(arg, "find")) {
    s_find = true;
    Serial.println("tg find: asking Telegram...");
  } else if (!strcmp(arg, "test")) {
    if (!s_token[0] || !s_nchats) return (void)Serial.println("tg test: set the token and a chat first");
    telegramNotify("Test message: staff alerts from the cradle are working.");
    Serial.println("tg test: queued (see \"tg\" for the result)");
  } else if (!strcmp(arg, "off")) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_token[0] = 0;
    s_nchats = 0;
    xSemaphoreGive(s_lock);
    s_prefs.remove("token");
    s_prefs.remove("chats");
    Serial.println("tg: off (token and chats forgotten)");
  } else {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    Serial.printf("tg: token %s, chats:", s_token[0] ? "set" : "NOT set");
    for (int i = 0; i < s_nchats; i++) Serial.printf(" %s", s_chats[i]);
    Serial.printf("%s\ntg: last: %s, queued %u\n", s_nchats ? "" : " none", s_last,
                  (unsigned)uxQueueMessagesWaiting(s_queue));
    xSemaphoreGive(s_lock);
  }
}
