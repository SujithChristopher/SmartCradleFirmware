// Speaker on GPIO4 (SmartElex digital speaker module, 8002-type amp) driven by LEDC square
// waves. A player task on core 0 plays melodies/tones so HTTP requests return immediately.
// Volume = PWM duty: the fundamental of a duty-D square wave scales with sin(pi*D), so
// D = asin(v)/pi gives a roughly linear volume; 50% duty is full volume.
// Voice prompts (voice_clips.cpp, 16 kHz mu-law) go out on the same pin through I2S in PDM TX
// *DAC line mode*: the pin is handed from LEDC to I2S for the clip and back afterwards.
#include "cradle.h"
#include "voice_clips.h"
#include <driver/i2s_pdm.h>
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

struct Cmd { int melody; uint32_t hz; uint32_t ms; bool repeat; };  // melody -1 = tone, <= -2 = voice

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

static int16_t ulaw(uint8_t u) {  // G.711 mu-law decode
  u = ~u;
  int t = ((u & 0x0F) << 3) + 0x84;
  t <<= (u & 0x70) >> 4;
  return (u & 0x80) ? (0x84 - t) : (t - 0x84);
}

// Plays one clip. Settings found on the bench: the Arduino ESP_I2S library only offers PDM
// codec line mode (noise on a plain amplifier input), the DAC-mode clock default needs a faster
// source than XTAL ("sample rate is too large"), and the APLL took the USB port down with it,
// so: DAC mode, Fpdm = 128 * 16 kHz, bclk_div 8 (MCLK 16.4 MHz) from the default XTAL.
static void playVoice(const VoiceClip &c) {
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  cc.auto_clear = true;  // silence, not a buzz, if the buffer runs empty
  i2s_pdm_tx_config_t pc = {
    .clk_cfg = I2S_PDM_TX_CLK_DAC_DEFAULT_CONFIG(16000),
    .slot_cfg = I2S_PDM_TX_SLOT_DAC_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
    .gpio_cfg = { .clk = GPIO_NUM_NC, .dout = (gpio_num_t)SPK_PIN, .invert_flags = { .clk_inv = false } },
  };
  pc.clk_cfg.up_sample_fs = 480;
  pc.clk_cfg.bclk_div = 8;
  i2s_chan_handle_t tx = nullptr;
  ledcDetach(SPK_PIN);
  esp_err_t err = i2s_new_channel(&cc, &tx, nullptr);
  if (err == ESP_OK) err = i2s_channel_init_pdm_tx_mode(tx, &pc);
  if (err == ESP_OK) err = i2s_channel_enable(tx);
  if (err == ESP_OK) {
    static int16_t buf[512];  // only this task plays
    for (size_t i = 0; i < c.len && !s_abort;) {
      size_t n = 0;
      const int vol = s_volume >= 80 ? 100 : s_volume * 100 / 80;  // voice at full level from the default 80 up
      for (; n < 512 && i < c.len; n++, i++) buf[n] = (int16_t)((int32_t)ulaw(c.data[i]) * vol / 100);
      size_t written;
      i2s_channel_write(tx, buf, n * sizeof(int16_t), &written, pdMS_TO_TICKS(1000));
    }
    // Let the DMA buffers drain (auto_clear sends silence afterwards).
    if (!s_abort) vTaskDelay(pdMS_TO_TICKS(150));
    i2s_channel_disable(tx);
  } else {
    Serial.printf("speaker: voice %s failed: %s\n", c.name, esp_err_to_name(err));
  }
  if (tx) i2s_del_channel(tx);
  ledcAttach(SPK_PIN, 1000, 10);
  ledcWrite(SPK_PIN, 0);
}

static void playerTask(void *) {
  Cmd c;
  while (true) {
    if (xQueueReceive(s_queue, &c, portMAX_DELAY) != pdTRUE) continue;
    s_abort = false;
    if (c.melody <= -2) {
      const VoiceClip &v = kVoiceClips[-2 - c.melody];
      s_playing = v.name;
      playVoice(v);
    } else if (c.melody < 0) {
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

bool speakerPlayVoice(const char *name) {
  for (size_t i = 0; i < kVoiceClipCount; i++) {
    if (strcmp(name, kVoiceClips[i].name) == 0) {
      submit({-2 - (int)i, 0, 0, false});
      return true;
    }
  }
  return false;
}

void speakerSay(cradle::Voice v) {
  const size_t i = (size_t)v - 1;  // Voice::None = 0, then the clips in voice_clips order
  if (v != cradle::Voice::None && i < kVoiceClipCount) submit({-2 - (int)i, 0, 0, false});
}

int speakerVoiceCount() { return (int)kVoiceClipCount; }
const char *speakerVoiceName(int i) { return (i >= 0 && i < (int)kVoiceClipCount) ? kVoiceClips[i].name : ""; }

void speakerStop() { s_abort = true; }
void speakerSetVolume(int p) { s_volume = constrain(p, 0, 100); }
int speakerVolume() { return s_volume; }
const char *speakerNowPlaying() { return (const char *)s_playing; }
