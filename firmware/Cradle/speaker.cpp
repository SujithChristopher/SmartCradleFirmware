// Speaker on GPIO4 (SmartElex digital speaker module, 8002-type amp) driven by LEDC square
// waves. A player task on core 0 plays melodies/tones so HTTP requests return immediately.
// Volume = PWM duty: the fundamental of a duty-D square wave scales with sin(pi*D), so
// D = asin(v)/pi gives a roughly linear volume; 50% duty is full volume.
#include "cradle.h"
#include <math.h>

static const int SPK_PIN = 4;

struct Note { uint16_t hz; uint16_t ms; };  // hz 0 = rest

// Note frequencies (Hz)
enum : uint16_t {
  N_A4 = 440, N_B4 = 494, N_C5 = 523, N_D5 = 587, N_E5 = 659, N_F5 = 698, N_FS5 = 740, N_G5 = 784, N_A5 = 880,
  N_C6 = 1047, N_E6 = 1319, N_G6 = 1568,
};

static const Note TWINKLE[] = {
  {N_C5,400},{N_C5,400},{N_G5,400},{N_G5,400},{N_A5,400},{N_A5,400},{N_G5,800},
  {N_F5,400},{N_F5,400},{N_E5,400},{N_E5,400},{N_D5,400},{N_D5,400},{N_C5,800},
  {N_G5,400},{N_G5,400},{N_F5,400},{N_F5,400},{N_E5,400},{N_E5,400},{N_D5,800},
  {N_G5,400},{N_G5,400},{N_F5,400},{N_F5,400},{N_E5,400},{N_E5,400},{N_D5,800},
  {N_C5,400},{N_C5,400},{N_G5,400},{N_G5,400},{N_A5,400},{N_A5,400},{N_G5,800},
  {N_F5,400},{N_F5,400},{N_E5,400},{N_E5,400},{N_D5,400},{N_D5,400},{N_C5,1000},
};
static const Note BRAHMS[] = {
  {N_B4,300},{N_B4,300},{N_D5,1000},{N_B4,300},{N_B4,300},{N_D5,1000},
  {N_B4,300},{N_D5,300},{N_G5,600},{N_FS5,600},{N_E5,600},{N_E5,600},{N_D5,1000},
  {N_A4,300},{N_B4,300},{N_C5,600},{N_A4,600},{N_A4,300},{N_B4,300},{N_C5,1000},
  {N_A4,300},{N_C5,300},{N_FS5,300},{N_E5,300},{N_D5,600},{N_FS5,600},{N_G5,1400},
};
static const Note CHIME[] = { {N_E6,250},{N_C6,500},{0,150},{N_G6,200},{N_E6,600} };
static const Note BEEP[]  = { {2000,150},{0,100},{2000,150} };

struct Melody { const char *name; const Note *notes; int count; };
#define MEL(n, a) { n, a, (int)(sizeof(a) / sizeof(a[0])) }
static const Melody MELODIES[] = {
  MEL("twinkle", TWINKLE), MEL("brahms", BRAHMS), MEL("chime", CHIME), MEL("beep", BEEP),
};
static const int N_MELODIES = sizeof(MELODIES) / sizeof(MELODIES[0]);

struct Cmd { int melody; uint32_t hz; uint32_t ms; bool repeat; };  // melody -1 = tone

static QueueHandle_t s_queue;
static volatile bool s_abort = false;
static volatile int  s_volume = 80;
static volatile const char *s_playing = "";

static void out(uint32_t hz) {
  if (hz == 0 || s_volume <= 0) {
    ledcWrite(SPK_PIN, 0);
    return;
  }
  ledcWriteTone(SPK_PIN, hz);  // sets 10-bit resolution, 50% duty
  float v = s_volume / 100.0f;
  uint32_t duty = (uint32_t)(asinf(v) / (float)M_PI * 1024.0f + 0.5f);
  ledcWrite(SPK_PIN, duty < 1 ? 1 : duty);
}

// Waits ms, returning false early if a new command arrived.
static bool wait(uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 10) {
    if (s_abort) return false;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  return !s_abort;
}

static void playerTask(void *) {
  Cmd c;
  while (true) {
    if (xQueueReceive(s_queue, &c, portMAX_DELAY) != pdTRUE) continue;
    s_abort = false;
    if (c.melody < 0) {
      s_playing = "tone";
      out(c.hz);
      wait(c.ms);
    } else {
      const Melody &m = MELODIES[c.melody];
      s_playing = m.name;
      bool go = true;
      do {
        for (int i = 0; go && i < m.count; i++) {
          out(m.notes[i].hz);
          go = wait(m.notes[i].ms);
          out(0);
          go = go && wait(40);  // articulation gap
        }
        go = go && (!c.repeat || wait(1500));
      } while (go && c.repeat);
    }
    out(0);
    s_playing = "";
  }
}

void speakerBegin() {
  ledcAttach(SPK_PIN, 1000, 10);
  ledcWrite(SPK_PIN, 0);
  s_queue = xQueueCreate(1, sizeof(Cmd));
  xTaskCreatePinnedToCore(playerTask, "speaker", 3072, nullptr, 3, nullptr, 0);
}

static void submit(const Cmd &c) {
  s_abort = true;  // stop whatever is playing
  xQueueOverwrite(s_queue, &c);
}

int speakerMelodyCount() { return N_MELODIES; }
const char *speakerMelodyName(int i) { return (i >= 0 && i < N_MELODIES) ? MELODIES[i].name : ""; }

bool speakerPlayMelody(const char *name, bool repeat) {
  for (int i = 0; i < N_MELODIES; i++) {
    if (strcmp(name, MELODIES[i].name) == 0) {
      submit({i, 0, 0, repeat});
      return true;
    }
  }
  return false;
}

bool speakerPlayTone(uint32_t hz, uint32_t ms) {
  if (hz < 50 || hz > 10000 || ms == 0 || ms > 10000) return false;
  submit({-1, hz, ms, false});
  return true;
}

void speakerStop() { s_abort = true; }
void speakerSetVolume(int p) { s_volume = constrain(p, 0, 100); }
int speakerVolume() { return s_volume; }
const char *speakerNowPlaying() { return (const char *)s_playing; }
