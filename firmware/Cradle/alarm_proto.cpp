#include "alarm_proto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace cradle {

uint8_t crc8(const char *s, size_t n) {
  uint8_t c = 0;
  for (size_t i = 0; i < n; i++) {
    c ^= (uint8_t)s[i];
    for (int b = 0; b < 8; b++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1);
  }
  return c;
}

size_t formatFrame(char *buf, size_t cap, uint16_t seq, const char *cmd, const char *arg) {
  char body[48];
  int n = arg ? snprintf(body, sizeof body, "SC,%u,%s,%s", seq, cmd, arg)
              : snprintf(body, sizeof body, "SC,%u,%s", seq, cmd);
  if (n < 0 || (size_t)n >= sizeof body) return 0;
  int m = snprintf(buf, cap, "$%s*%02X\n", body, crc8(body, (size_t)n));
  if (m < 0 || (size_t)m >= cap) return 0;
  return (size_t)m;
}

bool parseAck(const char *line, uint16_t *seq) {
  if (!line || line[0] != '$') return false;
  const char *star = strchr(line, '*');
  if (!star) return false;
  const char *body = line + 1;
  size_t blen = (size_t)(star - body);
  if (blen < 8 || strncmp(body, "AU,", 3) != 0) return false;
  if (blen < 4 || strncmp(star - 4, ",ACK", 4) != 0) return false;
  // sequence: digits between "AU," and ",ACK"
  const char *p = body + 3;
  if (p >= star - 4) return false;
  unsigned long v = 0;
  for (; p < star - 4; p++) {
    if (*p < '0' || *p > '9') return false;
    v = v * 10 + (unsigned long)(*p - '0');
    if (v > 65535) return false;
  }
  // checksum: exactly two hex digits, then optional \r / \n
  char hex[3] = {star[1], (char)(star[1] ? star[2] : 0), 0};
  if (!hex[0] || !hex[1]) return false;
  for (const char *t = star + 3; *t; t++)
    if (*t != '\r' && *t != '\n') return false;
  char *end;
  unsigned long x = strtoul(hex, &end, 16);
  if (*end) return false;
  if ((uint8_t)x != crc8(body, blen)) return false;
  *seq = (uint16_t)v;
  return true;
}

void AlarmLink::sendPending() {
  write_(pending_frame_, pending_len_);
}

void AlarmLink::setDesired(AlarmKind kind, uint8_t fault, uint32_t now_ms) {
  if (kind != AlarmKind::Fault) fault = 0;
  if (have_desired_ && kind == kind_ && fault == fault_) return;
  have_desired_ = true;
  kind_ = kind;
  fault_ = fault;
  char arg[16];
  const char *cmd = "ON", *a = arg;
  switch (kind) {
    case AlarmKind::None: cmd = "OFF"; a = nullptr; break;
    case AlarmKind::Baby: a = "BABY"; break;
    case AlarmKind::Object: a = "OBJECT"; break;
    case AlarmKind::Unverified: a = "UNVERIFIED"; break;
    case AlarmKind::Fault: snprintf(arg, sizeof arg, "FAULT:E%02u", fault); break;
  }
  if (a) snprintf(desired_, sizeof desired_, "%s:%s", cmd, a);
  else snprintf(desired_, sizeof desired_, "%s", cmd);
  pending_seq_ = ++seq_;
  pending_len_ = formatFrame(pending_frame_, sizeof pending_frame_, pending_seq_, cmd, a);
  pending_ = pending_len_ > 0;
  last_send_ms_ = now_ms;
  if (pending_) sendPending();
}

void AlarmLink::onLine(const char *line, uint32_t now_ms) {
  uint16_t s;
  if (!parseAck(line, &s)) return;
  last_ack_ms_ = now_ms;
  have_ack_ = true;
  if (pending_ && s == pending_seq_) pending_ = false;
}

void AlarmLink::tick(const char *state_name, uint32_t now_ms) {
  if (pending_ && now_ms - last_send_ms_ >= kResendMs) {
    last_send_ms_ = now_ms;
    sendPending();
  }
  if (now_ms - last_ping_ms_ >= kPingMs) {
    last_ping_ms_ = now_ms;
    char arg[48], f[80];
    snprintf(arg, sizeof arg, "%s:%s", state_name, desired_);
    size_t n = formatFrame(f, sizeof f, ++seq_, "PING", arg);
    if (n) write_(f, n);
  }
}

bool AlarmLink::linkOk(uint32_t now_ms) const {
  if (have_ack_) return now_ms - last_ack_ms_ < kLinkTimeoutMs;
  return now_ms < kLinkTimeoutMs;
}

}  // namespace cradle
