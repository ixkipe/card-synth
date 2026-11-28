// ============================================================
// CardSynth Phase 0 — bring-up test sketch (implementation)
// ============================================================
// Verifies on hardware:
//   1. Display rendering
//   2. Keyboard scanning (shows pressed keys live)
//   3. Board auto-detection (must report CardputerADV)
//   4. Speaker output (press SPACE for a 440 Hz beep)
//
// 3.5 mm jack test: press 'j' to start a continuous 220 Hz tone,
//   'k' to stop it. Plug headphones/speaker into the jack and compare
//   level + noise against the internal speaker.
//
// Build: Arduino-ESP32 core 3.3.13, board "M5Cardputer"
// (M5Unified auto-detects the ADV variant at runtime),
// M5Unified 0.3.0 + M5GFX 0.3.0 + M5Cardputer 1.2.0.
// ============================================================

#include <M5Unified.h>
#include <M5Cardputer.h>

static bool jack_tone_running = false;
static bool speaker_ok = false;

static const char *board_name(m5::board_t b) {
  switch (b) {
    case m5::board_t::board_M5Cardputer:    return "M5Cardputer";
    case m5::board_t::board_M5CardputerADV: return "M5CardputerADV";
    default:                                return "UNKNOWN";
  }
}

void setup() {
  auto cfg = M5.config();
  cfg.internal_spk = true;
  cfg.internal_mic = false;
  M5.begin(cfg);
  M5Cardputer.begin(cfg, true);

  M5.Display.setRotation(1);
  M5.Display.setTextScroll(true);
  M5.Display.setTextSize(1);
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  M5.Display.println("== CardSynth Phase 0 bring-up ==");
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);

  // --- 1. Display test: color bars ---
  uint16_t cols[] = { TFT_RED, TFT_GREEN, TFT_BLUE, TFT_YELLOW, TFT_CYAN, TFT_MAGENTA, TFT_WHITE, TFT_ORANGE };
  int bar_w = M5.Display.width() / 8;
  for (int i = 0; i < 8; i++) {
    M5.Display.fillRect(i * bar_w, M5.Display.height() - 16, bar_w, 16, cols[i]);
  }
  M5.Display.printf("Display OK  %dx%d\n", M5.Display.width(), M5.Display.height());

  // --- 2. Board detection ---
  m5::board_t b = M5.getBoard();
  bool adv = (b == m5::board_t::board_M5CardputerADV);
  M5.Display.setTextColor(adv ? TFT_GREEN : TFT_RED, TFT_BLACK);
  M5.Display.printf("Board: %s %s\n", board_name(b), adv ? "(expected)" : "<< NOT ADV? >>");
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);

  // --- 3. Speaker check ---
  speaker_ok = M5.Speaker.isEnabled();
  M5.Display.printf("Speaker: %s\n", speaker_ok ? "enabled" : "DISABLED");
  if (speaker_ok) {
    M5.Speaker.setVolume(160);   // mid-high, not full blast
    M5.Speaker.tone(880, 120);   // short confirmation chirp
  }

  M5.Display.println();
  M5.Display.println("Type keys -> they appear here");
  M5.Display.println("SPACE -> 440Hz beep");
  M5.Display.println("j = jack tone ON, k = OFF");
}

void loop() {
  M5.update();
  M5Cardputer.update();

  if (M5Cardputer.Keyboard.isPressed()) {
    auto st = M5Cardputer.Keyboard.keysState();

    for (auto c : st.word) {
      M5.Display.print(c);
      if (c == ' ') {
        if (speaker_ok) M5.Speaker.tone(440, 200);
      }
      if (c == 'j' && speaker_ok) {
        jack_tone_running = true;
        M5.Speaker.tone(220, 0);   // 0 = continuous
        M5.Display.println();
        M5.Display.println("[jack tone ON]");
      }
      if (c == 'k' && speaker_ok) {
        jack_tone_running = false;
        M5.Speaker.stop();
        M5.Display.println();
        M5.Display.println("[jack tone OFF]");
      }
    }
    if (st.enter) M5.Display.println();
    if (st.backspace || st.del) M5.Display.print("<bs>");
    if (st.fn) M5.Display.print("[fn]");
  }

  delay(10);
}
