#pragma once
// IMX219 on ESP32-P4 with arduino-esp32 4.0.0.
//
// Including this header links in two overrides (see the .c files in this folder):
//   imx219_detect_fix.c  - adds the IMX219 to esp_cam_sensor's auto-detect table
//   imx219_ipa_config.c  - ISP tuning (AWB / AE / gamma / CCM) for the IMX219
// and provides a helper for the MIPI-CSI start-up allocation problem below.

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// The MIPI-CSI driver allocates its controller struct with MALLOC_CAP_DEFAULT, which on this
// build can land in PSRAM, but the DMA driver requires it in internal RAM, so stream start
// fails with "user context not in internal RAM". Call imx219p4_reserve_psram() right before
// starting the stream (STREAMON / startCapture) and imx219p4_release_psram() right after.
// Allocate all your own PSRAM buffers BEFORE reserving.
void imx219p4_reserve_psram(void);
void imx219p4_release_psram(void);

// The detected sensor (esp_cam_sensor_device_t *), or NULL before esp_video init. Use with
// esp_cam_sensor_ioctl(), e.g. ESP_CAM_SENSOR_IOC_G_REG to read registers.
void *imx219p4_sensor(void);

#ifdef __cplusplus
}
#endif
