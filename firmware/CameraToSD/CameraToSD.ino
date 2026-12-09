// FireBeetle 2 ESP32-P4 + IMX219 (MIPI-CSI) -> JPEG -> SD card.
//
// Camera: Espressif esp_video stack (ESP_Video library), IMX219 driver bundled in core 4.0.0.
// JPEG:   ESP32-P4 hardware JPEG encoder (esp_driver_jpeg).
// SD:     SD_MMC slot 0 (GPIO39-44, LDO power handled by the board variant).
//
// Captures one photo every CAPTURE_INTERVAL_MS and saves /IMG_0001.jpg, /IMG_0002.jpg, ...

#include <Arduino.h>
#include <ESP_Video.h>
#include <SD_MMC.h>
#include "driver/jpeg_encode.h"
#include <IMX219_P4.h>  // IMX219 detect + ISP tuning + CSI start fix (libraries/IMX219_P4)

#define CAM_SCCB_I2C_PORT   0
#define CAM_SCCB_SCL_PIN    8
#define CAM_SCCB_SDA_PIN    7

static const uint32_t CAPTURE_INTERVAL_MS = 5000;
static const int      WARMUP_FRAMES       = 30;   // let auto-exposure / white balance settle
static const uint32_t JPEG_QUALITY        = 85;

ESPVideoClass video;
ESPVideoCaptureDevClass capture_dev;

static jpeg_encoder_handle_t jpeg_enc = nullptr;
static uint8_t *jpeg_buf = nullptr;
static size_t   jpeg_buf_size = 0;
static uint32_t photo_index = 0;
static bool     ready = false;

static void fail(const char *msg) {
  Serial.printf("ERROR: %s\n", msg);
  // fast blink forever so the failure is visible without a serial monitor
  pinMode(LED_BUILTIN, OUTPUT);
  while (true) {
    digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN));
    delay(100);
  }
}

static uint32_t nextFreeIndex() {
  char path[32];
  for (uint32_t i = 1; i < 100000; i++) {
    snprintf(path, sizeof(path), "/IMG_%04lu.jpg", (unsigned long)i);
    if (!SD_MMC.exists(path)) return i;
  }
  return 100000;
}

static bool initSD() {
  if (!SD_MMC.begin()) {
    Serial.println("SD 4-bit mount failed, retrying in 1-bit mode");
    SD_MMC.end();
    if (!SD_MMC.begin("/sdcard", true)) return false;
  }
  if (SD_MMC.cardType() == CARD_NONE) return false;
  Serial.printf("SD card: %llu MB total, %llu MB used\n",
                SD_MMC.totalBytes() / (1024 * 1024), SD_MMC.usedBytes() / (1024 * 1024));
  return true;
}

#define STEP(expr, name)                                  \
  do {                                                    \
    if (!(expr)) {                                        \
      Serial.printf("camera step FAILED: %s\n", name);    \
      return false;                                       \
    }                                                     \
    Serial.printf("camera step ok: %s\n", name);          \
  } while (0)

static bool initCamera() {
  ESPVideoCamConfigClass cam_config;
  STEP(cam_config.begin(CAM_SCCB_I2C_PORT, CAM_SCCB_SCL_PIN, CAM_SCCB_SDA_PIN), "SCCB config");

  ESPVideoCSIConfigClass csi_config;
  STEP(csi_config.begin(cam_config), "CSI config");
  STEP(video.begin(csi_config), "esp_video init / sensor detect");
  STEP(capture_dev.begin(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, 2), "open /dev/video0");
  STEP(capture_dev.setFormat(ESP_VIDEO_FORMAT_RGB565), "set RGB565");
  // Frame buffers are allocated; force the CSI controller struct into internal RAM.
  imx219p4_reserve_psram();
  bool started = capture_dev.startCapture();
  imx219p4_release_psram();
  Serial.printf("internal RAM free: %u bytes, PSRAM free: %u bytes\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  STEP(started, "start capture");
  return true;
}

static bool initJpeg(size_t max_out) {
  jpeg_encode_engine_cfg_t eng_cfg = {};
  eng_cfg.timeout_ms = 2000;
  if (jpeg_new_encoder_engine(&eng_cfg, &jpeg_enc) != ESP_OK) return false;

  jpeg_encode_memory_alloc_cfg_t mem_cfg = {};
  mem_cfg.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER;
  jpeg_buf = (uint8_t *)jpeg_alloc_encoder_mem(max_out, &mem_cfg, &jpeg_buf_size);
  return jpeg_buf != nullptr;
}

void setup() {
  Serial.begin(115200);
  delay(1500);  // give USB CDC time to enumerate so early logs are visible
  pinMode(LED_BUILTIN, OUTPUT);
  Serial.println("\n=== IMX219 -> SD capture ===");

  if (!initCamera()) fail("camera init failed");
  Serial.println("Camera init OK");
  if (!initSD()) fail("SD card mount failed (card inserted? FAT32/exFAT formatted?)");

  // Grab one frame to learn the resolution, then size the JPEG output buffer.
  ESPVideoBufferClass probe = capture_dev.captureBuffer();
  if (!probe.valid()) fail("first frame capture failed");
  uint32_t w = probe.getWidth(), h = probe.getHeight();
  Serial.printf("Camera detected: %lux%lu %s, frame %lu bytes\n",
                (unsigned long)w, (unsigned long)h, probe.formatName(), (unsigned long)probe.size());

  if (!initJpeg(w * h)) fail("JPEG encoder init failed");

  photo_index = nextFreeIndex();
  Serial.printf("Next photo: IMG_%04lu.jpg\n", (unsigned long)photo_index);
  ready = true;
}

void loop() {
  if (!ready) return;

  // Discard warm-up frames so exposure has converged.
  for (int i = 0; i < WARMUP_FRAMES; i++) {
    ESPVideoBufferClass skip = capture_dev.captureBuffer();
  }

  ESPVideoBufferClass frame = capture_dev.captureBuffer();
  if (!frame.valid()) {
    Serial.println("capture failed");
    delay(500);
    return;
  }

  // Average R/G/B over a sparse sample grid: a quick colour-balance check over serial.
  {
    const uint16_t *px = (const uint16_t *)frame.data();
    uint32_t w = frame.getWidth(), h = frame.getHeight();
    uint64_t sr = 0, sg = 0, sb = 0, n = 0;
    for (uint32_t y = 0; y < h; y += 16) {
      for (uint32_t x = 0; x < w; x += 16) {
        uint16_t p = px[y * w + x];
        sr += ((p >> 11) & 0x1F) * 255 / 31;
        sg += ((p >> 5) & 0x3F) * 255 / 63;
        sb += (p & 0x1F) * 255 / 31;
        n++;
      }
    }
    Serial.printf("avg R=%u G=%u B=%u\n", (unsigned)(sr / n), (unsigned)(sg / n), (unsigned)(sb / n));
  }

  jpeg_encode_cfg_t enc_cfg = {};
  enc_cfg.width = frame.getWidth();
  enc_cfg.height = frame.getHeight();
  enc_cfg.src_type = JPEG_ENCODE_IN_FORMAT_RGB565;
  enc_cfg.sub_sample = JPEG_DOWN_SAMPLING_YUV420;
  enc_cfg.image_quality = JPEG_QUALITY;

  uint32_t jpeg_len = 0;
  uint32_t t0 = millis();
  esp_err_t err = jpeg_encoder_process(jpeg_enc, &enc_cfg, frame.data(), frame.size(),
                                       jpeg_buf, jpeg_buf_size, &jpeg_len);
  if (err != ESP_OK) {
    Serial.printf("JPEG encode failed: %s\n", esp_err_to_name(err));
    delay(500);
    return;
  }
  uint32_t t_enc = millis() - t0;

  char path[32];
  snprintf(path, sizeof(path), "/IMG_%04lu.jpg", (unsigned long)photo_index);
  File f = SD_MMC.open(path, FILE_WRITE);
  if (!f) {
    Serial.printf("cannot open %s for writing\n", path);
    delay(1000);
    return;
  }
  size_t written = f.write(jpeg_buf, jpeg_len);
  f.close();

  if (written == jpeg_len) {
    Serial.printf("Saved %s (%lu bytes, encode %lu ms)\n", path, (unsigned long)jpeg_len, (unsigned long)t_enc);
    photo_index++;
    digitalWrite(LED_BUILTIN, HIGH);
    delay(100);
    digitalWrite(LED_BUILTIN, LOW);
  } else {
    Serial.printf("short write on %s: %u/%lu\n", path, (unsigned)written, (unsigned long)jpeg_len);
  }

  delay(CAPTURE_INTERVAL_MS);
}
