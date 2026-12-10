// SmartCradle UDP stream protocol v1. All fields little-endian.
// Keep in sync with app/src-tauri/src/stream.rs.
#pragma once
#include <stdint.h>

#define SC_MAGIC         0x4353u  // bytes 'S','C'
#define SC_VERSION       1
#define SC_BOARD_PORT    5000
#define SC_CHUNK_PAYLOAD 1400     // keeps each datagram under a 1500-byte MTU

enum : uint8_t {
  SC_TYPE_HELLO = 1,  // viewer -> board
  SC_TYPE_CHUNK = 2,  // board -> viewer: piece of a JPEG frame
  SC_TYPE_STATS = 3,  // board -> viewer: JSON text payload
};

typedef struct __attribute__((packed)) {
  uint16_t magic;
  uint8_t  version;
  uint8_t  type;
} sc_hdr_t;  // 4 bytes

typedef struct __attribute__((packed)) {
  uint16_t magic;
  uint8_t  version;
  uint8_t  type;     // SC_TYPE_HELLO
  uint8_t  quality;  // JPEG quality 5..95, anything else = keep current
  uint8_t  reserved[3];
} sc_hello_t;  // 8 bytes

typedef struct __attribute__((packed)) {
  uint16_t magic;
  uint8_t  version;
  uint8_t  type;         // SC_TYPE_CHUNK
  uint32_t frame_id;
  uint16_t chunk_idx;
  uint16_t chunk_count;
  uint32_t frame_len;    // total JPEG bytes
} sc_chunk_hdr_t;  // 16 bytes, followed by <= SC_CHUNK_PAYLOAD bytes
