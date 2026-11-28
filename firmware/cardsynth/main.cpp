// CardSynth Phase 1 — audio core test: continuous sine via the render
// task, with CPU load + underrun telemetry on the display.
//
// Keys:
//   SPACE  toggle test tone / silence
//   f      cycle tone freq 220 / 440 / 1000 Hz
//   1..5   volume 24 / 48 / 96 / 160 / 255 (test chirp)

#include <M5Unified.h>
#include <M5Cardputer.h>
#include "audio_core.h"

using namespace cardsynth;

static bool speaker_ok = false;

static void apply_volume(uint8_t v) {
  M5.Speaker.setVolume(v);
  M5.Display.printf("[vol %u]", v);
  M5.Speaker.tone(440, 100);
}

void setup() {
  auto cfg = M5.config();
  cfg.internal_spk = true;
  cfg.internal_mic = false;
  M5.begin(cfg);
  M5Cardputer.begin(cfg, true);

  M5.Display.setRotation(0);
  M5.Display.setTextScroll(true);
  M5.Display.setTextSize(1);
  M5.Display.fillScreen(TFT_BLACK);

  M5.Display.setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  M5.Display.println("== CardSynth Phase 1: audio core ==");
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);

  speaker_ok = M5.Speaker.isEnabled();
  if (!speaker_ok) {
    M5.Display.setTextColor(TFT_RED, TFT_BLACK);
    M5.Display.println("Speaker DISABLED");
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  } else {
    M5.Speaker.setVolume(48);
    bool ok = audio_core_start();
    M5.Display.printf("audio core: %s (440Hz sine)\n", ok ? "started" : "FAILED");
    if (ok) M5.Speaker.tone(880, 80);
  }

  M5.Display.println("SPACE tone  | f freq | 1-5 vol");
  M5.Display.println();
}

static void draw_stats() {
  const AudioStats &st = audio_core_stats();
  M5.Display.fillRect(0, M5.Display.height() - 10, M5.Display.width(), 10, TFT_BLACK);
  M5.Display.setCursor(0, M5.Display.height() - 10);
  M5.Display.setTextColor(st.underruns ? TFT_ORANGE : TFT_GREEN, TFT_BLACK);
  M5.Display.printf("load %.1f%% max %.1f%% underrun %u %s",
                    st.load_pct, st.load_pct_max, st.underruns,
                    audio_core_running() ? "RUN" : "STOP");
}

void loop() {
  M5.update();
  M5Cardputer.update();

  if (M5Cardputer.Keyboard.isPressed()) {
    auto st = M5Cardputer.Keyboard.keysState();
    for (auto c : st.word) {
      if (c == ' ') {
        audio_core_set_running(!audio_core_running());
        M5.Display.println();
        M5.Display.println(audio_core_running() ? "[tone ON]" : "[tone OFF]");
      }
      if (c == 'f') {
        static float freqs[3] = { 220, 440, 1000 };
        static int i = 1;
        i = (i + 1) % 3;
        audio_core_set_freq(freqs[i]);
        M5.Display.printf("[freq %.0fHz]", freqs[i]);
      }
      static const uint8_t vols[5] = { 24, 48, 96, 160, 255 };
      for (int i = 0; i < 5; i++) {
        if (c == '1' + i) apply_volume(vols[i]);
      }
    }
  }

  static uint32_t last = 0;
  if (millis() - last > 250) {
    last = millis();
    draw_stats();
  }

  delay(10);
}
