// Workaround for arduino-esp32 4.0.0: the precompiled esp_cam_sensor library uses
// STATIC_STORE detect mode, and its built-in detect table does not list the bundled
// third-party IMX219 driver (mushbraindave/esp_cam_sensor_imx). esp_video_init() therefore
// never probes the IMX219, even though the driver is linked in (-u imx219_detect).
//
// esp_cam_sensor_detect_get_array() is the only public symbol in the library's
// esp_cam_sensor_detect.c.obj, so defining it here makes the linker use this version
// and skip the stock object entirely. We only list the sensor actually fitted.

#include "esp_cam_sensor_detect.h"

extern esp_cam_sensor_device_t *__esp_cam_sensor_detect_fn_imx219_detect_ESP_CAM_SENSOR_MIPI_CSI(void *config);

#define IMX219_SCCB_ADDR 0x10

static esp_cam_sensor_device_t *s_sensor;

// Remember the detected device so sketches can reach it (imx219p4_sensor()).
static esp_cam_sensor_device_t *detect_and_keep(void *config)
{
    s_sensor = __esp_cam_sensor_detect_fn_imx219_detect_ESP_CAM_SENSOR_MIPI_CSI(config);
    return s_sensor;
}

void *imx219p4_sensor(void)
{
    return s_sensor;
}

static esp_cam_sensor_detect_fn_t s_detect_fns[] = {
    {
        .detect = detect_and_keep,
        .port = ESP_CAM_SENSOR_MIPI_CSI,
        .sccb_addr = IMX219_SCCB_ADDR,
    },
};

void esp_cam_sensor_detect_get_array(esp_cam_sensor_detect_fn_t **array_start_ptr,
                                     esp_cam_sensor_detect_fn_t **array_end_ptr)
{
    *array_start_ptr = &s_detect_fns[0];
    *array_end_ptr = &s_detect_fns[sizeof(s_detect_fns) / sizeof(s_detect_fns[0])];
}
