// CardSynth Phase 2 — playable keyboard synth.
//
// Keyboard-as-piano (default octave C4 = 60):
//   whites: Z X C V B N M , . /   -> C D E F G A B C D E
//   sharps: S D   G H J   L ;     -> C# D# F# G# A# C# D#
//   RIGHT arrow = octave +1, LEFT arrow = octave -1
//   o  cycle oscillator: square / saw / pulse
//   t  cycle glide: 0 / 20 / 50 / 100 / 200 ms  (glide Time; G is the F# note key)
//   SPACE  master mute toggle (voices keep running)
//   1..5   volume 24 / 48 / 96 / 160 / 255

#include <M5Unified.h>
#include <M5Cardputer.h>
#include <Preferences.h>
#include "audio_core.h"
#include "synth_engine.h"
#include "diag.h"

#include <Arduino.h>

using namespace cardsynth;

namespace cardsynth {
volatile uint32_t diag_loop_ms = 0;
volatile uint8_t  diag_loop_phase = LP_NONE;
volatile uint32_t diag_render_ms = 0;
volatile uint8_t  diag_render_phase = RP_NONE;
volatile uint32_t diag_kbd_isr = 0;
volatile uint32_t diag_kbd_ev = 0;
volatile uint32_t diag_kbd_storm = 0;
}

static inline void phase(LoopPhase p) {
  diag_loop_phase = p;
  diag_loop_ms = (uint32_t)(esp_timer_get_time() / 1000ULL);
}

// piano mapping: character -> semitone offset from current octave root
struct KeyMap { char ch; int8_t semitone; };
static const KeyMap kKeyMap[] = {
  { 'z', 0 },  { 'x', 2 },  { 'c', 4 },  { 'v', 5 },  { 'b', 7 },
  { 'n', 9 },  { 'm', 11 }, { ',', 12 }, { '.', 14 }, { '/', 16 },
  { 's', 1 },  { 'd', 3 },  { 'g', 6 },  { 'h', 8 },  { 'j', 10 },
  { 'l', 13 }, { ';', 15 },
};
static constexpr int kKeyMapCount = sizeof(kKeyMap) / sizeof(kKeyMap[0]);

static int s_octave = 60;              // root MIDI note of the lowest white key
static bool s_held[128] = {};
static bool speaker_ok = false;
static bool mute = false;

// keyboard ISR-storm detection: a healthy INT edge rate is a few dozen
// per burst; an oscillating/stuck INT line produces hundreds per few ms
// and starves the CPU. On a sustained storm the TCA8418 is fully re-init'd.
static uint32_t s_last_kbd_isr = 0;
static int s_storm_passes = 0;

static const char *note_name(uint8_t m) {
  static const char *names[12] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
  static char buf[8];
  snprintf(buf, sizeof(buf), "%s%d", names[m % 12], m / 12 - 1);
  return buf;
}

static void apply_volume(uint8_t v) {
  M5.Speaker.setVolume(v);
  M5.Display.printf("[vol %u]", v);
}

void setup() {
  Serial.begin(115200);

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
  M5.Display.println("== CardSynth Phase 2: synth engine ==");
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);

  // replay a watchdog dump saved before the previous reboot, then clear it
  {
    Preferences prefs;
    prefs.begin("diag", true);
    String d = prefs.getString("dump", "");
    prefs.end();
    if (d.length() > 0) {
      Serial.print("[prev-WDT-dump]\n");
      Serial.print(d);
      M5.Display.setTextColor(TFT_RED, TFT_BLACK);
      M5.Display.print("[prev WDT]\n");
      M5.Display.print(d);
      M5.Display.println();
      M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
      Preferences w;
      w.begin("diag", false);
      w.remove("dump");
      w.end();
    }
  }

  speaker_ok = M5.Speaker.isEnabled();
  synth_init();
  if (speaker_ok) {
    M5.Speaker.setVolume(48);
    bool ok = audio_core_start();
    M5.Display.printf("audio core: %s\n", ok ? "started" : "FAILED");
  }
  M5.Display.println("Play: ZXCVB.. / SDGHJ.. (piano)");
  M5.Display.println("o=osc t=glide arrows=octave");
  M5.Display.println("SPACE=mute  1-5=volume");
  M5.Display.println();
}

static void handle_keys() {
  // ISR-storm watch: compare INT edge count against the previous pass
  uint32_t isr = 0, ev = 0, pass = 0;
  M5Cardputer.Keyboard.readerStats(isr, ev, pass);
  diag_kbd_isr = isr;
  diag_kbd_ev = ev;
  uint32_t edge_rate = isr - s_last_kbd_isr;
  s_last_kbd_isr = isr;
  if (edge_rate > 50) {
    if (++s_storm_passes >= 3) {
      s_storm_passes = 0;
      diag_kbd_storm++;
      Serial.printf("[kbd] ISR STORM (rate %u), recovering TCA8418\n", (unsigned)edge_rate);
      M5Cardputer.Keyboard.recover();
      memset(s_held, 0, sizeof(s_held));
      synth_all_notes_off();
      s_last_kbd_isr = 0;
      Serial.println("[kbd] recovery done");
    }
  } else {
    s_storm_passes = 0;
  }

  if (!M5Cardputer.Keyboard.isChange()) return;
  // piano keys: press/release edge detection per character
  for (int i = 0; i < kKeyMapCount; i++) {
    char ch = kKeyMap[i].ch;
    bool pressed = M5Cardputer.Keyboard.isKeyPressed(ch);
    if (pressed && !s_held[(uint8_t)ch]) {
      s_held[(uint8_t)ch] = true;
      synth_note_on((uint8_t)(s_octave + kKeyMap[i].semitone));
    } else if (!pressed && s_held[(uint8_t)ch]) {
      s_held[(uint8_t)ch] = false;
      synth_note_off((uint8_t)(s_octave + kKeyMap[i].semitone));
    }
  }

  auto st = M5Cardputer.Keyboard.keysState();

  // panic recovery: ESC kills every sounding voice and clears held keys
  if (st.esc) {
    synth_all_notes_off();
    memset(s_held, 0, sizeof(s_held));
    M5.Display.printf("[ALL NOTES OFF]");
    Serial.println("[esc] all notes off");
  }

  // octave shift via arrow keys (fn+arrow or dedicated arrows)
  if (st.right) { s_octave += 12; if (s_octave > 84) s_octave = 84; M5.Display.printf("[oct %s]", note_name((uint8_t)s_octave)); }
  if (st.left)  { s_octave -= 12; if (s_octave < 24) s_octave = 24; M5.Display.printf("[oct %s]", note_name((uint8_t)s_octave)); }

  for (auto c : st.word) {
    if (c == 'o') {
      int t = ((int)synth_osc() + 1) % 3;
      synth_set_osc((OscType)t);
      static const char *names[3] = { "square", "saw", "pulse" };
      M5.Display.printf("[osc %s]", names[t]);
    }
    if (c == 't') {
      static const float glides[5] = { 0, 20, 50, 100, 200 };
      float cur = synth_glide_ms();
      int next = 0;
      for (int i = 0; i < 4; i++) if (cur == glides[i]) next = i + 1;
      synth_set_glide_ms(glides[next]);
      M5.Display.printf("[glide %.0fms]", glides[next]);
    }
    if (c == ' ') {
      mute = !mute;
      audio_core_set_running(!mute);
      M5.Display.printf("[master %s]", mute ? "MUTE" : "ON");
    }
    if (c == '1') apply_volume(24);
    if (c == '2') apply_volume(48);
    if (c == '3') apply_volume(96);
    if (c == '4') apply_volume(160);
    if (c == '5') apply_volume(255);
  }
}

static void draw_status() {
  const AudioStats &st = audio_core_stats();

  // parameter line
  M5.Display.fillRect(0, 40, M5.Display.width(), 20, TFT_BLACK);
  M5.Display.setCursor(0, 40);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  static const char *osc_names[3] = { "square", "saw   ", "pulse " };
  M5.Display.printf("osc %s glide %3.0fms oct %s",
                    osc_names[(int)synth_osc()], synth_glide_ms(),
                    note_name((uint8_t)s_octave));

  // playing voices
  M5.Display.fillRect(0, 52, M5.Display.width(), 12, TFT_BLACK);
  M5.Display.setCursor(0, 52);
  M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
  uint8_t notes[16];
  uint8_t n = synth_playing_notes(notes, 16);
  M5.Display.printf("voices %d: ", n);
  for (int i = 0; i < n; i++) M5.Display.printf("%s ", note_name(notes[i]));

  // audio telemetry
  M5.Display.fillRect(0, M5.Display.height() - 10, M5.Display.width(), 10, TFT_BLACK);
  M5.Display.setCursor(0, M5.Display.height() - 10);
  M5.Display.setTextColor(st.underruns ? TFT_ORANGE : TFT_WHITE, TFT_BLACK);
  M5.Display.printf("load %.1f%% max %.1f%% underrun %u %s storm %u",
                    st.load_pct, st.load_pct_max, st.underruns, mute ? "MUTE" : "RUN",
                    (unsigned)diag_kbd_storm);
}

void loop() {
  phase(LP_NONE);

  // loop stall instrumentation: never expect > ~50 ms here
  static uint32_t last_iter = 0;
  static uint32_t max_gap = 0;
  uint32_t now = millis();
  uint32_t gap = now - last_iter;
  if (last_iter && gap > max_gap) {
    max_gap = gap;
    if (gap > 150) Serial.printf("[ui] loop gap %u ms\n", gap);
  }
  last_iter = now;

  static uint32_t last_hb = 0;
  if (now - last_hb > 5000) {
    last_hb = now;
    const AudioStats &s = audio_core_stats();
    uint32_t isr = 0, ev = 0, pass = 0;
    M5Cardputer.Keyboard.readerStats(isr, ev, pass);
    bool tca_ok = M5.In_I2C.scanID(0x34);   // TCA8418 keyboard controller
    bool es_ok  = M5.In_I2C.scanID(0x18);   // ES8311 codec
    Serial.printf("[hb] t=%lu voices=%d underrun=%u ui_gap=%u kbd isr=%u ev=%u pass=%u i2c tca=%d es=%d\n",
                  (unsigned long)now, synth_active_voices(), s.underruns, (unsigned)max_gap,
                  (unsigned)isr, (unsigned)ev, (unsigned)pass, (int)tca_ok, (int)es_ok);
  }

  static uint32_t last_kbd = 0;
  phase(LP_M5_UPDATE);
  M5.update();
  // throttle keyboard I2C scanning: the ADV's TCA8418 shares the internal
  // I2C bus with the ES8311 codec; heavy mashing used to produce ~60-77 ms
  // loop gaps and eventual wedges. 5 ms poll rate is plenty musical.
  if (now - last_kbd >= 5) {
    last_kbd = now;
    phase(LP_KBD_UPDATE);
    M5Cardputer.update();
  } else {
    diag_loop_phase = LP_KEYS;   // skip markers below, reuse last state
  }
  phase(LP_KEYS);
  handle_keys();

  phase(LP_DRAW);
  static uint32_t last = 0;
  if (millis() - last > 200) {
    last = millis();
    draw_status();
  }

  phase(LP_DELAY);
  delay(2);
}
