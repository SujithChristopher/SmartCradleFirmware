// HC-12 alarm link on Serial0 (TX GPIO37 -> HC-12 RXD, RX GPIO38 <- HC-12 TXD), 9600 8N1.
// Protocol and resend logic: alarm_proto.h. Every frame sent is echoed to USB as "HC12> ...",
// and "$AU..." lines typed on the USB serial monitor are accepted as if they came over the radio
// (bench testing without an alarm unit).
#include "cradle.h"
#include "alarm_proto.h"

static void writeRadio(const char *frame, size_t len) {
  Serial0.write((const uint8_t *)frame, len);
  Serial.print("HC12> ");
  Serial.write((const uint8_t *)frame, len);
}

static cradle::AlarmLink s_link(writeRadio);
static bool s_required = true;
static char s_line[64];
static size_t s_len = 0;

void alarmLinkBegin() {
  s_required = settingsHw().alarm_required;
  Serial0.begin(9600, SERIAL_8N1, 38, 37);
  if (!s_required) Serial.println("alarm link: bench mode (alarm_required = false), E09 disabled");
}

void alarmLinkSetRequired(bool required) { s_required = required; }

void alarmLinkOnLine(const char *line, uint32_t now_ms) {
  uint16_t seq;
  const bool was_pending = s_link.pending();
  s_link.onLine(line, now_ms);
  // Log the ACK of an ON/OFF command; PING ACKs every 5 s would flood the log.
  if (was_pending && !s_link.pending() && cradle::parseAck(line, &seq)) logf("ALARM ACK seq=%u", seq);
}

static const char *kindName(cradle::AlarmKind k) {
  switch (k) {
    case cradle::AlarmKind::None: return "OFF";
    case cradle::AlarmKind::Baby: return "ON BABY";
    case cradle::AlarmKind::Object: return "ON OBJECT";
    case cradle::AlarmKind::Unverified: return "ON UNVERIFIED";
    case cradle::AlarmKind::Fault: return "ON FAULT";
  }
  return "?";
}

void alarmLinkUpdate(cradle::AlarmKind kind, uint8_t fault, const char *state_name, uint32_t now_ms) {
  while (Serial0.available()) {
    char c = Serial0.read();
    if (c == '\n') {
      s_line[s_len] = 0;
      alarmLinkOnLine(s_line, now_ms);
      s_len = 0;
    } else if (s_len < sizeof(s_line) - 1) {
      s_line[s_len++] = c;
    } else {
      s_len = 0;  // overlong line: junk
    }
  }
  static bool first = true;
  static cradle::AlarmKind last_kind;
  static uint8_t last_fault;
  if (first || kind != last_kind || fault != last_fault) {
    if (kind == cradle::AlarmKind::Fault) logf("ALARM %s:E%02u", kindName(kind), fault);
    else logf("ALARM %s", kindName(kind));
    first = false;
    last_kind = kind;
    last_fault = fault;
  }
  s_link.setDesired(kind, fault, now_ms);
  s_link.tick(state_name, now_ms);
}

bool alarmLinkOk(uint32_t now_ms) { return !s_required || s_link.linkOk(now_ms); }
