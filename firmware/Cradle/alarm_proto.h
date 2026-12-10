// HC-12 alarm radio protocol (no hardware access; unit-tested on the PC).
//
//   cradle -> alarm unit:  $SC,<seq>,<cmd>[,<arg>]*XX\n   cmd ON (BABY|OBJECT|UNVERIFIED|FAULT:Exx),
//                                                          OFF, PING (arg = <state>:<desired>, e.g.
//                                                          IDLE:ON:FAULT:E12 or IDLE:OFF, so a
//                                                          restarted alarm unit relearns the alarm)
//   alarm unit -> cradle:  $AU,<seq>,ACK*XX\n
//   XX = CRC-8 (poly 0x07, init 0, MSB first) of the text between '$' and '*', uppercase hex.
//
// ON/OFF is resent every second until its ACK arrives; PING every 5 s. The link counts as
// lost when no ACK arrived for 30 s (with a 30 s grace period after boot).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "cradle_logic.h"

namespace cradle {

uint8_t crc8(const char *s, size_t n);
size_t formatFrame(char *buf, size_t cap, uint16_t seq, const char *cmd, const char *arg);
bool parseAck(const char *line, uint16_t *seq);

class AlarmLink {
 public:
  using WriteFn = void (*)(const char *frame, size_t len);
  explicit AlarmLink(WriteFn w) : write_(w) {}
  void setDesired(AlarmKind kind, uint8_t fault, uint32_t now_ms);
  void onLine(const char *line, uint32_t now_ms);
  void tick(const char *state_name, uint32_t now_ms);
  bool linkOk(uint32_t now_ms) const;
  bool pending() const { return pending_; }
  uint32_t lastAckMs() const { return last_ack_ms_; }

  static const uint32_t kResendMs = 1000, kPingMs = 5000, kLinkTimeoutMs = 30000;

 private:
  void sendPending();

  WriteFn write_;
  AlarmKind kind_ = AlarmKind::None;
  uint8_t fault_ = 0;
  char desired_[24] = "OFF";  // ON:BABY, ON:FAULT:E12, OFF ... (repeated in every PING)
  bool have_desired_ = false;
  uint16_t seq_ = 0, pending_seq_ = 0;
  bool pending_ = false;
  char pending_frame_[48] = {};
  size_t pending_len_ = 0;
  uint32_t last_send_ms_ = 0, last_ping_ms_ = 0, last_ack_ms_ = 0;
  bool have_ack_ = false;
};

}  // namespace cradle
