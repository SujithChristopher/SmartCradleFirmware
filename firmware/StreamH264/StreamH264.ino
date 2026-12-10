// SPIKE (throwaway): IMX219 -> H.264 (hardware) -> live UDP stream + optional raw .h264 on SD.
//
// Questions it answers: does 1632x1232 H.264 hold a usable frame rate while it is both sent
// over Wi-Fi and written to SD, and does a browser (WebCodecs) decode it smoothly?
//
// core 1 (loop):   DQBUF -> H.264 encode -> copy access unit into the net ring and the SD ring
// core 0 (tasks):  net task sends ring -> UDP chunks;  sd task appends ring -> /sdcard/h264_N.h264
// The rings sit in PSRAM, so SD write stalls or a slow Wi-Fi link never block the camera.
//
// Viewer: scripts/h264_view.py (relays UDP to a browser page). Protocol in protocol.h.
// Serial (115200):  r = start/stop SD recording,  b<kbps> = set bitrate (e.g. b2000)

#include <Arduino.h>
#include <WiFi.h>
#include <SD_MMC.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include "esp_video_init.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"
#include "linux/videodev2.h"
#include "esp_h264_enc_single_hw.h"
extern "C" {
#include "esp_h264_alloc.h"  // header lacks its own extern "C" guard
}
#include "freertos/ringbuf.h"
#include "lwip/sockets.h"
#include <IMX219_P4.h>
#include <wifi_secrets.h>
#include "protocol.h"

// ---- Settings -------------------------------------------------------------------------------
static const uint32_t VIDEO_FPS     = 30;       // encoder rate-control assumption
static const uint32_t GOP           = 30;       // IDR every ~1 s
static uint32_t       bitrate       = 3000000;  // bit/s, change with b<kbps>
static const size_t   ENC_OUT_BYTES = 512 * 1024;
static const size_t   NET_RING      = 4 * 1024 * 1024;
static const size_t   SD_RING       = 8 * 1024 * 1024;
static const int      CAPTURE_BUFS  = 3;
static const uint32_t CLIENT_TIMEOUT_MS = 3000;

#define CAM_SCCB_PORT 0
#define CAM_SCCB_SCL  8
#define CAM_SCCB_SDA  7

// ---- State ----------------------------------------------------------------------------------
static int cam_fd = -1;
static uint8_t *cap_buf[CAPTURE_BUFS];
static uint32_t frame_w, frame_h;
static size_t frame_bytes;

static esp_h264_enc_handle_t enc;
static esp_h264_enc_param_handle_t enc_param;
static uint8_t *enc_out;
static uint32_t enc_out_size;

static RingbufHandle_t net_rb, sd_rb;
static int sock = -1;
static sockaddr_in client;
static volatile bool have_client = false;
static uint32_t last_hello_ms;
static volatile bool idr_wanted = false;   // set by net task / HELLO, consumed by the encoder
static volatile bool recording = false;
static uint32_t frame_id = 0;

// stats (reset every second)
static volatile uint32_t st_frames, st_bytes, st_enc_us, st_net_drop, st_sd_drop, st_send_fail, st_idr;
static volatile uint32_t st_sd_bytes, st_sd_max_ms;

static void fail(const char *msg) {
  Serial.printf("ERROR: %s\n", msg);
  pinMode(LED_BUILTIN, OUTPUT);
  while (true) { digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN)); delay(100); }
}

// ---- Camera / encoder (same as VideoToSD) ----------------------------------------------------
static bool selectMacroblockAlignedMode() {
  for (uint32_t i = 0; i < 16; i++) {
    struct v4l2_sensor_format_enum e = {};
    e.index = i;
    if (ioctl(cam_fd, VIDIOC_ENUM_SENSOR_FMT, &e) != 0) break;
    if (e.format.width % 16 == 0 && e.format.height % 16 == 0 && e.format.width <= 1920) {
      if (ioctl(cam_fd, VIDIOC_S_SENSOR_FMT, &e.format) != 0) return false;
      Serial.printf("sensor mode: %s\n", e.format.name);
      return true;
    }
  }
  return false;
}

static void initCamera() {
  esp_video_init_csi_config_t csi = {};
  csi.sccb_config.init_sccb = true;
  csi.sccb_config.i2c_config.port = CAM_SCCB_PORT;
  csi.sccb_config.i2c_config.scl_pin = (gpio_num_t)CAM_SCCB_SCL;
  csi.sccb_config.i2c_config.sda_pin = (gpio_num_t)CAM_SCCB_SDA;
  csi.sccb_config.freq = 100000;
  csi.reset_pin = GPIO_NUM_NC;
  csi.pwdn_pin = GPIO_NUM_NC;
  esp_video_init_config_t cfg = {};
  cfg.csi = &csi;
  if (esp_video_init(&cfg) != ESP_OK) fail("esp_video_init (camera not detected?)");
  cam_fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
  if (cam_fd < 0) fail("open /dev/video0");
  if (!selectMacroblockAlignedMode()) fail("no 16-aligned sensor mode");

  struct v4l2_format fmt = {};
  fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  if (ioctl(cam_fd, VIDIOC_G_FMT, &fmt) != 0) fail("G_FMT");
  fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420;
  if (ioctl(cam_fd, VIDIOC_S_FMT, &fmt) != 0) fail("S_FMT YUV420");
  if (ioctl(cam_fd, VIDIOC_G_FMT, &fmt) != 0) fail("G_FMT");
  frame_w = fmt.fmt.pix.width;
  frame_h = fmt.fmt.pix.height;
  if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUV420) fail("ISP did not accept YUV420");
  frame_bytes = (size_t)frame_w * frame_h * 3 / 2;
  Serial.printf("camera: %lux%lu YUV420\n", (unsigned long)frame_w, (unsigned long)frame_h);

  struct v4l2_requestbuffers req = {};
  req.count = CAPTURE_BUFS;
  req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  req.memory = V4L2_MEMORY_MMAP;
  if (ioctl(cam_fd, VIDIOC_REQBUFS, &req) != 0) fail("REQBUFS");
  for (int i = 0; i < CAPTURE_BUFS; i++) {
    struct v4l2_buffer b = {};
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = i;
    if (ioctl(cam_fd, VIDIOC_QUERYBUF, &b) != 0) fail("QUERYBUF");
    cap_buf[i] = (uint8_t *)mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, cam_fd, b.m.offset);
    if (!cap_buf[i]) fail("mmap");
    if (ioctl(cam_fd, VIDIOC_QBUF, &b) != 0) fail("QBUF");
  }
}

static void initEncoder() {
  enc_out = (uint8_t *)esp_h264_aligned_calloc(16, 1, ENC_OUT_BYTES, &enc_out_size, ESP_H264_MEM_SPIRAM);
  if (!enc_out) fail("no memory for encoder output");
  esp_h264_enc_cfg_hw_t cfg = {};
  cfg.pic_type = ESP_H264_RAW_FMT_O_UYY_E_VYY;
  cfg.gop = GOP;
  cfg.fps = VIDEO_FPS;
  cfg.res.width = frame_w;
  cfg.res.height = frame_h;
  cfg.rc.bitrate = bitrate;
  cfg.rc.qp_min = 20;
  cfg.rc.qp_max = 45;
  if (esp_h264_enc_hw_new(&cfg, &enc) != ESP_H264_ERR_OK) fail("esp_h264_enc_hw_new");
  if (esp_h264_enc_open(enc) != ESP_H264_ERR_OK) fail("esp_h264_enc_open");
  esp_h264_enc_param_hw_handle_t hw = nullptr;
  if (esp_h264_enc_hw_get_param_hd(enc, &hw) != ESP_H264_ERR_OK || !hw) fail("get_param_hd");
  enc_param = &hw->base;
}

static void startStream() {
  int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  imx219p4_reserve_psram();  // all PSRAM buffers exist; force CSI ctlr into internal RAM
  int r = ioctl(cam_fd, VIDIOC_STREAMON, &type);
  imx219p4_release_psram();
  if (r != 0) fail("STREAMON");
}

// ---- Network ---------------------------------------------------------------------------------
static bool sendPacket(const void *data, size_t len) {
  for (int tries = 0; tries < 20; tries++) {
    int r = sendto(sock, data, len, 0, (sockaddr *)&client, sizeof(client));
    if (r == (int)len) return true;
    if (errno != ENOMEM && errno != EAGAIN && errno != EWOULDBLOCK) return false;
    vTaskDelay(1);  // lwIP / esp_hosted TX queue full: let it drain
  }
  return false;
}

static void pollViewer() {
  uint8_t buf[64];
  sockaddr_in from;
  socklen_t fl = sizeof(from);
  while (true) {
    int n = recvfrom(sock, buf, sizeof(buf), 0, (sockaddr *)&from, &fl);
    if (n < (int)sizeof(sc_hdr_t)) break;
    const sc_hdr_t *h = (const sc_hdr_t *)buf;
    if (h->magic != SC_MAGIC || h->version != SC_VERSION) continue;
    if (h->type == SC_TYPE_HELLO) {
      if (!have_client || from.sin_addr.s_addr != client.sin_addr.s_addr || from.sin_port != client.sin_port) {
        Serial.printf("viewer %s:%u connected\n", inet_ntoa(from.sin_addr), ntohs(from.sin_port));
        client = from;
        idr_wanted = true;  // a new viewer can only start decoding at an IDR
      }
      have_client = true;
      last_hello_ms = millis();
    } else if (h->type == SC_TYPE_KEYREQ) {
      idr_wanted = true;
    }
  }
  if (have_client && millis() - last_hello_ms > CLIENT_TIMEOUT_MS) {
    Serial.println("viewer timed out");
    have_client = false;
  }
}

// Ring item = 8-byte prefix (frame_id, len) + access unit.
static void netTask(void *) {
  static uint8_t pkt[sizeof(sc_chunk_hdr_t) + SC_CHUNK_PAYLOAD];
  for (;;) {
    pollViewer();
    size_t sz;
    uint8_t *item = (uint8_t *)xRingbufferReceive(net_rb, &sz, pdMS_TO_TICKS(20));
    if (!item) continue;
    uint32_t fid, len;
    memcpy(&fid, item, 4);
    memcpy(&len, item + 4, 4);
    const uint8_t *au = item + 8;
    if (have_client) {
      sc_chunk_hdr_t *hdr = (sc_chunk_hdr_t *)pkt;
      hdr->magic = SC_MAGIC;
      hdr->version = SC_VERSION;
      hdr->type = SC_TYPE_H264;
      hdr->frame_id = fid;
      hdr->chunk_count = (len + SC_CHUNK_PAYLOAD - 1) / SC_CHUNK_PAYLOAD;
      hdr->frame_len = len;
      for (uint16_t i = 0; i < hdr->chunk_count; i++) {
        uint32_t off = (uint32_t)i * SC_CHUNK_PAYLOAD;
        uint32_t n = min<uint32_t>(SC_CHUNK_PAYLOAD, len - off);
        hdr->chunk_idx = i;
        memcpy(pkt + sizeof(sc_chunk_hdr_t), au + off, n);
        if (!sendPacket(pkt, sizeof(sc_chunk_hdr_t) + n)) {
          st_send_fail++;
          break;  // viewer will see the gap and ask for an IDR
        }
      }
    }
    vRingbufferReturnItem(net_rb, item);
  }
}

// ---- SD --------------------------------------------------------------------------------------
static void sdTask(void *) {
  FILE *f = nullptr;
  bool synced_to_idr = false;
  for (;;) {
    if (!recording && f) {
      fclose(f);
      f = nullptr;
      Serial.println("SD recording stopped");
    }
    size_t sz;
    uint8_t *item = (uint8_t *)xRingbufferReceive(sd_rb, &sz, pdMS_TO_TICKS(50));
    if (!item) continue;
    uint32_t len;
    memcpy(&len, item + 4, 4);
    const uint8_t *au = item + 8;
    bool idr = len > 4 && (au[4] & 0x1f) == 7;  // IDR AUs start with SPS (00 00 00 01 67)
    if (recording && !f) {
      char path[40];
      struct stat st;
      for (int i = 1; i < 1000; i++) {
        snprintf(path, sizeof(path), "/sdcard/h264_%03d.h264", i);
        if (stat(path, &st) != 0) break;
      }
      f = fopen(path, "wb");
      synced_to_idr = false;
      Serial.printf("SD recording -> %s\n", path + 7);
    }
    if (f) {
      if (idr) synced_to_idr = true;
      if (synced_to_idr) {
        uint32_t t0 = millis();
        fwrite(au, 1, len, f);
        uint32_t dt = millis() - t0;
        if (dt > st_sd_max_ms) st_sd_max_ms = dt;
        st_sd_bytes += len;
      }
    }
    vRingbufferReturnItem(sd_rb, item);
  }
}

// ---- Setup / loop ----------------------------------------------------------------------------
static void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  Serial.printf("Connecting to '%s'", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) { delay(250); Serial.print('.'); }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) fail("Wi-Fi connect failed");
  Serial.printf("Wi-Fi OK ip=%s rssi=%d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
}

static void pushToRing(RingbufHandle_t rb, uint32_t fid, const uint8_t *au, uint32_t len,
                       volatile uint32_t &drops) {
  void *slot = nullptr;
  if (xRingbufferSendAcquire(rb, &slot, len + 8, 0) != pdTRUE || !slot) { drops++; return; }
  memcpy(slot, &fid, 4);
  memcpy((uint8_t *)slot + 4, &len, 4);
  memcpy((uint8_t *)slot + 8, au, len);
  xRingbufferSendComplete(rb, slot);
}

void setup() {
  Serial.begin(115200);
  for (uint32_t t = millis(); !Serial && millis() - t < 5000;) delay(10);
  delay(200);
  pinMode(LED_BUILTIN, OUTPUT);
  Serial.println("\n=== SPIKE StreamH264: IMX219 -> H.264 -> UDP + SD ===");

  if (!SD_MMC.begin()) Serial.println("SD: mount failed (recording disabled)");
  else Serial.printf("SD: %llu MB free\n", (SD_MMC.totalBytes() - SD_MMC.usedBytes()) >> 20);

  // All PSRAM buffers before the camera starts (see IMX219_P4 notes), camera before Wi-Fi.
  initCamera();
  initEncoder();
  net_rb = xRingbufferCreateWithCaps(NET_RING, RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM);
  sd_rb = xRingbufferCreateWithCaps(SD_RING, RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM);
  if (!net_rb || !sd_rb) fail("ring buffers");
  startStream();

  connectWiFi();
  sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(SC_BOARD_PORT);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (sock < 0 || bind(sock, (sockaddr *)&addr, sizeof(addr)) < 0) fail("UDP socket");
  fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);

  xTaskCreatePinnedToCore(netTask, "net", 6144, nullptr, 5, nullptr, 0);
  xTaskCreatePinnedToCore(sdTask, "sd", 6144, nullptr, 4, nullptr, 0);
  Serial.printf("H.264 %lux%lu gop %lu, %lu kbit/s. udp/%u; r = SD record, b<kbps> = bitrate\n",
                (unsigned long)frame_w, (unsigned long)frame_h, (unsigned long)GOP,
                (unsigned long)(bitrate / 1000), SC_BOARD_PORT);
}

static void handleSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd == "r") {
    recording = !recording;
    if (recording) idr_wanted = true;  // file starts at an IDR right away
  } else if (cmd.startsWith("b")) {
    uint32_t kbps = cmd.substring(1).toInt();
    if (kbps >= 200 && kbps <= 20000) {
      bitrate = kbps * 1000;
      esp_h264_err_t e = esp_h264_enc_set_bitrate(enc_param, bitrate);
      Serial.printf("bitrate -> %lu kbit/s (%s)\n", (unsigned long)kbps, e == ESP_H264_ERR_OK ? "ok" : "failed");
    }
  }
}

static void printStats() {
  static uint32_t t0 = millis();
  uint32_t dt = millis() - t0;
  if (dt < 1000) return;
  t0 = millis();
  uint32_t f = st_frames ? st_frames : 1;
  char json[320];
  snprintf(json, sizeof(json),
           "{\"fps\":%.1f,\"kbps\":%lu,\"w\":%lu,\"h\":%lu,\"enc_ms\":%.1f,\"idr\":%lu,\"net_drop\":%lu,"
           "\"send_fail\":%lu,\"rec\":%d,\"sd_kbps\":%lu,\"sd_max_ms\":%lu,\"sd_drop\":%lu,"
           "\"net_free_kb\":%u,\"sd_free_kb\":%u,\"rssi\":%d,\"viewer\":%d}",
           st_frames * 1000.0f / dt, (unsigned long)(st_bytes * 8 / dt), (unsigned long)frame_w,
           (unsigned long)frame_h, st_enc_us / 1000.0f / f, (unsigned long)st_idr,
           (unsigned long)st_net_drop, (unsigned long)st_send_fail, recording ? 1 : 0,
           (unsigned long)(st_sd_bytes * 8 / dt), (unsigned long)st_sd_max_ms, (unsigned long)st_sd_drop,
           (unsigned)(xRingbufferGetCurFreeSize(net_rb) >> 10), (unsigned)(xRingbufferGetCurFreeSize(sd_rb) >> 10),
           WiFi.RSSI(), have_client ? 1 : 0);
  Serial.println(json);
  if (have_client) {
    uint8_t pkt[sizeof(sc_hdr_t) + sizeof(json)];
    sc_hdr_t *h = (sc_hdr_t *)pkt;
    h->magic = SC_MAGIC;
    h->version = SC_VERSION;
    h->type = SC_TYPE_STATS;
    size_t n = strlen(json);
    memcpy(pkt + sizeof(sc_hdr_t), json, n);
    sendto(sock, pkt, sizeof(sc_hdr_t) + n, 0, (sockaddr *)&client, sizeof(client));
  }
  st_frames = st_bytes = st_enc_us = st_net_drop = st_sd_drop = st_send_fail = st_idr = 0;
  st_sd_bytes = st_sd_max_ms = 0;
}

void loop() {
  handleSerial();
  printStats();

  struct v4l2_buffer b = {};
  b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  b.memory = V4L2_MEMORY_MMAP;
  if (ioctl(cam_fd, VIDIOC_DQBUF, &b) != 0) { delay(5); return; }

  if (!have_client && !recording) {  // nobody needs video: keep the ISP (AE/AWB) running only
    ioctl(cam_fd, VIDIOC_QBUF, &b);
    digitalWrite(LED_BUILTIN, (millis() / 500) & 1);
    return;
  }

  if (idr_wanted) {
    idr_wanted = false;
    esp_h264_enc_force_idr(enc_param);
  }
  uint32_t t0 = micros();
  esp_h264_enc_in_frame_t in = {};
  in.raw_data.buffer = cap_buf[b.index];
  in.raw_data.len = frame_bytes;
  in.pts = millis();
  esp_h264_enc_out_frame_t out = {};
  out.raw_data.buffer = enc_out;
  out.raw_data.len = enc_out_size;
  esp_h264_err_t err = esp_h264_enc_process(enc, &in, &out);
  ioctl(cam_fd, VIDIOC_QBUF, &b);
  if (err != ESP_H264_ERR_OK) return;
  st_enc_us += micros() - t0;

  uint32_t fid = frame_id++;
  if (out.frame_type == ESP_H264_FRAME_TYPE_IDR) st_idr++;
  if (have_client) pushToRing(net_rb, fid, enc_out, out.length, st_net_drop);
  if (recording) pushToRing(sd_rb, fid, enc_out, out.length, st_sd_drop);
  st_frames++;
  st_bytes += out.length;
  digitalWrite(LED_BUILTIN, fid & 1);
}
