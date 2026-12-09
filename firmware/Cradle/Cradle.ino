// SmartCradle main firmware: live camera preview + HTTP API for the Tauri app.
//
//   udp/5000  MJPEG preview (same as StreamUDP, see below)
//   tcp/80    HTTP API (http_api.cpp): status/temperature, speaker, SD-card files
//
// Tasks: loop() (core 1) runs the camera/stream; the HTTP server, the DS18B20 reader and the
// speaker player run in their own FreeRTOS tasks on core 0 so they never stall the video.
//
// Build with the huge_app partition scheme (the app is > 1.25 MB):
//   --fqbn esp32:esp32:dfrobot_firebeetle2_esp32p4:PartitionScheme=huge_app
//
// Live MJPEG preview over Wi-Fi/UDP.
//
// IMX219 custom x4-binned mode (full 3280x2464 array -> 820x616, ~19 fps, full 120 deg FOV)
//   -> ISP RGB565 -> PPA centre-crop 788x591 + scale 13/16 -> 640x480 -> hardware JPEG -> UDP.
// Wi-Fi goes through the onboard ESP32-C6 co-processor (esp_hosted over SDIO).
//
// Why binning: PPA throughput is ~26 Mpixel/s from PSRAM, so scaling the default 1640x1232
// frame took 60 ms (10 fps). Binning in the sensor cuts PPA to 16 ms.
//
// Protocol (see protocol.h, mirrored in app/src-tauri/src/stream.rs):
//   viewer -> board:5000  HELLO every <=1 s (unicast or broadcast). The board streams to the
//                         last HELLO sender and stops when HELLOs stop for CLIENT_TIMEOUT_MS.
//   board  -> viewer      JPEG frames split into <=1400-byte CHUNK packets, plus one STATS
//                         packet (JSON) per second.

#include <Arduino.h>
#include <WiFi.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include "esp_video_init.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"
#include "linux/videodev2.h"
#include "driver/jpeg_encode.h"
#include "driver/ppa.h"
#include "lwip/sockets.h"
#include <IMX219_P4.h>
#include <wifi_secrets.h>
#include "protocol.h"
#include "cradle.h"

static const uint32_t SENSOR_W = 820, SENSOR_H = 616;  // x4 binned full array
static const uint32_t OUT_W = 640, OUT_H = 480;
static const float    SCALE = 13.0f / 16.0f;            // PPA scales in 1/16 steps
static const uint32_t CLIENT_TIMEOUT_MS = 3000;
static const uint8_t  DEFAULT_QUALITY = 60;
static const int      NUM_BUFS = 2;

static int cam_fd = -1;
static void  *cam_buf[NUM_BUFS];
static size_t cam_len[NUM_BUFS];
static uint32_t src_w = 0, src_h = 0, blk_w = 0, blk_h = 0, blk_x = 0, blk_y = 0;

static ppa_client_handle_t ppa = nullptr;
static uint8_t *scaled = nullptr;   // 640x480 RGB565, JPEG-input aligned
static size_t   scaled_size = 0;
static jpeg_encoder_handle_t jpeg = nullptr;
static uint8_t *jpeg_buf = nullptr;
static size_t   jpeg_buf_size = 0;

static int sock = -1;
static sockaddr_in client = {};
static bool     have_client = false;
static uint32_t last_hello_ms = 0;
static uint8_t  quality = DEFAULT_QUALITY;
static uint32_t frame_id = 0;

// per-second statistics
static uint32_t st_frames = 0, st_bytes = 0, st_send_fail = 0, st_cap_ms = 0, st_ppa_ms = 0,
                st_enc_ms = 0, st_tx_ms = 0, st_t0 = 0;

// Nothing here halts the firmware: the drop-off controller must keep running even when the
// camera or Wi-Fi is broken. Camera health is reported as fault E11 through cameraOk().
static bool camera_up = false;
static volatile uint32_t last_frame_ms = 0;

bool cameraOk() { return camera_up && millis() - last_frame_ms < 2000; }

// Same layout as the IMX219 driver's register list entries (address, byte; 0xffff ends).
typedef struct {
  uint16_t reg;
  uint8_t  val;
} reg_t;

// Sensor mode 0 (1640x1232 @30) with the readout changed to x4 binning of the full array.
// The driver writes whatever register list format->regs points to.
static bool setBinnedSensorMode() {
  static struct v4l2_sensor_format_enum base = {};
  base.index = 0;
  if (ioctl(cam_fd, VIDIOC_ENUM_SENSOR_FMT, &base) != 0) return false;
  static reg_t regs[24];
  int n = 0;
  auto w16 = [&](uint16_t reg, uint16_t v) {
    regs[n++] = {reg, (uint8_t)(v >> 8)};
    regs[n++] = {(uint16_t)(reg + 1), (uint8_t)v};
  };
  w16(0x0164, 0);         // X_ADD_STA
  w16(0x0166, 3279);      // X_ADD_END
  w16(0x0168, 0);         // Y_ADD_STA
  w16(0x016a, 2463);      // Y_ADD_END
  w16(0x016c, SENSOR_W);  // X_OUTPUT_SIZE
  w16(0x016e, SENSOR_H);  // Y_OUTPUT_SIZE
  w16(0x0174, 0x0202);    // BINNING_MODE_H/V = x4
  regs[n++] = {0xffff, 0};
  static esp_cam_sensor_format_t f;
  f = base.format;
  f.name = "x4 binned 820x616";
  f.width = SENSOR_W;
  f.height = SENSOR_H;
  f.regs = regs;
  f.regs_size = n;
  return ioctl(cam_fd, VIDIOC_S_SENSOR_FMT, &f) == 0;
}

static bool initCamera() {
  esp_video_init_csi_config_t csi = {};
  csi.sccb_config.init_sccb = true;
  csi.sccb_config.i2c_config.port = 0;
  csi.sccb_config.i2c_config.scl_pin = GPIO_NUM_8;
  csi.sccb_config.i2c_config.sda_pin = GPIO_NUM_7;
  csi.sccb_config.freq = 100000;
  csi.reset_pin = GPIO_NUM_NC;
  csi.pwdn_pin = GPIO_NUM_NC;
  esp_video_init_config_t cfg = {};
  cfg.csi = &csi;
  if (esp_video_init(&cfg) != ESP_OK) return false;
  cam_fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
  if (cam_fd < 0) return false;
  if (!setBinnedSensorMode()) return false;

  struct v4l2_format fmt = {};
  fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  ioctl(cam_fd, VIDIOC_G_FMT, &fmt);
  fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
  if (ioctl(cam_fd, VIDIOC_S_FMT, &fmt) != 0) return false;
  ioctl(cam_fd, VIDIOC_G_FMT, &fmt);
  src_w = fmt.fmt.pix.width;
  src_h = fmt.fmt.pix.height;

  struct v4l2_requestbuffers req = {};
  req.count = NUM_BUFS;
  req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  req.memory = V4L2_MEMORY_MMAP;
  if (ioctl(cam_fd, VIDIOC_REQBUFS, &req) != 0) return false;
  for (int i = 0; i < NUM_BUFS; i++) {
    struct v4l2_buffer b = {};
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = i;
    if (ioctl(cam_fd, VIDIOC_QUERYBUF, &b) != 0) return false;
    cam_len[i] = b.length;
    cam_buf[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, cam_fd, b.m.offset);
    if (!cam_buf[i] || ioctl(cam_fd, VIDIOC_QBUF, &b) != 0) return false;
  }
  return true;
}

static bool startCamera() {
  int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  imx219p4_reserve_psram();
  int r = ioctl(cam_fd, VIDIOC_STREAMON, &type);
  imx219p4_release_psram();
  return r == 0;
}

// Everything that lives in PSRAM must be allocated before imx219p4_reserve_psram().
static bool initCodecs() {
  ppa_client_config_t pcfg = {};
  pcfg.oper_type = PPA_OPERATION_SRM;
  pcfg.max_pending_trans_num = 1;
  if (ppa_register_client(&pcfg, &ppa) != ESP_OK) return false;

  jpeg_encode_memory_alloc_cfg_t in_cfg = {};
  in_cfg.buffer_direction = JPEG_ENC_ALLOC_INPUT_BUFFER;
  scaled = (uint8_t *)jpeg_alloc_encoder_mem(OUT_W * OUT_H * 2, &in_cfg, &scaled_size);
  if (!scaled) return false;

  jpeg_encode_engine_cfg_t ecfg = {};
  ecfg.timeout_ms = 1000;
  if (jpeg_new_encoder_engine(&ecfg, &jpeg) != ESP_OK) return false;
  jpeg_encode_memory_alloc_cfg_t out_cfg = {};
  out_cfg.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER;
  jpeg_buf = (uint8_t *)jpeg_alloc_encoder_mem(OUT_W * OUT_H, &out_cfg, &jpeg_buf_size);
  return jpeg_buf != nullptr;
}

static bool initSocket() {
  sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock < 0) return false;
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(SC_BOARD_PORT);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(sock, (sockaddr *)&addr, sizeof(addr)) < 0) return false;
  int flags = fcntl(sock, F_GETFL, 0);
  fcntl(sock, F_SETFL, flags | O_NONBLOCK);
  return true;
}

static void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // power save adds 100+ ms latency and kills throughput
  WiFi.setAutoReconnect(true);
  Serial.printf("Connecting to '%s'", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Wi-Fi: not connected yet, continuing (auto-reconnect is on)");
    return;
  }
  Serial.printf("Wi-Fi OK ip=%s rssi=%d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
}

static void pollHello() {
  uint8_t buf[64];
  sockaddr_in from;
  socklen_t fl = sizeof(from);
  while (true) {
    int n = recvfrom(sock, buf, sizeof(buf), 0, (sockaddr *)&from, &fl);
    if (n <= 0) break;
    if (n < (int)sizeof(sc_hello_t)) continue;
    const sc_hello_t *h = (const sc_hello_t *)buf;
    if (h->magic != SC_MAGIC || h->version != SC_VERSION || h->type != SC_TYPE_HELLO) continue;
    if (!have_client || from.sin_addr.s_addr != client.sin_addr.s_addr || from.sin_port != client.sin_port) {
      Serial.printf("viewer %s:%u connected\n", inet_ntoa(from.sin_addr), ntohs(from.sin_port));
    }
    client = from;
    have_client = true;
    last_hello_ms = millis();
    if (h->quality >= 5 && h->quality <= 95) quality = h->quality;
  }
  if (have_client && millis() - last_hello_ms > CLIENT_TIMEOUT_MS) {
    Serial.println("viewer timed out");
    have_client = false;
  }
}

static bool sendPacket(const void *data, size_t len) {
  for (int tries = 0; tries < 20; tries++) {
    int r = sendto(sock, data, len, 0, (sockaddr *)&client, sizeof(client));
    if (r == (int)len) return true;
    if (errno != ENOMEM && errno != EAGAIN && errno != EWOULDBLOCK) return false;
    delay(1);  // lwIP / esp_hosted TX queue full: let it drain
  }
  return false;
}

static void sendFrame(const uint8_t *jpg, uint32_t len) {
  static uint8_t pkt[sizeof(sc_chunk_hdr_t) + SC_CHUNK_PAYLOAD];
  sc_chunk_hdr_t *hdr = (sc_chunk_hdr_t *)pkt;
  uint16_t count = (len + SC_CHUNK_PAYLOAD - 1) / SC_CHUNK_PAYLOAD;
  hdr->magic = SC_MAGIC;
  hdr->version = SC_VERSION;
  hdr->type = SC_TYPE_CHUNK;
  hdr->frame_id = frame_id;
  hdr->chunk_count = count;
  hdr->frame_len = len;
  for (uint16_t i = 0; i < count; i++) {
    uint32_t off = (uint32_t)i * SC_CHUNK_PAYLOAD;
    uint32_t n = min<uint32_t>(SC_CHUNK_PAYLOAD, len - off);
    hdr->chunk_idx = i;
    memcpy(pkt + sizeof(sc_chunk_hdr_t), jpg + off, n);
    if (!sendPacket(pkt, sizeof(sc_chunk_hdr_t) + n)) {
      st_send_fail++;
      return;  // rest of the frame is useless to the viewer
    }
  }
}

static void sendStats() {
  uint32_t dt = millis() - st_t0;
  if (dt < 1000) return;
  if (have_client) {
    static uint8_t pkt[sizeof(sc_hdr_t) + 256];
    sc_hdr_t *hdr = (sc_hdr_t *)pkt;
    hdr->magic = SC_MAGIC;
    hdr->version = SC_VERSION;
    hdr->type = SC_TYPE_STATS;
    uint32_t f = st_frames ? st_frames : 1;
    int n = snprintf((char *)pkt + sizeof(sc_hdr_t), 256,
                     "{\"fps\":%.1f,\"kbps\":%lu,\"frame_kb\":%.1f,\"w\":%lu,\"h\":%lu,\"quality\":%u,"
                     "\"rssi\":%d,\"send_fail\":%lu,\"cap_ms\":%lu,\"ppa_ms\":%lu,\"enc_ms\":%lu,\"tx_ms\":%lu,"
                     "\"uptime_s\":%lu}",
                     st_frames * 1000.0f / dt, (unsigned long)(st_bytes * 8 / dt),
                     st_bytes / 1024.0f / f, (unsigned long)OUT_W, (unsigned long)OUT_H, quality,
                     WiFi.RSSI(), (unsigned long)st_send_fail, (unsigned long)(st_cap_ms / f),
                     (unsigned long)(st_ppa_ms / f), (unsigned long)(st_enc_ms / f),
                     (unsigned long)(st_tx_ms / f), (unsigned long)(millis() / 1000));
    sendPacket(pkt, sizeof(sc_hdr_t) + n);
    Serial.println((char *)pkt + sizeof(sc_hdr_t));
  }
  st_frames = st_bytes = st_send_fail = st_cap_ms = st_ppa_ms = st_enc_ms = st_tx_ms = 0;
  st_t0 = millis();
}

void setup() {
  Serial.begin(115200);
  for (uint32_t t = millis(); !Serial && millis() - t < 5000;) delay(10);  // wait for monitor
  delay(200);
  Serial.println("\n=== SmartCradle ===");

  // Camera first: imx219p4_reserve_psram() briefly takes ALL free PSRAM, which would starve
  // the esp_hosted / lwIP tasks if Wi-Fi were already running.
  if (!initCamera()) Serial.println("ERROR: camera init failed (E11), continuing without video");
  else if (!initCodecs()) Serial.println("ERROR: PPA / JPEG init failed (E11), continuing without video");
  else if (!startCamera()) Serial.println("ERROR: camera stream start failed (E11), continuing without video");
  else camera_up = true;

  // Centre crop whose scaled size is exactly OUT_W x OUT_H.
  blk_w = min<uint32_t>(src_w, (uint32_t)ceilf(OUT_W / SCALE));
  blk_h = min<uint32_t>(src_h, (uint32_t)ceilf(OUT_H / SCALE));
  blk_x = (src_w - blk_w) / 2;
  blk_y = (src_h - blk_h) / 2;
  Serial.printf("sensor %lux%lu -> crop %lux%lu @(%lu,%lu) -> %lux%lu\n", src_w, src_h, blk_w, blk_h,
                blk_x, blk_y, OUT_W, OUT_H);

  sdBegin();          // SD (SDMMC slot 0) before Wi-Fi brings up esp_hosted on slot 1
  tempBegin();
  speakerBegin();
  settingsBegin();
  logBegin();
  outputsBegin();
  controllerBegin();  // the safety logic runs before (and without) Wi-Fi

  connectWiFi();
  configTzTime("IST-5:30", "pool.ntp.org");  // log timestamps and cycle folder names; works once Wi-Fi is up
  if (!initSocket()) Serial.println("ERROR: UDP socket failed, no live view");
  httpBegin();
  Serial.printf("listening on udp/%u, waiting for viewer\n", SC_BOARD_PORT);
  st_t0 = millis();
}

void loop() {
  if (!camera_up) {
    delay(100);
    return;
  }
  pollHello();
  sendStats();

  // Dequeue every frame even when idle so the ISP pipeline (AE/AWB) keeps running.
  uint32_t t0 = millis();
  struct v4l2_buffer b = {};
  b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  b.memory = V4L2_MEMORY_MMAP;
  if (ioctl(cam_fd, VIDIOC_DQBUF, &b) != 0) return;
  last_frame_ms = millis();
  uint32_t t1 = millis();

  if (!have_client) {
    ioctl(cam_fd, VIDIOC_QBUF, &b);
    static uint32_t last_beat = 0;
    if (millis() - last_beat > 5000) {
      last_beat = millis();
      Serial.printf("idle: waiting for viewer on %s:%u (rssi %d)\n", WiFi.localIP().toString().c_str(),
                    SC_BOARD_PORT, WiFi.RSSI());
    }
    return;
  }

  ppa_srm_oper_config_t op = {};
  op.in.buffer = cam_buf[b.index];
  op.in.pic_w = src_w;
  op.in.pic_h = src_h;
  op.in.block_w = blk_w;
  op.in.block_h = blk_h;
  op.in.block_offset_x = blk_x;
  op.in.block_offset_y = blk_y;
  op.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
  op.out.buffer = scaled;
  op.out.buffer_size = scaled_size;
  op.out.pic_w = OUT_W;
  op.out.pic_h = OUT_H;
  op.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
  op.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
  op.scale_x = SCALE;
  op.scale_y = SCALE;
  op.mode = PPA_TRANS_MODE_BLOCKING;
  esp_err_t err = ppa_do_scale_rotate_mirror(ppa, &op);
  ioctl(cam_fd, VIDIOC_QBUF, &b);  // camera buffer is free again once scaled
  if (err != ESP_OK) {
    Serial.printf("PPA failed: %s\n", esp_err_to_name(err));
    delay(200);
    return;
  }
  uint32_t t2 = millis();

  jpeg_encode_cfg_t ecfg = {};
  ecfg.width = OUT_W;
  ecfg.height = OUT_H;
  ecfg.src_type = JPEG_ENCODE_IN_FORMAT_RGB565;
  ecfg.sub_sample = JPEG_DOWN_SAMPLING_YUV420;
  ecfg.image_quality = quality;
  uint32_t jlen = 0;
  err = jpeg_encoder_process(jpeg, &ecfg, scaled, OUT_W * OUT_H * 2, jpeg_buf, jpeg_buf_size, &jlen);
  if (err != ESP_OK) {
    Serial.printf("JPEG failed: %s\n", esp_err_to_name(err));
    delay(200);
    return;
  }
  uint32_t t3 = millis();

  sendFrame(jpeg_buf, jlen);
  uint32_t t4 = millis();
  frame_id++;

  st_frames++;
  st_bytes += jlen;
  st_cap_ms += t1 - t0;
  st_ppa_ms += t2 - t1;
  st_enc_ms += t3 - t2;
  st_tx_ms += t4 - t3;
}
