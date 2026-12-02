#pragma once
// Minimal MP4 (ISO BMFF) writer for a single H.264 video track.
//
// Input: an Annex-B H.264 stream (start-code delimited NAL units, as produced by the ESP32-P4
// hardware encoder) held in one memory buffer, plus a per-frame table. Output: a standard
// .mp4 (ftyp + mdat + moov) that plays in VLC, Windows Media Player, browsers, phones, etc.
//
// SPS/PPS are taken from the first IDR frame and stored in the avcC box; samples are converted
// to 4-byte length-prefixed NAL units (AVCC) with SPS/PPS/AUD removed.

#include <stdint.h>
#include <stddef.h>

struct Mp4Frame {
  uint32_t offset;  // byte offset of this frame's Annex-B data in the clip buffer
  uint32_t len;     // Annex-B byte length
  uint64_t t_us;    // capture timestamp, microseconds (any epoch)
  bool idr;         // true for IDR (sync) frames
};

// Writes the clip to `path` (a VFS path, e.g. "/sdcard/VID_0001.mp4").
// Returns the number of bytes written, or 0 on failure (reason printed to Serial).
size_t mp4_write_h264(const char *path, const uint8_t *clip, const Mp4Frame *frames, uint32_t n_frames,
                      uint16_t width, uint16_t height);
