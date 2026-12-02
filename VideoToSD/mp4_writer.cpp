#include "mp4_writer.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace {

const uint32_t kTimescale = 90000;  // media timescale (ticks per second)
const uint32_t kMovieTimescale = 1000;

// ---- Annex-B NAL iteration ------------------------------------------------------------------

// Finds the next start code (00 00 01 or 00 00 00 01) at or after `from`.
// Returns its position, or n if none; *sc_len receives its length.
size_t find_start_code(const uint8_t *p, size_t n, size_t from, size_t *sc_len) {
  for (size_t k = from; k + 3 <= n; k++) {
    if (p[k] == 0 && p[k + 1] == 0) {
      if (p[k + 2] == 1) {
        *sc_len = 3;
        return k;
      }
      if (k + 4 <= n && p[k + 2] == 0 && p[k + 3] == 1) {
        *sc_len = 4;
        return k;
      }
    }
  }
  *sc_len = 0;
  return n;
}

template <typename F>
void for_each_nal(const uint8_t *p, size_t n, F fn) {
  size_t sc_len;
  size_t s = find_start_code(p, n, 0, &sc_len);
  while (s < n) {
    size_t start = s + sc_len;
    size_t next_len;
    size_t next = find_start_code(p, n, start, &next_len);
    size_t end = next;
    while (end > start && p[end - 1] == 0) end--;  // trailing_zero_8bits before next start code
    if (end > start) fn(p + start, end - start);
    s = next;
    sc_len = next_len;
  }
}

inline uint8_t nal_type(const uint8_t *nal) { return nal[0] & 0x1F; }
inline bool keep_in_sample(uint8_t t) { return t != 7 && t != 8 && t != 9; }  // drop SPS, PPS, AUD

// ---- Big-endian box builder -----------------------------------------------------------------

struct Buf {
  std::vector<uint8_t> d;
  void u8(uint8_t v) { d.push_back(v); }
  void u16(uint16_t v) { u8(v >> 8); u8(v); }
  void u32(uint32_t v) { u16(v >> 16); u16(v); }
  void bytes(const void *p, size_t n) { d.insert(d.end(), (const uint8_t *)p, (const uint8_t *)p + n); }
  void fourcc(const char *s) { bytes(s, 4); }
  void zeros(size_t n) { d.insert(d.end(), n, 0); }
  size_t begin(const char *type) {
    size_t pos = d.size();
    u32(0);
    fourcc(type);
    return pos;
  }
  size_t begin_full(const char *type, uint8_t version, uint32_t flags) {
    size_t pos = begin(type);
    u32(((uint32_t)version << 24) | (flags & 0xFFFFFF));
    return pos;
  }
  void end(size_t pos) {
    uint32_t size = d.size() - pos;
    d[pos] = size >> 24; d[pos + 1] = size >> 16; d[pos + 2] = size >> 8; d[pos + 3] = size;
  }
  void matrix() {  // unity transform
    const uint32_t m[9] = {0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000};
    for (uint32_t v : m) u32(v);
  }
};

// Buffered writer on top of stdio.
struct Out {
  FILE *f = nullptr;
  size_t written = 0;
  bool ok = true;
  bool write(const void *p, size_t n) {
    if (!ok) return false;
    if (fwrite(p, 1, n, f) != n) ok = false;
    written += n;
    return ok;
  }
  bool be32(uint32_t v) {
    uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    return write(b, 4);
  }
};

}  // namespace

size_t mp4_write_h264(const char *path, const uint8_t *clip, const Mp4Frame *frames, uint32_t n_frames,
                      uint16_t width, uint16_t height) {
  if (n_frames == 0) {
    Serial.println("mp4: no frames");
    return 0;
  }

  // ---- Pass 1: SPS/PPS, per-sample AVCC sizes, durations ----
  const uint8_t *sps = nullptr, *pps = nullptr;
  size_t sps_len = 0, pps_len = 0;
  std::vector<uint32_t> sizes(n_frames);
  std::vector<uint8_t> sync(n_frames);
  uint64_t mdat_payload = 0;
  for (uint32_t i = 0; i < n_frames; i++) {
    uint32_t sz = 0;
    bool is_sync = frames[i].idr;
    for_each_nal(clip + frames[i].offset, frames[i].len, [&](const uint8_t *nal, size_t len) {
      uint8_t t = nal_type(nal);
      if (t == 7 && !sps) { sps = nal; sps_len = len; }
      if (t == 8 && !pps) { pps = nal; pps_len = len; }
      if (t == 5) is_sync = true;  // IDR slice
      if (keep_in_sample(t)) sz += 4 + len;
    });
    sizes[i] = sz;
    sync[i] = is_sync;
    mdat_payload += sz;
  }
  if (!sps || !pps || sps_len < 4) {
    Serial.println("mp4: no SPS/PPS found in stream");
    return 0;
  }

  std::vector<uint32_t> durs(n_frames);
  uint64_t total_dur = 0;
  for (uint32_t i = 0; i + 1 < n_frames; i++) {
    uint64_t dt_us = frames[i + 1].t_us - frames[i].t_us;
    durs[i] = (uint32_t)((dt_us * kTimescale + 500000) / 1000000);
    total_dur += durs[i];
  }
  durs[n_frames - 1] = n_frames > 1 ? (uint32_t)(total_dur / (n_frames - 1)) : kTimescale / 30;
  total_dur += durs[n_frames - 1];
  uint32_t movie_dur = (uint32_t)(total_dur * kMovieTimescale / kTimescale);

  // ---- ftyp ----
  Buf head;
  size_t ftyp = head.begin("ftyp");
  head.fourcc("isom");
  head.u32(0x200);
  head.fourcc("isom"); head.fourcc("iso2"); head.fourcc("avc1"); head.fourcc("mp41");
  head.end(ftyp);
  // ---- mdat header ----
  uint32_t mdat_size = (uint32_t)(8 + mdat_payload);
  head.u32(mdat_size);
  head.fourcc("mdat");
  uint32_t chunk_offset = head.d.size();  // first sample byte

  // ---- moov ----
  Buf m;
  size_t moov = m.begin("moov");

  size_t mvhd = m.begin_full("mvhd", 0, 0);
  m.u32(0); m.u32(0);                // creation / modification time
  m.u32(kMovieTimescale);
  m.u32(movie_dur);
  m.u32(0x00010000);                 // rate 1.0
  m.u16(0x0100);                     // volume 1.0
  m.zeros(10);
  m.matrix();
  m.zeros(24);                       // pre_defined
  m.u32(2);                          // next_track_ID
  m.end(mvhd);

  size_t trak = m.begin("trak");
  size_t tkhd = m.begin_full("tkhd", 0, 0x3);  // enabled | in movie
  m.u32(0); m.u32(0);
  m.u32(1);                          // track_ID
  m.u32(0);
  m.u32(movie_dur);
  m.zeros(8);
  m.u16(0); m.u16(0);                // layer, alternate_group
  m.u16(0);                          // volume (video = 0)
  m.u16(0);
  m.matrix();
  m.u32((uint32_t)width << 16);
  m.u32((uint32_t)height << 16);
  m.end(tkhd);

  size_t mdia = m.begin("mdia");
  size_t mdhd = m.begin_full("mdhd", 0, 0);
  m.u32(0); m.u32(0);
  m.u32(kTimescale);
  m.u32((uint32_t)total_dur);
  m.u16(0x55C4);                     // language "und"
  m.u16(0);
  m.end(mdhd);

  size_t hdlr = m.begin_full("hdlr", 0, 0);
  m.u32(0);
  m.fourcc("vide");
  m.zeros(12);
  m.bytes("VideoHandler", 13);       // includes NUL
  m.end(hdlr);

  size_t minf = m.begin("minf");
  size_t vmhd = m.begin_full("vmhd", 0, 1);
  m.zeros(8);                        // graphicsmode + opcolor
  m.end(vmhd);

  size_t dinf = m.begin("dinf");
  size_t dref = m.begin_full("dref", 0, 0);
  m.u32(1);
  size_t url = m.begin_full("url ", 0, 1);  // self-contained
  m.end(url);
  m.end(dref);
  m.end(dinf);

  size_t stbl = m.begin("stbl");

  size_t stsd = m.begin_full("stsd", 0, 0);
  m.u32(1);
  size_t avc1 = m.begin("avc1");
  m.zeros(6);
  m.u16(1);                          // data_reference_index
  m.zeros(16);                       // pre_defined / reserved
  m.u16(width);
  m.u16(height);
  m.u32(0x00480000); m.u32(0x00480000);  // 72 dpi
  m.u32(0);
  m.u16(1);                          // frame_count
  m.zeros(32);                       // compressorname
  m.u16(0x0018);                     // depth
  m.u16(0xFFFF);                     // pre_defined = -1
  size_t avcC = m.begin("avcC");
  m.u8(1);                           // configurationVersion
  m.u8(sps[1]); m.u8(sps[2]); m.u8(sps[3]);  // profile, compat, level
  m.u8(0xFF);                        // 4-byte NAL lengths
  m.u8(0xE1);                        // 1 SPS
  m.u16(sps_len); m.bytes(sps, sps_len);
  m.u8(1);                           // 1 PPS
  m.u16(pps_len); m.bytes(pps, pps_len);
  m.end(avcC);
  m.end(avc1);
  m.end(stsd);

  // stts: run-length encoded sample durations
  size_t stts = m.begin_full("stts", 0, 0);
  size_t stts_count_pos = m.d.size();
  m.u32(0);
  uint32_t runs = 0;
  for (uint32_t i = 0; i < n_frames;) {
    uint32_t j = i;
    while (j < n_frames && durs[j] == durs[i]) j++;
    m.u32(j - i);
    m.u32(durs[i]);
    runs++;
    i = j;
  }
  m.d[stts_count_pos] = runs >> 24; m.d[stts_count_pos + 1] = runs >> 16;
  m.d[stts_count_pos + 2] = runs >> 8; m.d[stts_count_pos + 3] = runs;
  m.end(stts);

  // stss: sync samples (1-based)
  size_t stss = m.begin_full("stss", 0, 0);
  uint32_t n_sync = 0;
  for (uint32_t i = 0; i < n_frames; i++) n_sync += sync[i];
  m.u32(n_sync);
  for (uint32_t i = 0; i < n_frames; i++) if (sync[i]) m.u32(i + 1);
  m.end(stss);

  // stsc: all samples in one chunk
  size_t stsc = m.begin_full("stsc", 0, 0);
  m.u32(1);
  m.u32(1); m.u32(n_frames); m.u32(1);
  m.end(stsc);

  size_t stsz = m.begin_full("stsz", 0, 0);
  m.u32(0);
  m.u32(n_frames);
  for (uint32_t s : sizes) m.u32(s);
  m.end(stsz);

  size_t stco = m.begin_full("stco", 0, 0);
  m.u32(1);
  m.u32(chunk_offset);
  m.end(stco);

  m.end(stbl);
  m.end(minf);
  m.end(mdia);
  m.end(trak);
  m.end(moov);

  // ---- Write file ----
  Out out;
  out.f = fopen(path, "wb");
  if (!out.f) {
    Serial.printf("mp4: cannot create %s\n", path);
    return 0;
  }
  static char iobuf[32 * 1024];
  setvbuf(out.f, iobuf, _IOFBF, sizeof(iobuf));

  out.write(head.d.data(), head.d.size());
  for (uint32_t i = 0; i < n_frames && out.ok; i++) {
    for_each_nal(clip + frames[i].offset, frames[i].len, [&](const uint8_t *nal, size_t len) {
      if (keep_in_sample(nal_type(nal))) {
        out.be32((uint32_t)len);
        out.write(nal, len);
      }
    });
  }
  out.write(m.d.data(), m.d.size());
  bool ok = out.ok;
  if (fclose(out.f) != 0) ok = false;
  if (!ok) {
    Serial.printf("mp4: write error on %s (card full or removed?)\n", path);
    return 0;
  }
  return out.written;
}
