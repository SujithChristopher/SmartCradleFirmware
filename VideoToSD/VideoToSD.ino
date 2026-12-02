// FireBeetle 2 ESP32-P4 + IMX219 -> H.264 (hardware) -> MP4 on SD card.
//
// Pipeline: IMX219 1632x1232@30 (MIPI-CSI) -> ISP (AWB/AE, YUV420) -> H.264 HW encoder
//           -> clip buffer in PSRAM -> /VID_####.mp4 on the SD card.
//
// The clip is buffered in PSRAM and written after recording, so SD-card write stalls can
// never drop frames. The stream keeps running between clips so exposure / white balance
// are already settled when a recording starts.
//
// Start a recording: automatically once at boot, then press the BOOT button or send 'r'
// over the serial monitor (115200). The LED is on while recording.

#include <Arduino.h>
#include <SD_MMC.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_video_init.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"
#include "linux/videodev2.h"
#include "esp_h264_enc_single_hw.h"
extern "C" {
#include "esp_h264_alloc.h"  // header lacks its own extern "C" guard
}

#include <IMX219_P4.h>  // IMX219 detect + ISP tuning + CSI start fix (libraries/IMX219_P4)
#include "mp4_writer.h"

// ---- Settings -------------------------------------------------------------------------------
static const uint32_t CLIP_SECONDS   = 10;
static const uint32_t VIDEO_FPS      = 30;
static const uint32_t VIDEO_BITRATE  = 4000000;  // 4 Mbit/s -> ~5 MB per 10 s clip
static const uint8_t  VIDEO_QP_MIN   = 20;
static const uint8_t  VIDEO_QP_MAX   = 45;
static const uint32_t SETTLE_MS      = 3000;     // AE/AWB settle time after stream start
static const size_t   CLIP_BUF_BYTES = 12 * 1024 * 1024;
static const size_t   ENC_OUT_BYTES  = 512 * 1024;
static const int      CAPTURE_BUFS   = 3;
static const uint32_t MAX_FRAMES     = (CLIP_SECONDS + 3) * VIDEO_FPS;

// Camera SCCB (I2C) on the FireBeetle 2 ESP32-P4 CSI connector
#define CAM_SCCB_PORT 0
#define CAM_SCCB_SCL  8
#define CAM_SCCB_SDA  7
#define BOOT_BUTTON   35

// ---- State ----------------------------------------------------------------------------------
static int cam_fd = -1;
static uint8_t *cap_buf[CAPTURE_BUFS];
static uint32_t frame_w, frame_h;
static size_t frame_bytes;

static esp_h264_enc_handle_t enc;
static uint8_t *enc_out;
static uint32_t enc_out_size;

static uint8_t *clip;
static size_t clip_len;
static Mp4Frame frames[MAX_FRAMES];
static uint32_t n_frames, n_failed;

static bool recording;
static bool record_requested = true;  // record once at boot
static uint32_t stream_start_ms;
static uint64_t rec_start_us;

static void fail(const char *msg) {
  Serial.printf("ERROR: %s\n", msg);
  pinMode(LED_BUILTIN, OUTPUT);
  while (true) {
    digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN));
    delay(100);
  }
}

// Picks the first sensor mode whose size is a whole number of 16x16 macroblocks
// (the H.264 encoder takes its line stride from the width; 1640 wide would shear).
static bool selectMacroblockAlignedMode() {
  for (uint32_t i = 0; i < 16; i++) {
    struct v4l2_sensor_format_enum e = {};
    e.index = i;
    if (ioctl(cam_fd, VIDIOC_ENUM_SENSOR_FMT, &e) != 0) break;
    Serial.printf("  sensor mode %lu: %s\n", (unsigned long)i, e.format.name);
    if (e.format.width % 16 == 0 && e.format.height % 16 == 0 && e.format.width <= 1920) {
      if (ioctl(cam_fd, VIDIOC_S_SENSOR_FMT, &e.format) != 0) return false;
      Serial.printf("  -> using %s\n", e.format.name);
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

  // YUV420 from the ISP is exactly the packed O_UYY_E_VYY layout the H.264 core takes.
  struct v4l2_format fmt = {};
  fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  if (ioctl(cam_fd, VIDIOC_G_FMT, &fmt) != 0) fail("G_FMT");
  fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420;
  if (ioctl(cam_fd, VIDIOC_S_FMT, &fmt) != 0) fail("S_FMT YUV420");
  if (ioctl(cam_fd, VIDIOC_G_FMT, &fmt) != 0) fail("G_FMT");
  frame_w = fmt.fmt.pix.width;
  frame_h = fmt.fmt.pix.height;
  if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUV420) fail("ISP did not accept YUV420");
  if (frame_w % 16 || frame_h % 16) fail("frame size not macroblock aligned");
  frame_bytes = (size_t)frame_w * frame_h * 3 / 2;
  Serial.printf("Camera: %lux%lu YUV420\n", (unsigned long)frame_w, (unsigned long)frame_h);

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
  clip = (uint8_t *)heap_caps_malloc(CLIP_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!clip) fail("no PSRAM for clip buffer");
  // Encoder output is written by DMA: needs a cache-aligned buffer.
  enc_out = (uint8_t *)esp_h264_aligned_calloc(16, 1, ENC_OUT_BYTES, &enc_out_size, ESP_H264_MEM_SPIRAM);
  if (!enc_out) fail("no memory for encoder output");

  esp_h264_enc_cfg_hw_t cfg = {};
  cfg.pic_type = ESP_H264_RAW_FMT_O_UYY_E_VYY;
  cfg.gop = VIDEO_FPS;  // one IDR per second
  cfg.fps = VIDEO_FPS;
  cfg.res.width = frame_w;
  cfg.res.height = frame_h;
  cfg.rc.bitrate = VIDEO_BITRATE;
  cfg.rc.qp_min = VIDEO_QP_MIN;
  cfg.rc.qp_max = VIDEO_QP_MAX;
  if (esp_h264_enc_hw_new(&cfg, &enc) != ESP_H264_ERR_OK) fail("esp_h264_enc_hw_new");
  if (esp_h264_enc_open(enc) != ESP_H264_ERR_OK) fail("esp_h264_enc_open");
  Serial.printf("H.264: %lux%lu @ %lu fps, %lu bit/s\n", (unsigned long)frame_w, (unsigned long)frame_h,
                (unsigned long)VIDEO_FPS, (unsigned long)VIDEO_BITRATE);
}

static void startStream() {
  int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  imx219p4_reserve_psram();  // all PSRAM buffers exist; force CSI ctlr into internal RAM
  int r = ioctl(cam_fd, VIDIOC_STREAMON, &type);
  imx219p4_release_psram();
  if (r != 0) fail("STREAMON");
  stream_start_ms = millis();
}

static uint32_t nextClipIndex() {
  char path[40];
  struct stat st;
  for (uint32_t i = 1; i < 10000; i++) {
    snprintf(path, sizeof(path), "/sdcard/VID_%04lu.mp4", (unsigned long)i);
    if (stat(path, &st) != 0) return i;
  }
  return 9999;
}

static void finishRecording(const char *reason) {
  recording = false;
  digitalWrite(LED_BUILTIN, LOW);
  if (n_frames == 0) {
    Serial.println("Recording produced no frames");
    return;
  }
  uint64_t span_us = frames[n_frames - 1].t_us - frames[0].t_us;
  float fps = span_us ? (n_frames - 1) * 1e6f / span_us : 0;
  Serial.printf("Recorded %lu frames (%lu failed) in %.2f s = %.1f fps, %u KB, stop: %s\n",
                (unsigned long)n_frames, (unsigned long)n_failed, span_us / 1e6f, fps,
                (unsigned)(clip_len / 1024), reason);

  char path[40];
  snprintf(path, sizeof(path), "/sdcard/VID_%04lu.mp4", (unsigned long)nextClipIndex());
  uint32_t t0 = millis();
  size_t bytes = mp4_write_h264(path, clip, frames, n_frames, frame_w, frame_h);
  if (bytes) {
    Serial.printf("Saved %s (%u KB, write %lu ms)\n", path + 7, (unsigned)(bytes / 1024),
                  (unsigned long)(millis() - t0));
  }
  Serial.println("Press BOOT or send 'r' to record another clip.");
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  pinMode(LED_BUILTIN, OUTPUT);
  pinMode(BOOT_BUTTON, INPUT_PULLUP);
  Serial.println("\n=== IMX219 -> H.264 -> MP4 ===");

  if (!SD_MMC.begin()) fail("SD card mount failed (FAT32 card inserted?)");
  Serial.printf("SD card: %llu MB free\n", (SD_MMC.totalBytes() - SD_MMC.usedBytes()) / (1024 * 1024));

  initCamera();
  initEncoder();
  startStream();
  Serial.printf("Ready. First clip starts after %lu ms settle.\n", (unsigned long)SETTLE_MS);
}

void loop() {
  if (Serial.available()) {
    int c = Serial.read();
    if (c == 'r' || c == 'R') record_requested = true;
  }
  if (digitalRead(BOOT_BUTTON) == LOW) record_requested = true;

  struct v4l2_buffer b = {};
  b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  b.memory = V4L2_MEMORY_MMAP;
  if (ioctl(cam_fd, VIDIOC_DQBUF, &b) != 0) {
    if (recording) finishRecording("capture stalled");
    delay(10);
    return;
  }
  uint64_t now_us = esp_timer_get_time();

  if (!recording && record_requested && millis() - stream_start_ms >= SETTLE_MS) {
    record_requested = false;
    recording = true;
    clip_len = 0;
    n_frames = n_failed = 0;
    rec_start_us = now_us;
    digitalWrite(LED_BUILTIN, HIGH);
    Serial.printf("RECORDING %lu s...\n", (unsigned long)CLIP_SECONDS);
  }

  if (recording) {
    esp_h264_enc_in_frame_t in = {};
    in.raw_data.buffer = cap_buf[b.index];
    in.raw_data.len = frame_bytes;
    in.pts = (uint32_t)((now_us - rec_start_us) / 1000);
    esp_h264_enc_out_frame_t out = {};
    out.raw_data.buffer = enc_out;
    out.raw_data.len = enc_out_size;
    esp_h264_err_t err = esp_h264_enc_process(enc, &in, &out);
    ioctl(cam_fd, VIDIOC_QBUF, &b);  // encoder is done reading this frame

    if (err != ESP_H264_ERR_OK) {
      n_failed++;
    } else {
      memcpy(clip + clip_len, enc_out, out.length);
      frames[n_frames].offset = clip_len;
      frames[n_frames].len = out.length;
      frames[n_frames].t_us = now_us;
      frames[n_frames].idr = (out.frame_type == ESP_H264_FRAME_TYPE_IDR);
      clip_len += out.length;
      n_frames++;
    }

    if (now_us - rec_start_us >= (uint64_t)CLIP_SECONDS * 1000000) {
      finishRecording("time");
    } else if (n_frames >= MAX_FRAMES) {
      finishRecording("frame table full");
    } else if (clip_len + enc_out_size > CLIP_BUF_BYTES) {
      finishRecording("clip buffer full");
    }
  } else {
    ioctl(cam_fd, VIDIOC_QBUF, &b);
  }
}
