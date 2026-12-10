#include <cstring>
#include <string>
#include <vector>
#include "alarm_proto.h"
#include "check.h"

using namespace cradle;

static std::vector<std::string> g_sent;
static void capture(const char *frame, size_t len) { g_sent.emplace_back(frame, len); }

static std::string ackFor(uint16_t seq) {
  char body[32];
  snprintf(body, sizeof body, "AU,%u,ACK", seq);
  char line[48];
  snprintf(line, sizeof line, "$%s*%02X\n", body, crc8(body, strlen(body)));
  return line;
}

// Sequence number of a "$SC,<seq>,..." frame.
static uint16_t seqOf(const std::string &f) { return (uint16_t)atoi(f.c_str() + 4); }

TEST(crc8_check_value) { CHECK_EQ(crc8("123456789", 9), 0xF4); }

TEST(format_on_baby) {
  char b[64];
  size_t n = formatFrame(b, sizeof b, 1, "ON", "BABY");
  CHECK(std::string(b, n) == "$SC,1,ON,BABY*59\n");
}

TEST(format_without_arg) {
  char b[64];
  size_t n = formatFrame(b, sizeof b, 3, "OFF", nullptr);
  std::string f(b, n);
  CHECK(f.rfind("$SC,3,OFF*", 0) == 0);
  CHECK_EQ(f.back(), '\n');
}

TEST(format_too_small) {
  char b[8];
  CHECK_EQ(formatFrame(b, sizeof b, 1, "ON", "BABY"), (size_t)0);
}

TEST(parse_ack_ok) {
  uint16_t s = 0;
  CHECK(parseAck("$AU,7,ACK*05\r\n", &s));
  CHECK_EQ(s, 7);
  CHECK(parseAck("$AU,7,ACK*05", &s));
}

TEST(parse_ack_bad_crc) {
  uint16_t s;
  CHECK(!parseAck("$AU,7,ACK*06", &s));
}

TEST(parse_ack_garbage) {
  uint16_t s;
  CHECK(!parseAck("", &s));
  CHECK(!parseAck("\xff\xfe$A", &s));
  CHECK(!parseAck("$SC,7,ACK*05", &s));
  CHECK(!parseAck("$AU,x,ACK*00", &s));
  CHECK(!parseAck("$AU,7,ACK", &s));
}

TEST(link_sends_on_change_and_resends) {
  g_sent.clear();
  AlarmLink l(capture);
  l.setDesired(AlarmKind::Baby, 0, 0);
  CHECK_EQ(g_sent.size(), (size_t)1);
  CHECK(g_sent[0].find(",ON,BABY*") != std::string::npos);
  l.tick("BABY_INSIDE", 999);
  CHECK_EQ(g_sent.size(), (size_t)1);
  l.tick("BABY_INSIDE", 1000);
  CHECK_EQ(g_sent.size(), (size_t)2);
  CHECK(g_sent[1] == g_sent[0]);
  CHECK(l.pending());
}

TEST(link_ack_stops_resend) {
  g_sent.clear();
  AlarmLink l(capture);
  l.setDesired(AlarmKind::Baby, 0, 0);
  l.onLine(ackFor(seqOf(g_sent[0])).c_str(), 300);
  CHECK(!l.pending());
  CHECK_EQ(l.lastAckMs(), 300u);
  l.tick("BABY_INSIDE", 2000);
  for (auto &f : g_sent) CHECK(f == g_sent[0] || f.find("PING") != std::string::npos);
  CHECK_EQ(g_sent.size(), (size_t)1);
}

TEST(link_new_command_replaces_pending) {
  g_sent.clear();
  AlarmLink l(capture);
  l.setDesired(AlarmKind::Baby, 0, 0);
  l.setDesired(AlarmKind::None, 0, 200);
  CHECK_EQ(g_sent.size(), (size_t)2);
  CHECK(g_sent[1].find(",OFF*") != std::string::npos);
  CHECK_EQ(seqOf(g_sent[1]), 2);
  l.tick("RETRIEVAL", 1200);
  CHECK(g_sent.back() == g_sent[1]);  // the OFF is resent, not the ON
}

TEST(link_same_desired_not_resent) {
  g_sent.clear();
  AlarmLink l(capture);
  l.setDesired(AlarmKind::Baby, 0, 0);
  l.setDesired(AlarmKind::Baby, 0, 10);
  CHECK_EQ(g_sent.size(), (size_t)1);
}

TEST(link_fault_code_format) {
  g_sent.clear();
  AlarmLink l(capture);
  l.setDesired(AlarmKind::Fault, 7, 0);
  CHECK(g_sent[0].find(",ON,FAULT:E07*") != std::string::npos);
  l.setDesired(AlarmKind::Fault, 12, 10);  // a different fault is a new command
  CHECK(g_sent.back().find(",ON,FAULT:E12*") != std::string::npos);
  l.setDesired(AlarmKind::Unverified, 0, 20);
  CHECK(g_sent.back().find(",ON,UNVERIFIED*") != std::string::npos);
  l.setDesired(AlarmKind::Object, 0, 30);
  CHECK(g_sent.back().find(",ON,OBJECT*") != std::string::npos);
}

TEST(link_ping_every_5s) {
  g_sent.clear();
  AlarmLink l(capture);
  for (uint32_t t = 0; t <= 5000; t += 50) l.tick("IDLE", t);
  int pings = 0;
  for (auto &f : g_sent) pings += f.find(",PING,IDLE:OFF*") != std::string::npos;
  CHECK_EQ(pings, 1);
}

TEST(link_ok_grace_then_timeout) {
  g_sent.clear();
  AlarmLink l(capture);
  CHECK(l.linkOk(29999));
  CHECK(!l.linkOk(30000));
  l.onLine(ackFor(1).c_str(), 31000);
  CHECK(l.linkOk(60999));
  CHECK(!l.linkOk(61000));
}

TEST(link_ignores_bad_lines) {
  g_sent.clear();
  AlarmLink l(capture);
  l.setDesired(AlarmKind::Baby, 0, 0);
  l.onLine("$AU,1,ACK*00", 100);
  l.onLine("junk", 100);
  CHECK(l.pending());
}

// A power-cycled alarm unit must learn the current alarm from the next PING.
TEST(ping_carries_desired_alarm) {
  g_sent.clear();
  AlarmLink l(capture);
  l.setDesired(AlarmKind::Fault, 12, 0);
  for (uint32_t t = 50; t <= 5000; t += 50) l.tick("IDLE", t);
  bool found = false;
  for (auto &f : g_sent) found |= f.find(",PING,IDLE:ON:FAULT:E12*") != std::string::npos;
  CHECK(found);
  g_sent.clear();
  l.setDesired(AlarmKind::None, 0, 5100);
  for (uint32_t t = 5150; t <= 10000; t += 50) l.tick("IDLE", t);
  found = false;
  for (auto &f : g_sent) found |= f.find(",PING,IDLE:OFF*") != std::string::npos;
  CHECK(found);
}
