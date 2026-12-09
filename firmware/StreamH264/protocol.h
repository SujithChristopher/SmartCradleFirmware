// SmartCradle UDP stream protocol, H.264 variant (spike). All fields little-endian.
// Same header layout as the MJPEG protocol (firmware/Cradle/protocol.h); new message types.
#pragma once
#include <stdint.h>

#define SC_MAGIC         0x4353u  // bytes 'S','C'
#define SC_VERSION       1
#define SC_BOARD_PORT    5000
#define SC_CHUNK_PAYLOAD 1400     // keeps each datagram under a 1500-byte MTU

enum : uint8_t {
  SC_TYPE_HELLO  = 1,  // viewer -> board, every <= 1 s
  SC_TYPE_STATS  = 3,  // board -> viewer: JSON text payload
  SC_TYPE_H264   = 4,  // board -> viewer: piece of one H.264 access unit (Annex B)
  SC_TYPE_KEYREQ = 5,  // viewer -> board: lost data, please send an IDR frame
};

typedef struct __attribute__((packed)) {
  uint16_t magic;
  uint8_t  version;
  uint8_t  type;
} sc_hdr_t;  // 4 bytes; HELLO and KEYREQ are this header + 4 reserved bytes

typedef struct __attribute__((packed)) {
  uint16_t magic;
  uint8_t  version;
  uint8_t  type;         // SC_TYPE_H264
  uint32_t frame_id;     // consecutive; a gap means a frame was dropped on the board
  uint16_t chunk_idx;
  uint16_t chunk_count;
  uint32_t frame_len;    // total access-unit bytes
} sc_chunk_hdr_t;  // 16 bytes, followed by <= SC_CHUNK_PAYLOAD bytes
