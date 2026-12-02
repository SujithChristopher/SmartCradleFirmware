#include "IMX219_P4.h"
#include "esp_heap_caps.h"

#define MAX_BLOCKS 64

static void *s_reserved[MAX_BLOCKS];
static int s_count;

void imx219p4_reserve_psram(void)
{
    while (s_count < MAX_BLOCKS) {
        size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
        if (largest < 64) {
            break;
        }
        void *p = heap_caps_malloc(largest, MALLOC_CAP_SPIRAM);
        if (!p) {
            break;
        }
        s_reserved[s_count++] = p;
    }
}

void imx219p4_release_psram(void)
{
    while (s_count > 0) {
        heap_caps_free(s_reserved[--s_count]);
    }
}
