// microSD on SDMMC slot 0 (board variant pins), mounted at /sdcard. FAT32 only.
#include "cradle.h"
#include <SD_MMC.h>

static bool s_mounted = false;
static uint32_t s_last_try = 0;

static bool tryMount() {
  s_last_try = millis();
  s_mounted = SD_MMC.begin();
  return s_mounted;
}

void sdBegin() {
  if (tryMount()) {
    Serial.printf("SD OK: %.1f MB used of %.1f MB\n", SD_MMC.usedBytes() / 1048576.0,
                  SD_MMC.totalBytes() / 1048576.0);
  } else {
    Serial.println("SD: no card / mount failed (will retry on request)");
  }
}

bool sdMounted() { return s_mounted; }

bool sdEnsureMounted() {
  if (s_mounted) {
    if (SD_MMC.cardType() != CARD_NONE) return true;
    SD_MMC.end();
    s_mounted = false;
  }
  if (millis() - s_last_try < 3000) return false;  // mount attempts are slow; don't hammer
  return tryMount();
}
