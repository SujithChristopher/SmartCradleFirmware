// Event log: every line goes to USB serial at once and, through a queue, to the SD card:
//   /sdcard/cycles/system.log                     outside a cycle
//   /sdcard/cycles/NNNN_YYYYMMDD-HHMMSS/events.log during a cycle (NNNN only if the clock isn't set)
// A writer task on core 0 appends and closes the file for every line, so a power cut loses at
// most the line being written and an SD stall never blocks the controller.
#include "cradle.h"
#include <stdarg.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>

static const char *ROOT = "/sdcard/cycles";
static const int QUEUE_LEN = 64;

struct LogItem {
  char dir[48];    // "" = system.log, else "/cycles/..." relative to /sdcard
  char text[192];
};

static QueueHandle_t s_q;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_dir[48];               // current target, guarded by s_mux
static volatile uint32_t s_dropped;  // lines that didn't fit in the queue
static volatile bool s_write_failed;

bool logClockSet() {
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  return t.tm_year + 1900 >= 2026;
}

static void stamp(char *buf, size_t cap) {
  if (logClockSet()) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    struct tm t;
    localtime_r(&tv.tv_sec, &t);
    size_t n = strftime(buf, cap, "%Y-%m-%d %H:%M:%S", &t);
    snprintf(buf + n, cap - n, ".%03ld", (long)(tv.tv_usec / 1000));
  } else {
    snprintf(buf, cap, "+%.3fs", millis() / 1000.0f);
  }
}

static void writerTask(void *) {
  LogItem it;
  char path[96];
  for (;;) {
    if (xQueueReceive(s_q, &it, portMAX_DELAY) != pdTRUE) continue;
    if (!sdMounted()) {
      s_write_failed = true;
      continue;
    }
    if (it.dir[0]) snprintf(path, sizeof path, "/sdcard%s/events.log", it.dir);
    else snprintf(path, sizeof path, "%s/system.log", ROOT);
    FILE *f = fopen(path, "a");
    if (!f) {
      mkdir(ROOT, 0775);
      f = fopen(path, "a");
    }
    bool ok = f && fputs(it.text, f) >= 0 && fputc('\n', f) != EOF;
    if (f && fclose(f) != 0) ok = false;
    s_write_failed = !ok;
  }
}

void logBegin() {
  setenv("TZ", "IST-5:30", 1);  // same zone as configTzTime() in setup; the RTC keeps UTC across resets
  tzset();
  s_q = xQueueCreate(QUEUE_LEN, sizeof(LogItem));
  if (sdMounted()) mkdir(ROOT, 0775);
  xTaskCreatePinnedToCore(writerTask, "log", 4096, nullptr, 1, nullptr, 0);
}

void logf(const char *fmt, ...) {
  LogItem it;
  char ts[32];
  stamp(ts, sizeof ts);
  int n = snprintf(it.text, sizeof it.text, "%s ", ts);
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(it.text + n, sizeof it.text - n, fmt, ap);
  va_end(ap);
  Serial.println(it.text);
  portENTER_CRITICAL(&s_mux);
  memcpy(it.dir, s_dir, sizeof it.dir);
  portEXIT_CRITICAL(&s_mux);
  if (!s_q || xQueueSend(s_q, &it, 0) != pdTRUE) s_dropped++;
  if (s_dropped && uxQueueSpacesAvailable(s_q) > QUEUE_LEN / 2) {
    uint32_t d = s_dropped;
    s_dropped = 0;
    snprintf(it.text, sizeof it.text, "%s LOG %lu lines dropped (queue full)", ts, (unsigned long)d);
    xQueueSend(s_q, &it, 0);
  }
}

static void setDir(const char *dir) {
  portENTER_CRITICAL(&s_mux);
  strncpy(s_dir, dir, sizeof s_dir - 1);
  s_dir[sizeof s_dir - 1] = 0;
  portEXIT_CRITICAL(&s_mux);
}

bool logStartCycle(uint32_t cycle, char *dir_out, size_t cap) {
  char name[48];
  if (logClockSet()) {
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    char when[20];
    strftime(when, sizeof when, "%Y%m%d-%H%M%S", &t);
    snprintf(name, sizeof name, "/cycles/%04lu_%s", (unsigned long)cycle, when);
  } else {
    snprintf(name, sizeof name, "/cycles/%04lu", (unsigned long)cycle);
  }
  snprintf(dir_out, cap, "%s", name);
  char full[64];
  snprintf(full, sizeof full, "/sdcard%s", name);
  mkdir(ROOT, 0775);
  bool ok = sdMounted() && (mkdir(full, 0775) == 0 || errno == EEXIST);
  setDir(name);
  return ok;
}

void logResumeCycle(const char *dir) {
  if (dir && dir[0]) {
    char full[64];
    snprintf(full, sizeof full, "/sdcard%s", dir);
    mkdir(ROOT, 0775);
    mkdir(full, 0775);
    setDir(dir);
  }
}

void logEndCycle() { setDir(""); }

bool logSdOk() { return sdMounted() && !s_write_failed; }
