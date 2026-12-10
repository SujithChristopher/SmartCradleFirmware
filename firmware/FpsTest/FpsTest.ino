// Measures raw camera frame rate for each IMX219 sensor mode (capture only: no encode, no SD).
// Also checks whether the ISP will output 1280x720 directly.

#include <Arduino.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "esp_video_init.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"
#include "linux/videodev2.h"

#include <IMX219_P4.h>

// Same layout as the IMX219 driver's imx219_reginfo_t (address, byte; 0xffff ends the list).
typedef struct {
  uint16_t reg;
  uint8_t val;
} reg_t;

static const int BUFS = 2;
static const uint32_t WARMUP_MS = 1000;
static const uint32_t MEASURE_MS = 3000;
static int fd = -1;

static bool streamAndMeasure(uint32_t pixfmt, uint32_t want_w, uint32_t want_h, const char *label) {
  const int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  struct v4l2_format fmt = {};
  fmt.type = type;
  ioctl(fd, VIDIOC_G_FMT, &fmt);
  fmt.fmt.pix.pixelformat = pixfmt;
  if (want_w) {
    fmt.fmt.pix.width = want_w;
    fmt.fmt.pix.height = want_h;
  }
  if (ioctl(fd, VIDIOC_S_FMT, &fmt) != 0) {
    Serial.printf("  %-28s S_FMT rejected\n", label);
    return false;
  }
  ioctl(fd, VIDIOC_G_FMT, &fmt);
  uint32_t w = fmt.fmt.pix.width, h = fmt.fmt.pix.height;
  if (want_w && (w != want_w || h != want_h)) {
    Serial.printf("  %-28s asked %lux%lu, ISP gives %lux%lu\n", label, (unsigned long)want_w,
                  (unsigned long)want_h, (unsigned long)w, (unsigned long)h);
  }

  struct v4l2_requestbuffers req = {};
  req.count = BUFS;
  req.type = type;
  req.memory = V4L2_MEMORY_MMAP;
  if (ioctl(fd, VIDIOC_REQBUFS, &req) != 0) {
    Serial.printf("  %-28s REQBUFS failed (out of PSRAM?)\n", label);
    return false;
  }
  void *maps[BUFS];
  size_t lens[BUFS];
  for (int i = 0; i < BUFS; i++) {
    struct v4l2_buffer b = {};
    b.type = type;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = i;
    ioctl(fd, VIDIOC_QUERYBUF, &b);
    lens[i] = b.length;
    maps[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
    ioctl(fd, VIDIOC_QBUF, &b);
  }

  imx219p4_reserve_psram();
  int r = ioctl(fd, VIDIOC_STREAMON, &type);
  imx219p4_release_psram();
  bool ok = (r == 0);
  if (!ok) {
    Serial.printf("  %-28s STREAMON failed\n", label);
  } else {
    uint32_t frames = 0, errors = 0;
    uint64_t t_start = 0, t_last = 0;
    uint32_t begin = millis();
    while (millis() - begin < WARMUP_MS + MEASURE_MS) {
      struct v4l2_buffer b = {};
      b.type = type;
      b.memory = V4L2_MEMORY_MMAP;
      if (ioctl(fd, VIDIOC_DQBUF, &b) != 0) {
        errors++;
        continue;
      }
      uint64_t now = esp_timer_get_time();
      ioctl(fd, VIDIOC_QBUF, &b);
      if (millis() - begin < WARMUP_MS) continue;
      if (frames == 0) t_start = now;
      t_last = now;
      frames++;
    }
    float fps = (frames > 1) ? (frames - 1) * 1e6f / (float)(t_last - t_start) : 0;
    Serial.printf("  %-28s %4lux%-4lu  %6.2f fps  (%lu frames, %lu errors)\n", label, (unsigned long)w,
                  (unsigned long)h, fps, (unsigned long)frames, (unsigned long)errors);
    ioctl(fd, VIDIOC_STREAMOFF, &type);
  }

  for (int i = 0; i < BUFS; i++) munmap(maps[i], lens[i]);
  req.count = 0;
  ioctl(fd, VIDIOC_REQBUFS, &req);
  return ok;
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("\n=== IMX219 frame-rate test (capture only) ===");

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
  if (esp_video_init(&cfg) != ESP_OK) {
    Serial.println("esp_video_init failed");
    return;
  }
  fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
  if (fd < 0) {
    Serial.println("open failed");
    return;
  }

  // Custom 640x480 mode: centre 1280x960 crop of the array, 2x2 binned. The driver writes
  // whatever register list format->regs points to, so no driver change is needed.
  // Frame rate = 1 / (VTS lines * 18.904 us/line); sweep VTS to find the ceiling.
  struct v4l2_sensor_format_enum base = {};
  base.index = 0;  // 1640x1232 mode: template for port, MIPI rate, ISP info
  if (ioctl(fd, VIDIOC_ENUM_SENSOR_FMT, &base) != 0) {
    Serial.println("ENUM_SENSOR_FMT failed");
    return;
  }

  const uint16_t vts_list[] = {1763, 1050, 700, 525, 500, 490};
  for (uint16_t vts : vts_list) {
    static reg_t regs[32];
    int n = 0;
    auto w16 = [&](uint16_t reg, uint16_t v) {
      regs[n++] = {reg, (uint8_t)(v >> 8)};
      regs[n++] = {(uint16_t)(reg + 1), (uint8_t)v};
    };
    w16(0x0164, 1000);  // X_ADD_STA  (multiple of 4 keeps Bayer RGGB)
    w16(0x0166, 2279);  // X_ADD_END  -> 1280 wide
    w16(0x0168, 752);   // Y_ADD_STA
    w16(0x016a, 1711);  // Y_ADD_END  -> 960 tall
    w16(0x016c, 640);   // X_OUTPUT_SIZE
    w16(0x016e, 480);   // Y_OUTPUT_SIZE
    w16(0x0174, 0x0101);  // 2x2 binning
    w16(0x0160, vts);   // frame length (VTS)
    regs[n++] = {0xffff, 0};  // end marker

    // The struct has a const member, so copy it bytewise rather than by assignment.
    alignas(esp_cam_sensor_isp_info_t) static uint8_t isp_raw[sizeof(esp_cam_sensor_isp_info_t)];
    memcpy(isp_raw, base.format.isp_info, sizeof(isp_raw));
    esp_cam_sensor_isp_info_t &isp = *reinterpret_cast<esp_cam_sensor_isp_info_t *>(isp_raw);
    isp.isp_v1_info.vts = vts;  // keeps the driver's exposure ceiling consistent

    static esp_cam_sensor_format_t f;
    f = base.format;
    f.name = "custom 640x480";
    f.width = 640;
    f.height = 480;
    f.regs = regs;
    f.regs_size = n;
    f.fps = (uint8_t)min(255.0f, 1e9f / (vts * 18904.0f));
    f.isp_info = &isp;

    char label[40];
    snprintf(label, sizeof(label), "VTS %u (theory %.1f fps)", vts, 1e9f / (vts * 18904.0f));
    Serial.printf("\n640x480, VTS=%u\n", vts);
    if (ioctl(fd, VIDIOC_S_SENSOR_FMT, &f) != 0) {
      Serial.println("  S_SENSOR_FMT failed");
      continue;
    }
    streamAndMeasure(V4L2_PIX_FMT_YUV420, 0, 0, label);
  }
  Serial.println("\nDone.");
}

void loop() { delay(1000); }
