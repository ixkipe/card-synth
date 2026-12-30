// CardSynth Phase 3 — monophonic synth engine, piano input, PATCH page
// and the 16-step sequencer. One note at a time (last-note priority);
// the played key (or the per-pattern root) is the base the 3
// oscillators sit on, and each sequencer step walks their offsets.
//
// PLAY page (piano, default octave C4 = 60):
//   whites: Z X C V B N M   -> C D E F G A B
//   sharps: S D   G H J   L -> C# D# F# G# A# C#
//   D-pad (no fn needed): ';' up / '.' down / ',' left / '/' right
//     PLAY:  left/right = octave -1/+1
//     PATCH: up/down = offset -1/+1 st, left/right = -12/+12 st
//     SEQ:   up/down = step offset -1/+1 st, left/right = step cursor
//   (the ADV's fn+arrow arrows do the same thing)
//   o         PLAY/PATCH: cycle type of the selected oscillator
//             SEQ: cycle step scale 1/1 .. 1/16
//   q         toggle MIDI master (out): the sequencer's internal
//             tempo/transport drives the wire (auto-arms the device
//             role when nothing is armed; reset = serial mode)
//   i         enter USB-MIDI device mode: the Cardputer is a MIDI gadget
//             a master (RG-808 on the Anbernic / DAW) drives (reset =
//             serial mode)
//   t         cycle glide: 0 / 20 / 50 / 100 / 200 ms (PLAY/PATCH)
//   TAB       cycle page: PLAY -> SEQ -> PATCH -> PLAY
//   SPACE     PLAY: master mute / SEQ: run-stop
//   1..5      PLAY: volume 24 / 48 / 96 / 160 / 255
//   ESC       panic: all notes off (+ back to PLAY off-page)
// PATCH page:
//   1 / 2 / 3  select oscillator
//   up / down  offset -1 / +1 semitone (left / right: -12 / +12)
//   f          fine mode (header shows FIN): up/down = +-10 cents,
//              shift = +-1 cent (left/right disabled while fine)
//   o / t      oscillator type / glide (same as on the PLAY page)
// SEQ page:
//   SPACE / ENTER   run-stop (starts from step 1)
//   left / right    step cursor (1..16)
//   up / down       offset of the selected osc at the cursor step +-1
//   y / u           same offset -12 / +12
//   r               toggle rest (mute) at the cursor step: the step
//                   makes no sequencer sound (shown as ---)
//   f               toggle note gate: 100% (whole step, default) / 50%
//                   (half a step sound, half a step silence) - per pattern
//   a               toggle ALL-edit: one delta edits all 3 oscillators
//                   at the cursor step (header shows ALL)
//   shift + ,/.     pattern root +-1 octave (left/right = cursor)
//   1 / 2 / 3       select oscillator (whose offsets are shown/edited)
//   TAB / ESC       leave the page (ESC also panics)
// SONG page (chain of up to 32 patterns, played in slot order):
//   SPACE / ENTER   run-stop the song
//   1..8 / , .      select slot
//   ; / .           change the selected slot's pattern (-- = empty)
//   o               loop on/off (off = stop at the end of the chain)
//   w               save: all 50 patterns + patch/FX config + song -> NVS
//   e               export the song to a WAV on the card (name entry:
//                   alphanumeric, blank = song_<GUID>.wav, ESC cancels)
//   n               NEW PROJECT (yellow-! screen): erases all 50
//                   patterns + song + config from FLASH, resets to
//                   factory settings; the SD card is untouched.
//                   ENTER = erase, ` / esc = cancel
//   TAB / ESC       leave the page (ESC also panics)
// SD page (named file browser; patterns/*.json then songs/*.json):
//   up / down       move the cursor (wraps across both sections)
//   left / right    jump 8 files at a time (clamped at both ends)
//   ENTER           load: pattern -> current pattern (settings incl.);
//                   song bundle -> slots + chain (slot overwrite)
//   w               save the CURRENT pattern as patterns/<name>.json
//   s               save the CURRENT song chain as a self-contained
//                   songs/<name>.json bundle
//   u               USB drive mode: the card mounts on the PC
//                   (hardware reset returns to the synth)
//   TAB / ESC       leave the page (ESC also panics)
//   - / =           tempo -/+ 1 BPM (with shift: -/+ 10)
//   [ / ]           select pattern 1..10 (RAM slots; NVS in Phase 5)
//   w               save: all patterns + patch/FX config + song -> NVS
//   piano keys      set the pattern root (a held key overrides it live)
//   TAB / ESC       leave the page (ESC also panics)
// FX page:
//   o               cycle octaver: off / +1 (per-osc copies)
//   up / down       crusher bit depth +-1 (shift: +-4), 16 = clean
//   left / right    crusher sample-hold +-1 (shift: +-8)
//   l               cycle gate-LFO rate: off, 1/2, 1/4, 1/8, 1/16,
//                   1/4D, 1/8D (tempo-synced volume; dotted = 1.5 /
//                   0.75 beats per cycle)
//   k               gate-LFO wave: saw (0->1) / inverted (1->0)
//   j               gate-LFO amount: 0 / 25 / 50 / 75 / 100 %
//   TAB / ESC       leave the page (ESC also panics)

#include <M5Unified.h>
#include <M5Cardputer.h>
#include <Preferences.h>
#include "audio_core.h"
#include "synth_engine.h"
#include "sequencer.h"
#include "usb_midi.h"
#include "midi_gadget.h"
#include "sd_card.h"
#include "sd_files.h"
#include "usb_msc.h"
#include "wav_export.h"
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
  { 'n', 9 },  { 'm', 11 },
  { 's', 1 },  { 'd', 3 },  { 'g', 6 },  { 'h', 8 },  { 'j', 10 },
  { 'l', 13 },
  // ',', '.', '/', ';' are NOT piano keys: they are bound to the D-pad
  // (the ADV's arrows live behind fn, so the plain keys carry the
  // D-pad instead). See handle_dpad().
};
static constexpr int kKeyMapCount = sizeof(kKeyMap) / sizeof(kKeyMap[0]);

static const char *kOscShort[4] = { "sq", "saw", "pul", "sin" };
static const char *kOscNames[4] = { "square", "saw", "pulse", "sine" };

static int    s_octave = 60;         // root MIDI note of the lowest white key
// held-state per kKeyMap entry, indexed by i (NOT by the ASCII char: the
// map holds chars up to 'l' = 108, and s_held[108] would write ~94 bytes
// past this 14-element array, corrupting neighboring globals — this was
// the phantom-edit / key-revert bug class, active since Phase 2)
static bool   s_held[kKeyMapCount] = {};    // physical piano key held
static uint8_t s_held_note[kKeyMapCount] = {}; // note triggered by that key

// ------------------------------------------------------------------
// USB roles (all arms are one-way; a hardware reset returns to serial):
//   boot default: USB-Serial-JTAG serial (monitor + reflash)
//   q: MIDI master (out) — the sequencer's internal tempo/transport
//      drives the wire; auto-arms the device (gadget) role when nothing
//      is armed (the RG-808-as-slave topology). Incoming transport is
//      ignored while master mode is on (mutual exclusion).
//   i: USB-MIDI **device** — the Cardputer is a class-compliant MIDI
//      gadget; a master (the RG-808 on the Anbernic — it supplies VBUS —
//      or any DAW) drives the sequencer.
//   u (SD page): MSC drive mode — the card mounts on the PC (Phase 15)
// The MIDI gadget interface is registered at static init, so whichever
// arm calls USB.begin() first gets it in the descriptor.
// ------------------------------------------------------------------
enum UsbRole : uint8_t { USB_SERIAL = 0, USB_HOST = 1 };
static uint8_t s_usb_role = USB_SERIAL;
static bool s_usb_armed = false;         // usb_midi_go() already called
static bool s_usb_gadget = false;        // MIDI device mode ('i') armed

// pages: PLAY / SEQ / PATCH / FX / SONG / SD
// (the USB-MIDI diagnostics page was dropped for 0.1: the sync state
// shows compactly in the SEQ header; `q` still arms host mode)
enum Page : uint8_t {
  PAGE_PLAY = 0, PAGE_SEQ = 1, PAGE_PATCH = 2, PAGE_FX = 3,
  PAGE_SONG = 4, PAGE_SD = 5,
};
static uint8_t s_page = PAGE_PLAY;

// firmware version (boot banner + PLAY page header)
static constexpr const char *kVersion = "1.3.1";

static int    s_sel_osc = 0;         // selected oscillator (0..2)
static bool   s_fine_mode = false;   // PATCH: fine-mode (cents editing) on
static int    s_sel_step = 0;        // SEQ: cursor step (0..15)
static int    s_sel_slot = 0;        // SONG: cursor slot (0..3)
// SEQ pattern quick-jump: 'p' then two digits (p 1 2 -> pattern 12).
// While entering, digits are captured (1-3 lose the osc-select role for
// those two keys); any other key or a 3 s timeout cancels the entry.
static int    s_pat_entry = 0;       // 0 off; 1 = first digit due; 2 = second due
static int    s_pat_digits = 0;      // first digit typed
static uint32_t s_pat_entry_at = 0;
static bool   s_patch_dirty = true;
static bool   s_seq_dirty = true;
static bool   s_fx_dirty = true;
static bool   s_song_dirty = true;
static bool   s_play_dirty = true;
static bool   s_sd_dirty = true;
static uint32_t s_saved_at = 0;      // flash label on the page header
static char     s_saved_label[8] = "SAVED";   // SAVED / ERASED / FAILED
static uint32_t s_vol_flash = 0;     // brief VOL indicator in the header
// SD page (Phase 18): directory-enumerated list of named pattern files
// (patterns/*.json) followed by named song bundles (songs/*.json)
static SdFileEntry s_sd_list[64];
static int      s_sd_n = 0;        // total entries
static int      s_sd_pat_n = 0;    // the first s_sd_pat_n entries are patterns
static int      s_sel_sd = 0;
static int      s_sd_scroll = 0;
static char     s_sd_flash[8] = "";    // SAVED / LOADED / FAILED flash label
static uint32_t s_sd_flash_at = 0;
static constexpr int kSdRows = 9;    // list rows on screen
static bool   speaker_ok = false;
static bool   mute = false;

// battery percent, top-right of every page (v1.2). The Cardputer ADV
// measures the pack on GPIO10 (voltage-divider ADC) — M5.Power maps it
// to 0..100 %; -1 = unknown/unsupported. Read at boot and every 5 s
// (a slow-moving value; the UI draw uses the cached reading).
static int      s_battery = -1;
static uint32_t s_batt_at = 0;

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
  s_vol_flash = millis();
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

  s_battery = M5.Power.getBatteryLevel();   // ADV battery ADC (GPIO10)
  s_batt_at = millis();

  M5.Display.setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  M5.Display.printf("== CardSynth v%s ==\n", kVersion);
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
  seq_init();
  if (seq_nvs_load()) {
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.println("[nvs] patterns loaded");
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  }
  if (speaker_ok) {
    M5.Speaker.setVolume(48);
    bool ok = audio_core_start();
    M5.Display.printf("audio core: %s\n", ok ? "started" : "FAILED");
  }
  // Phase 12 SD spike: mount + full I/O test with the audio task already
  // rendering; the heartbeat's underrun counter must stay 0 across this
  {
    const AudioStats &pre = audio_core_stats();
    Serial.printf("[sd] spike begin (underruns=%u)\n", (unsigned)pre.underruns);
    sd_spi_test();
    const AudioStats &post = audio_core_stats();
    Serial.printf("[sd] spike end (underruns=%u, load %.1f%% max %.1f%%)\n",
                  (unsigned)post.underruns, post.load_pct, post.load_pct_max);
    M5.Display.printf("sd: %s %llu MB\n",
                      sd_mounted() ? "mounted" : "no card",
                      (unsigned long long)sd_size_mb());
  }
  bool usb_ok = usb_midi_start();
  M5.Display.printf("usb-midi: %s\n", usb_ok ? "reader ready" : "FAILED");
  M5.Display.printf("gadget: %s\n",
                    midi_gadget_ready() ? "ready"
                                        : "n/a (no tinyusb midi class)");
  if (usb_ok) {
    M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
    M5.Display.println("q = MIDI master (RG-808 slave)");
    M5.Display.println("i = MIDI device (RG-808 master)");
    M5.Display.println("Arms are one-way; reset = serial.");
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  }
  // post-mortem of the last armed session (written to NVS on attach /
  // detach / transport events, survives the reset back to serial mode)
  {
    UsbMidiSession sess;
    if (usb_midi_last_session(&sess)) {
      Serial.printf("[usb] last session: vid %04x pid %04x att=%d scan=%d if=%d alt=%d ep=%02x\n",
                    sess.vid, sess.pid, sess.attached, sess.scan,
                    sess.iface, sess.alt, sess.ep);
      Serial.printf("[usb] last session: clk=%lu sta=%lu stp=%lu cont=%lu spp=%lu xerr=%lu new=%lu gone=%lu claimfail=%lu bpm=%d lock=%d\n",
                    (unsigned long)sess.clocks, (unsigned long)sess.starts,
                    (unsigned long)sess.stops, (unsigned long)sess.conts,
                    (unsigned long)sess.spps, (unsigned long)sess.xfer_err,
                    (unsigned long)sess.new_dev, (unsigned long)sess.gone,
                    (unsigned long)sess.claim_fail, sess.bpm_x100, sess.locked);
      M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
      M5.Display.printf("last: att=%d clk=%lu sta=%lu xerr=%lu\n",
                        sess.attached, (unsigned long)sess.clocks,
                        (unsigned long)sess.starts,
                        (unsigned long)sess.xfer_err);
      M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
    }
  }
  M5.Display.println("Play: ZXCVB.. / SDGHJ.. (piano)");
  M5.Display.println("o=osc t=glide TAB=cycle page");
  M5.Display.println("dpad: ;=up .=dn ,=lt /=rt");
  M5.Display.println("SPACE=mute  1-5=volume  ESC=panic");
  M5.Display.println();
}

// ------------------------------------------------------------------
// page handling
// ------------------------------------------------------------------
static void enter_play_page() {
  s_page = PAGE_PLAY;
  s_play_dirty = true;
  M5.Display.setTextScroll(true);
  // re-attack keys still physically held but not sounding (they were
  // pressed on the SEQ/PATCH pages, where live play is suppressed)
  for (int i = 0; i < kKeyMapCount; i++) {
    uint8_t n = s_held_note[i];
    if (s_held[i] && n <= 127 && !synth_note_is_held(n))
      synth_note_on(n);
  }
}

static void enter_seq_page() {
  s_page = PAGE_SEQ;
  s_seq_dirty = true;
  M5.Display.setTextScroll(false);
}

static void enter_patch_page() {
  s_page = PAGE_PATCH;
  s_patch_dirty = true;
  M5.Display.setTextScroll(false);
}

static void enter_fx_page() {
  s_page = PAGE_FX;
  s_fx_dirty = true;
  M5.Display.setTextScroll(false);
}

static void enter_song_page() {
  s_page = PAGE_SONG;
  s_song_dirty = true;
  M5.Display.setTextScroll(false);
}

// SD list: patterns/*.json then songs/*.json, directory-enumerated
static void sd_refresh() {
  s_sd_pat_n = sdf_scan_dir("/card-synth/patterns", s_sd_list, 32);
  if (s_sd_pat_n < 0) s_sd_pat_n = 0;
  const int songs = sdf_scan_dir("/card-synth/songs", s_sd_list + s_sd_pat_n,
                                 64 - s_sd_pat_n);
  s_sd_n = s_sd_pat_n + (songs > 0 ? songs : 0);
  if (s_sel_sd >= s_sd_n) s_sel_sd = s_sd_n > 0 ? s_sd_n - 1 : 0;
}

static void sd_flash(const char *label) {
  snprintf(s_sd_flash, sizeof(s_sd_flash), "%s", label);
  s_sd_flash_at = millis();
  s_sd_dirty = true;
}

static void sd_load_entry(int idx) {
  if (idx < 0 || idx >= s_sd_n) return;
  // the list shows names WITH ".json"; the importers take the base name
  // (they sanitize + append the extension themselves)
  char base[31];
  snprintf(base, sizeof(base), "%s", s_sd_list[idx].name);
  char *dot = strrchr(base, '.');
  if (dot) *dot = 0;
  bool ok;
  if (idx < s_sd_pat_n) ok = sdf_import_pattern_named(base);
  else                  ok = sdf_import_song_named(base);
  // an import can change the current pattern's settings (or the song
  // chain): re-push the current pattern and redraw the other pages
  seq_apply_current_settings();
  s_seq_dirty = s_song_dirty = true;
  Serial.printf("[sd] load %s: %s\n", s_sd_list[idx].name, ok ? "ok" : "FAILED");
  sd_flash(ok ? "LOADED" : "FAILED");
  sd_refresh();
}

static void enter_sd_page() {
  s_page = PAGE_SD;
  s_sd_dirty = true;
  M5.Display.setTextScroll(false);
  sd_refresh();   // one-time (~100 ms of SD stats)
}

static void cycle_page() {
  if (s_page == PAGE_PLAY) enter_seq_page();
  else if (s_page == PAGE_SEQ) enter_patch_page();
  else if (s_page == PAGE_PATCH) enter_fx_page();
  else if (s_page == PAGE_FX) enter_song_page();
  else if (s_page == PAGE_SONG) enter_sd_page();
  else enter_play_page();
}

static void cycle_glide() {
  static const float glides[5] = { 0, 20, 50, 100, 200 };
  float cur = synth_glide_ms();
  int next = 0;
  for (int i = 0; i < 4; i++) if (cur == glides[i]) next = i + 1;
  seq_set_glide_ms(glides[next]);        // per-pattern (Phase 19)
  if (s_page == PAGE_PLAY) s_play_dirty = false;  // dynamic line self-updates
  else s_patch_dirty = true;
}

static void cycle_osc_type() {
  int t = ((int)synth_osc_type(s_sel_osc) + 1) % 4;
  seq_set_osc_type(s_sel_osc, (OscType)t);   // per-pattern (Phase 19)
  if (s_page == PAGE_PLAY) s_play_dirty = true;   // osc chip content
  else s_patch_dirty = true;
}

static void edit_offset(int delta) {
  int off = (int)synth_osc_offset(s_sel_osc) + delta;
  if (off > kOffsetMax) off = kOffsetMax;
  if (off < kOffsetMin) off = kOffsetMin;
  synth_set_osc_offset(s_sel_osc, (int8_t)off);   // retunes live
  s_patch_dirty = true;
}

// fine mode (PATCH): cents on the selected oscillator, ±10 per press
// (shift = ±1); per-pattern (Phase 19) — the setter clamps to ±50,
// writes the current pattern and retunes live
static void edit_fine(int delta) {
  seq_set_fine(s_sel_osc, (int8_t)(synth_osc_fine(s_sel_osc) + delta));
  s_patch_dirty = true;
}

static void panic() {
  synth_all_notes_off();
  memset(s_held, 0, sizeof(s_held));
  Serial.println("[esc] all notes off");
}

// ------------------------------------------------------------------
// 'q': MIDI master (out) toggle — see the comment block above. Toggling
// off returns the sequencer to slave mode (a running groove keeps
// playing on the internal clock; a final STOP goes to the slave).
static void usb_master_toggle() {
  if (usb_midi_master_on()) {
    usb_midi_set_master(false);
    Serial.println("[usb] master off (slave mode)");
    M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
    M5.Display.printf("\n[usb] master off (slave mode)");
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
    return;
  }
  // master needs a USB role; auto-arm the device (gadget) role — the
  // RG-808-as-slave topology (the Roland host path is dormant: its
  // enumeration is blocked on VBUS hardware)
  if (!s_usb_gadget && !s_usb_armed) {
    if (midi_gadget_start()) {
      s_usb_gadget = true;
    } else {
      M5.Display.setTextColor(TFT_RED, TFT_BLACK);
      M5.Display.printf("\n[usb] gadget FAILED - master off");
      M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
      return;
    }
  }
  usb_midi_set_master(true);
  Serial.println("[usb] MIDI master on (q)");
  M5.Display.setTextColor(TFT_ORANGE, TFT_BLACK);
  M5.Display.printf("\n[usb] MIDI MASTER on (reset = serial)");
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
}

// 'i': arm the USB-MIDI device (gadget) role — RG-808 / DAW master sync
static void usb_gadget_toggle() {
  if (s_usb_gadget) {
    M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
    M5.Display.printf("\n[usb] gadget armed (reset = serial)");
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
    return;
  }
  if (s_usb_armed) {
    Serial.println("[gadget] refuse: MIDI host armed (reset first)");
    M5.Display.setTextColor(TFT_RED, TFT_BLACK);
    M5.Display.printf("\n[usb] host armed - reset first");
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
    return;
  }
  if (midi_gadget_start()) {
    s_usb_gadget = true;
    M5.Display.setTextColor(TFT_ORANGE, TFT_BLACK);
    M5.Display.printf("\n[usb] MIDI device armed (reset = serial)");
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  } else {
    M5.Display.setTextColor(TFT_RED, TFT_BLACK);
    M5.Display.printf("\n[usb] gadget FAILED (no tinyusb midi?)");
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  }
}

// ------------------------------------------------------------------
// SEQ page helpers
static bool s_link_edit = false;   // 'a': one delta edits all 3 oscs at once

static void seq_edit_offset(int delta) {
  if (s_link_edit) {
    seq_set_step_offset_all(s_sel_step, delta);
    Serial.printf("[seq] edit p%d s%02d ALL %+d\n",
                  seq_pattern() + 1, s_sel_step + 1, delta);
    s_seq_dirty = true;
    return;
  }
  int off = (int)seq_step_offset(s_sel_step, s_sel_osc) + delta;
  if (off > kOffsetMax) off = kOffsetMax;
  if (off < kOffsetMin) off = kOffsetMin;
  seq_set_step_offset(s_sel_step, s_sel_osc, (int8_t)off);
  const int8_t back = seq_step_offset(s_sel_step, s_sel_osc);
  const uint32_t addr = (uint32_t)(uintptr_t)seq_pattern_ptr()
                        + (uint32_t)(s_sel_step * kOscCount + s_sel_osc);
  Serial.printf("[seq] edit p%d s%02d osc%d @0x%08x %+d -> %+d (back %+d)%s\n",
                seq_pattern() + 1, s_sel_step + 1, s_sel_osc + 1,
                (unsigned)addr, delta, off, (int)back,
                back == (int8_t)off ? "" : " !!!READBACK-MISMATCH!!!");
  s_seq_dirty = true;
}

static void seq_cycle_scale() {
  seq_set_scale((seq_scale() + 1) % 5);
  s_seq_dirty = true;
}

// root octave: shift + left/right moves the pattern root by a full octave
static void seq_root_octave(int delta) {
  int r = (int)seq_root() + delta;
  if (r < 0)   r = 0;
  if (r > 127) r = 127;
  seq_set_root((uint8_t)r);
  Serial.printf("[seq] root -> %s (%+d)\n", note_name((uint8_t)r), delta);
  s_seq_dirty = true;
}

static void seq_pattern_shift(int dir) {
  int p = (seq_pattern() + dir + kPatternCount) % kPatternCount;
  seq_set_pattern(p);
  Serial.printf("[seq] pat -> p%d\n", p + 1);
  s_seq_dirty = true;
}

static void seq_tempo(int delta) {
  seq_set_bpm(seq_bpm() + (float)delta);
  s_seq_dirty = true;
}

// save everything to NVS ('w' on the SEQ and SONG pages)
static void save_all() {
  bool ok = seq_nvs_save();
  snprintf(s_saved_label, sizeof(s_saved_label), ok ? "SAVED" : "FAILED");
  s_saved_at = millis();
  s_seq_dirty = true;
  s_song_dirty = true;
  Serial.printf("[nvs] save %s\n", ok ? "ok" : "FAILED");
  if (!ok) M5.Display.printf("[SAVE FAILED]");
}

// ------------------------------------------------------------------
// D-pad: bound to plain ';' '.' ',' '/' (the ADV's physical arrows only
// fire with fn held). Collapses into up/down/left/right regardless of page.
struct Dpad { bool up, down, left, right; };

static Dpad read_dpad(const Keyboard_Class::KeysState &st) {
  Dpad d = { st.up, st.down, st.left, st.right };
  for (auto c : st.word) {
    if      (c == ';' || c == ':') d.up = true;    // ':' = shift + ';'
    else if (c == '.' || c == '>') d.down = true;  // '>' = shift + '.'
    else if (c == ',' || c == '<') d.left = true;  // '<' = shift + ','
    else if (c == '/' || c == '?') d.right = true; // '?' = shift + '/'
  }
  return d;
}

// ------------------------------------------------------------------
// input edge detection. The keyboard reports the full SET of currently
// held keys on every change pass; acting on the raw set re-fires a key
// that is merely still held whenever another key taps on an overlapping
// pass (matrix bounce/ghosting flickers the set too). That produced the
// reported offset flicker (0 <-> -1 <-> 0) and phantom edits. So: fire
// only on rising edges of the dpad/word/tab/esc/enter state.
static Dpad s_prev_dpad = { false, false, false, false };
static char s_prev_word[16];
static int  s_prev_word_n = 0;
static bool s_prev_tab = false, s_prev_esc = false, s_prev_enter = false;
static bool s_prev_bs = false;

// Name entry (modal): alphanumerics append, DEL erases, ENTER submits,
// ` / fn+esc cancels. One shared flow for all naming targets:
// 1 = WAV song export (SONG page 'e'), 2 = SD pattern save,
// 3 = SD song-bundle save (SD page 'w')
static int    s_naming = 0;        // 0 off, else the target above
static char   s_wav_name[31];      // shared name buffer
// "new project" warning (modal, SD page 'n'): ENTER erases the flash
// project state, ` / fn+esc cancels
static bool   s_newproj = false;
// USB drive mode (modal): the card is served to the PC over USB MSC;
// a hardware reset is the only way back
static bool   s_usb_drive = false;

static bool word_fresh(char c) {
  for (int i = 0; i < s_prev_word_n; i++) if (s_prev_word[i] == c) return false;
  return true;
}

// ------------------------------------------------------------------
static void handle_keys() {
  // ISR-storm watch: compare INT edge count against the previous pass
  uint32_t isr = 0, ev = 0, pass = 0, ovf = 0;
  M5Cardputer.Keyboard.readerStats(isr, ev, pass, ovf);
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

  auto st = M5Cardputer.Keyboard.keysState();

  // ---- compute edges (rising only) ----
  const Dpad d_now = read_dpad(st);
  Dpad d;
  d.up    = d_now.up    && !s_prev_dpad.up;
  d.down  = d_now.down  && !s_prev_dpad.down;
  d.left  = d_now.left  && !s_prev_dpad.left;
  d.right = d_now.right && !s_prev_dpad.right;
  s_prev_dpad = d_now;

  char fresh[16];                       // chars newly pressed this pass
  int  fresh_n = 0;
  for (auto c : st.word)
    if (fresh_n < 16 && word_fresh(c)) fresh[fresh_n++] = c;
  s_prev_word_n = 0;
  for (auto c : st.word)
    if (s_prev_word_n < 16) s_prev_word[s_prev_word_n++] = c;

  const bool tab_e   = st.tab   && !s_prev_tab;   s_prev_tab   = st.tab;
  const bool esc_e   = st.esc   && !s_prev_esc;   s_prev_esc   = st.esc;
  const bool enter_e = st.enter && !s_prev_enter; s_prev_enter = st.enter;
  const bool bs_now  = st.del || st.backspace;
  const bool bs_e    = bs_now && !s_prev_bs;      s_prev_bs    = bs_now;

  if (s_page == PAGE_SEQ && fresh_n > 0) {
    // diagnostics for the offset-flicker report: show what actually fires
    char tmp[20]; int p = 0;
    for (int i = 0; i < fresh_n && p < 18; i++) tmp[p++] = fresh[i];
    tmp[p] = 0;
    Serial.printf("[seq] keys: %s\n", tmp);
  }

  // ---- WAV export modals (keyboard input is exclusively theirs) ----
  if (s_usb_drive) {
    return;   // the card now belongs to the PC: reset is the only exit
  }
  if (s_naming) {
    // cancel = ESC key: fn+esc (st.esc) or the plain ` key (the name is
    // alphanumeric-only, so '`'/'~' can never be part of it)
    bool cancel = esc_e;
    for (int i = 0; i < fresh_n; i++) {
      const char c = fresh[i];
      if (c == '`' || c == '~') { cancel = true; continue; }
      const bool alnum = (c >= '0' && c <= '9') ||
                         (c >= 'A' && c <= 'Z') ||
                         (c >= 'a' && c <= 'z');
      const int len = strlen(s_wav_name);
      if (alnum && len < 30) {
        s_wav_name[len] = c;
        s_wav_name[len + 1] = 0;
      }
    }
    if (bs_e && s_wav_name[0]) s_wav_name[strlen(s_wav_name) - 1] = 0;
    if (enter_e) {
      const int target = s_naming;
      s_naming = 0;
      bool ok = false;
      if (target == 1) {
        ok = wav_export_start(s_wav_name);
        if (ok) Serial.printf("[wav] exporting as %s\n", s_wav_name);
      } else if (target == 2) {
        ok = sdf_export_pattern_named(s_wav_name);
      } else if (target == 3) {
        ok = sdf_export_song_named(s_wav_name);
      }
      if (ok) {
        sd_flash("SAVED");
        if (target != 1) sd_refresh();   // the new file joins the list
      } else {
        sd_flash("FAILED");   // no card / empty chain
      }
      s_sd_dirty = true;
    }
    if (cancel) s_naming = 0;
    s_song_dirty = true;
    s_sd_dirty = true;
    return;
  }
  if (wav_export_active()) {
    bool abort = esc_e;                 // fn+esc or the plain ` key
    for (int i = 0; i < fresh_n; i++)
      if (fresh[i] == '`' || fresh[i] == '~') abort = true;
    if (abort) wav_export_abort();
    return;
  }
  if (s_newproj) {
    bool cancel = esc_e;
    for (int i = 0; i < fresh_n; i++)
      if (fresh[i] == '`' || fresh[i] == '~') cancel = true;
    if (enter_e) {
      s_newproj = false;
      seq_song_run(false);              // stop any playback first
      seq_run(false);
      panic();
      const bool ok = seq_wipe_project();
      Serial.printf("[song] new project: %s\n",
                    ok ? "flash wiped" : "RAM reset only (prefs busy)");
      snprintf(s_saved_label, sizeof(s_saved_label), ok ? "ERASED" : "FAILED");
      s_saved_at = millis();
      s_seq_dirty = s_song_dirty = s_patch_dirty = s_fx_dirty = true;
    }
    if (cancel) s_newproj = false;
    s_song_dirty = true;
    return;
  }

  // piano keys: press/release edge detection per character. Releases
  // must be tracked on every page (no stuck notes); presses play notes
  // only on PLAY and set the pattern root on SEQ.
  for (int i = 0; i < kKeyMapCount; i++) {
    char ch = kKeyMap[i].ch;
    bool pressed = M5Cardputer.Keyboard.isKeyPressed(ch);
    if (pressed && !s_held[i]) {
      s_held[i] = true;
      s_held_note[i] = (uint8_t)(s_octave + kKeyMap[i].semitone);
      if (s_page == PAGE_PLAY) synth_note_on(s_held_note[i]);
      else if (s_page == PAGE_SEQ) {
        seq_set_root(s_held_note[i]);
        Serial.printf("[seq] root -> %s\n", note_name(s_held_note[i]));
        s_seq_dirty = true;
      }
    } else if (!pressed && s_held[i]) {
      s_held[i] = false;
      synth_note_off(s_held_note[i]);
    }
  }

  if (tab_e) cycle_page();

  // USB role keys work on every page ('q'/'i' are unused elsewhere)
  for (int i = 0; i < fresh_n; i++) {
    if (fresh[i] == 'q') usb_master_toggle();
    if (fresh[i] == 'i') usb_gadget_toggle();
  }

  if (s_page == PAGE_SEQ) {
    // ---- SEQ page ----
    if (enter_e) { seq_user_run(!seq_running()); s_seq_dirty = true; }
    for (int i = 0; i < fresh_n; i++) {
      const char c = fresh[i];
      if (s_pat_entry) {
        s_pat_entry_at = millis();
        if (c >= '0' && c <= '9') {
          if (s_pat_entry == 1) {
            s_pat_digits = c - '0';
            s_pat_entry = 2;
          } else {
            const int p = s_pat_digits * 10 + (c - '0');
            if (p >= 1 && p <= kPatternCount) {
              seq_set_pattern(p - 1);
              Serial.printf("[seq] pat -> p%02d\n", p);
            } else {
              Serial.printf("[seq] pat p%02d out of range\n", p);
            }
            s_pat_entry = 0;
          }
        } else {
          s_pat_entry = 0;   // any other key cancels; falls through below
        }
        s_seq_dirty = true;
        if (c >= '0' && c <= '9') continue;
      }
      if (c == 'p') {
        s_pat_entry = 1;
        s_pat_entry_at = millis();
        s_seq_dirty = true;
        continue;
      }
      if (c == '1') { s_sel_osc = 0; s_seq_dirty = true; }
      if (c == '2') { s_sel_osc = 1; s_seq_dirty = true; }
      if (c == '3') { s_sel_osc = 2; s_seq_dirty = true; }
      if (c == 'a') { s_link_edit = !s_link_edit; s_seq_dirty = true; }
      if (c == 'f') { seq_set_gate(!seq_gate()); s_seq_dirty = true; }
      if (c == 'o') seq_cycle_scale();
      if (c == 'y') seq_edit_offset(-12);
      if (c == 'u') seq_edit_offset(+12);
      if (c == 'r') { seq_toggle_mute(s_sel_step); s_seq_dirty = true; }
      if (c == '-' || c == '_') seq_tempo(st.shift ? -10 : -1);
      if (c == '=' || c == '+') seq_tempo(st.shift ? +10 : +1);
      if (c == '[') seq_pattern_shift(-1);
      if (c == ']') seq_pattern_shift(+1);
      if (c == 'w') save_all();
      if (c == ' ') { seq_user_run(!seq_running()); s_seq_dirty = true; }
    }
    // left/right: step cursor; with SHIFT held: pattern root +-1 octave
    if (d.right) {
      if (st.shift) seq_root_octave(+12);
      else { s_sel_step = (s_sel_step + 1) % kStepCount; Serial.printf("[seq] cur -> s%02d\n", s_sel_step + 1); s_seq_dirty = true; }
    }
    if (d.left)  {
      if (st.shift) seq_root_octave(-12);
      else { s_sel_step = (s_sel_step + kStepCount - 1) % kStepCount; Serial.printf("[seq] cur -> s%02d\n", s_sel_step + 1); s_seq_dirty = true; }
    }
    if (d.up)    seq_edit_offset(+1);
    if (d.down)  seq_edit_offset(-1);
    if (esc_e)   { panic(); enter_play_page(); }
  } else if (s_page == PAGE_SONG) {
    // ---- SONG page ----
    for (int i = 0; i < fresh_n; i++) {
      const char c = fresh[i];
      if (c >= '1' && c <= '8') { s_sel_slot = c - '1'; s_song_dirty = true; }
      if (c == 'o') { seq_song_set_loop(!seq_song_loop()); s_song_dirty = true; }
      if (c == 'w') save_all();
      if (c == 'e') {
        // open the export name entry (blank -> song_<guid>.wav)
        s_naming = 1;
        s_wav_name[0] = 0;
      }
      if (c == 'n') {
        // new project: opens the yellow-! confirmation screen
        s_newproj = true;
      }
      if (c == ' ') { seq_user_song_run(!seq_song_playing()); s_song_dirty = true; }
    }
    if (enter_e) { seq_user_song_run(!seq_song_playing()); s_song_dirty = true; }
    if (d.right) { s_sel_slot = (s_sel_slot + 1) % kSongSlots; s_song_dirty = true; }
    if (d.left)  { s_sel_slot = (s_sel_slot + kSongSlots - 1) % kSongSlots; s_song_dirty = true; }
    if (d.up)    { seq_song_set_slot(s_sel_slot, (seq_song_get_slot(s_sel_slot) + 1) % (kPatternCount + 1)); s_song_dirty = true; }
    if (d.down)  { seq_song_set_slot(s_sel_slot, (seq_song_get_slot(s_sel_slot) + kPatternCount) % (kPatternCount + 1)); s_song_dirty = true; }
    if (esc_e)   { panic(); enter_play_page(); }
  } else if (s_page == PAGE_SD) {
    // ---- SD page: named file browser, ENTER = load, w/s = save ----
    for (int i = 0; i < fresh_n; i++) {
      const char c = fresh[i];
      if (c == 'w') {
        // save: the CURRENT pattern under a new name
        s_naming = 2;
        s_wav_name[0] = 0;
      }
      if (c == 's') {
        // save: the CURRENT song chain as a self-contained bundle
        s_naming = 3;
        s_wav_name[0] = 0;
      }
      if (c == 'u') {
        // USB drive mode: hand the whole card to the PC (reset to exit)
        if (s_usb_armed || s_usb_gadget) {
          Serial.println("[msc] refuse: MIDI role armed (reset first)");
          sd_flash("FAILED");
        } else if (usb_msc_start()) {
          s_usb_drive = true;
        } else {
          sd_flash("FAILED");   // no card
        }
      }
    }
    if (enter_e) sd_load_entry(s_sel_sd);
    if (s_sd_n > 0) {
      if (d.up)    { s_sel_sd = (s_sel_sd + s_sd_n - 1) % s_sd_n; s_sd_dirty = true; }
      if (d.down)  { s_sel_sd = (s_sel_sd + 1) % s_sd_n; s_sd_dirty = true; }
      // left/right: page jumps that CLAMP at the ends (the old modulo
      // wrap went negative on short lists — the cursor index went
      // negative and the draw loop read out of bounds, rendering garbage
      // rows above the PATTERNS header)
      if (d.right) {
        const int n = (s_sel_sd + 8 < s_sd_n) ? s_sel_sd + 8 : s_sd_n - 1;
        if (n != s_sel_sd) { s_sel_sd = n; s_sd_dirty = true; }
      }
      if (d.left) {
        const int n = (s_sel_sd - 8 > 0) ? s_sel_sd - 8 : 0;
        if (n != s_sel_sd) { s_sel_sd = n; s_sd_dirty = true; }
      }
    }
    if (esc_e)   { panic(); enter_play_page(); }
  } else if (s_page == PAGE_PATCH) {
    // ---- PATCH page ----
    for (int i = 0; i < fresh_n; i++) {
      const char c = fresh[i];
      if (c == '1') { s_sel_osc = 0; s_patch_dirty = true; }
      if (c == '2') { s_sel_osc = 1; s_patch_dirty = true; }
      if (c == '3') { s_sel_osc = 2; s_patch_dirty = true; }
      if (c == 'f') { s_fine_mode = !s_fine_mode; s_patch_dirty = true; }
      if (c == 'o') cycle_osc_type();
      if (c == 't') cycle_glide();
    }
    if (s_fine_mode) {
      // fine mode: up/down = ±10 cents (shift = ±1); left/right disabled —
      // an accidental octave jump while tuning by ear would be jarring
      if (d.up)   edit_fine(st.shift ? +1 : +10);
      if (d.down) edit_fine(st.shift ? -1 : -10);
    } else {
      if (d.up)    edit_offset(+1);
      if (d.down)  edit_offset(-1);
      if (d.right) edit_offset(+12);
      if (d.left)  edit_offset(-12);
    }
    if (esc_e)   { panic(); enter_play_page(); }
  } else if (s_page == PAGE_FX) {
    // ---- FX page ----
    for (int i = 0; i < fresh_n; i++) {
      const char c = fresh[i];
      if (c == 'o') { seq_fx_set_octaver(synth_octaver() ? 0 : 1); s_fx_dirty = true; }
      // v1.3 gate-LFO: rate / wave / amount on j / k / l
      if (c == 'l') { seq_set_gate_lfo_rate((seq_gate_lfo_rate() + 1) % 7); s_fx_dirty = true; }
      if (c == 'k') { seq_set_gate_lfo_wave(!seq_gate_lfo_wave()); s_fx_dirty = true; }
      if (c == 'j') { seq_set_gate_lfo_amount((seq_gate_lfo_amount() + 1) % 5); s_fx_dirty = true; }
    }
    if (d.up)        { seq_fx_set_crush_bits(synth_crush_bits() + (st.shift ? 4 : 1)); s_fx_dirty = true; }
    if (d.down)      { seq_fx_set_crush_bits(synth_crush_bits() - (st.shift ? 4 : 1)); s_fx_dirty = true; }
    if (d.right)     { seq_fx_set_crush_hold(synth_crush_hold()  + (st.shift ? 8 : 1)); s_fx_dirty = true; }
    if (d.left)      { seq_fx_set_crush_hold(synth_crush_hold()  - (st.shift ? 8 : 1)); s_fx_dirty = true; }
    if (esc_e)       { panic(); enter_play_page(); }
  } else {
    // ---- PLAY page ----
    if (esc_e) panic();

    // octave shift: left/right
    if (d.right) { s_octave += 12; if (s_octave > 84) s_octave = 84; }
    if (d.left)  { s_octave -= 12; if (s_octave < 24) s_octave = 24; }

    for (int i = 0; i < fresh_n; i++) {
      const char c = fresh[i];
      if (c == 'o') cycle_osc_type();
      if (c == 't') cycle_glide();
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
}

// ------------------------------------------------------------------
// PLAY page: home screen. Static frame (header, osc chips, hints) +
// dynamic regions (big note, info column, sequencer strip, VU meter).
// ------------------------------------------------------------------
static void draw_osc_chip(int o) {
  const int x = 4 + o * 78;
  const bool sel = (o == s_sel_osc);
  M5.Display.fillRect(x, 66, 74, 22, sel ? TFT_NAVY : TFT_BLACK);
  M5.Display.drawRect(x, 66, 74, 22, sel ? TFT_WHITE : TFT_DARKGREY);
  M5.Display.setCursor(x + 5, 72);
  M5.Display.setTextColor(sel ? TFT_WHITE : TFT_GREENYELLOW,
                          sel ? TFT_NAVY : TFT_BLACK);
  M5.Display.printf("%d %-3s %+3dst", o + 1,
                    kOscShort[(int)synth_osc_type(o)],
                    (int)synth_osc_offset(o));
}

static void draw_play_static() {
  s_play_dirty = false;

  M5.Display.fillScreen(TFT_BLACK);

  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setCursor(4, 4);
  M5.Display.printf("CardSynth %s", kVersion);

  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 124);
  M5.Display.print("TAB pages  o osc  t glide  SPACE mute");

  for (int o = 0; o < kOscCount; o++) draw_osc_chip(o);
}

static void draw_play_dynamic() {
  char buf[32];

  // big sounding note
  M5.Display.fillRect(0, 18, 100, 44, TFT_BLACK);
  const uint8_t cur = synth_current_note();
  M5.Display.setTextSize(4);
  M5.Display.setTextColor(cur != 0xFF ? TFT_GREEN : TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(4, 20);
  M5.Display.print(cur != 0xFF ? note_name(cur) : "--");
  M5.Display.setTextSize(1);
  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(4, 54);
  M5.Display.printf("held %d", synth_note_stack_size());

  // info column
  M5.Display.fillRect(96, 18, 144, 44, TFT_BLACK);
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setCursor(100, 20);
  M5.Display.printf("OCT  %s", note_name((uint8_t)s_octave));
  M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.setCursor(100, 32);
  if (synth_glide_ms() > 0.0f) M5.Display.printf("GLIDE %.0fms", synth_glide_ms());
  else                         M5.Display.print("GLIDE off");
  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(100, 44);
  int n = 0;
  buf[0] = 0;
  if (synth_octaver()) n += snprintf(buf + n, sizeof(buf) - n, "OCT+1");
  if (synth_crush_bits() < 16 || synth_crush_hold() > 1)
    n += snprintf(buf + n, sizeof(buf) - n, " CRU%d/%d",
                  synth_crush_bits(), synth_crush_hold());
  // v1.3: the gate-LFO rate joins the FX chip line when active
  const int lfo_rate = seq_gate_lfo_rate();
  if (lfo_rate)
    n += snprintf(buf + n, sizeof(buf) - n, " L%s",
                  seq_gate_lfo_rate_name(lfo_rate));
  M5.Display.print(n ? buf : "FX off");

  // header right: transport / mute / volume flash / underrun warning
  // (the top-right corner beyond x=212 belongs to the battery indicator)
  const AudioStats &ast = audio_core_stats();
  M5.Display.fillRect(100, 0, 112, 13, TFT_BLACK);
  M5.Display.setCursor(104, 4);
  if (ast.underruns) {
    M5.Display.setTextColor(TFT_ORANGE, TFT_BLACK);
    M5.Display.printf("un%u ", (unsigned)ast.underruns);
  }
  if (mute) {
    M5.Display.setTextColor(TFT_RED, TFT_BLACK);
    M5.Display.print("MUTE");
  } else if (s_vol_flash && millis() - s_vol_flash < 1500) {
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  } else if (seq_song_playing()) {
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.printf("SONG %d/32%s", seq_song_pos() + 1, seq_song_loop() ? "*" : "");
  } else if (seq_running()) {
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.printf("RUN p%d", seq_pattern() + 1);
  } else if (s_usb_role == USB_HOST) {
    // host mode armed ('q'): attach state lives on the SEQ page header
    M5.Display.setTextColor(TFT_ORANGE, TFT_BLACK);
    M5.Display.print(usb_midi_attached() ? "MIDI" : "midi");
  } else if (s_usb_gadget) {
    // device mode armed ('i'): bright once a master configures us
    M5.Display.setTextColor(TFT_ORANGE, TFT_BLACK);
    M5.Display.print(usb_midi_gadget_mounted() ? "MIDI" : "midi");
  } else {
    // serial mode (boot default; 'q' host / 'i' device)
    M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
    M5.Display.print("ser");
  }

  // sequencer strip: 16 cells, muted = dark red, playhead = yellow
  M5.Display.fillRect(0, 92, 240, 12, TFT_BLACK);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setCursor(2, 94);
  M5.Display.printf("P%02d", seq_pattern() + 1);
  const int ph = seq_playhead();
  const bool run = seq_running();
  for (int i = 0; i < kStepCount; i++) {
    const int x = 24 + i * 13;
    uint32_t c = TFT_DARKGREY;
    if (seq_step_muted(i)) c = TFT_MAROON;
    if (run && i == ph) c = TFT_YELLOW;
    M5.Display.fillRect(x, 92, 11, 12, c);
  }

  // VU meter
  M5.Display.fillRect(0, 110, 240, 6, TFT_BLACK);
  float lv = synth_level();
  if (lv > 1.0f) lv = 1.0f;
  const int w = (int)(236.0f * lv);
  if (w > 0) {
    M5.Display.fillRect(2, 110, w, 6,
                        lv < 0.6f ? TFT_GREEN : (lv < 0.85f ? TFT_YELLOW : TFT_RED));
  }
}

// ------------------------------------------------------------------
static void draw_play_status() {
  if (s_play_dirty) draw_play_static();
  draw_play_dynamic();
}

// ------------------------------------------------------------------
// PATCH page (event-driven redraw, no scrolling)
// ------------------------------------------------------------------
static void draw_patch_page() {
  s_patch_dirty = false;

  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setCursor(0, 0);
  if (s_fine_mode) M5.Display.print("PATCH       FIN  TAB=play");
  else             M5.Display.print("PATCH        TAB=play");

  uint8_t cur = synth_current_note();

  for (int o = 0; o < kOscCount; o++) {
    const int y = 16 + o * 12;
    const bool sel = (o == s_sel_osc);
    M5.Display.fillRect(0, y - 2, M5.Display.width(), 12,
                        sel ? TFT_NAVY : TFT_BLACK);
    M5.Display.setCursor(4, y);
    M5.Display.setTextColor(sel ? TFT_WHITE : TFT_GREENYELLOW,
                            sel ? TFT_NAVY : TFT_BLACK);
    int off = (int)synth_osc_offset(o);
    int fine = (int)synth_osc_fine(o);
    if (cur != 0xFF) {
      int eff = (int)cur + off;
      if (eff < 0) eff = 0;
      if (eff > 127) eff = 127;
      M5.Display.printf("%d %-6s %+3dst %+3dc -> %s", o + 1,
                        kOscNames[(int)synth_osc_type(o)], off, fine,
                        note_name((uint8_t)eff));
    } else {
      M5.Display.printf("%d %-6s %+3dst %+3dc", o + 1,
                        kOscNames[(int)synth_osc_type(o)], off, fine);
    }
  }

  M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.setCursor(0, 56);
  M5.Display.printf("glide %3.0f ms", synth_glide_ms());

  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 70);
  M5.Display.print("1-3 osc   o type   t glide");
  M5.Display.setCursor(0, 80);
  M5.Display.print("';' up  '.' dn  = +-1 st");
  M5.Display.setCursor(0, 90);
  M5.Display.print("',' lt  '/' rt  = +-12 st");
  M5.Display.setCursor(0, 100);
  M5.Display.print("f fine: ';.' +-10c  sh: +-1c");
}

// ------------------------------------------------------------------
// SEQ page (event-driven redraw; playhead refresh at 10 Hz while running)
// ------------------------------------------------------------------
static void draw_seq_page() {
  s_seq_dirty = false;

  M5.Display.fillScreen(TFT_BLACK);

  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setCursor(0, 0);
  // while master mode is on, the SEQ header shows MST: the sequencer is
  // the tempo/transport source (the slave follows us)
  const bool master = usb_midi_master_on();
  const bool usb = usb_midi_attached();
  const char *tr = "stp";
  if (master) tr = "MST";
  else if (seq_running()) tr = usb ? "SYNC" : "RUN";
  else if (usb) tr = "usb";
  char patfield[8];
  if (s_pat_entry == 1)      snprintf(patfield, sizeof(patfield), "p__");
  else if (s_pat_entry == 2) snprintf(patfield, sizeof(patfield), "p%d_", s_pat_digits);
  else                       snprintf(patfield, sizeof(patfield), "p%02d", seq_pattern() + 1);
  M5.Display.printf("SEQ %s %s %3.0fbpm %s",
                    patfield, seq_scale_name(seq_scale()),
                    seq_bpm(), tr);
  if (s_link_edit) {
    M5.Display.setTextColor(TFT_ORANGE, TFT_BLACK);
    M5.Display.print(" ALL");
  }
  if (s_saved_at && millis() - s_saved_at < 2000) {
    M5.Display.setTextColor(s_saved_label[0] == 'F' ? TFT_RED : TFT_GREEN,
                            TFT_BLACK);
    M5.Display.printf(" %s", s_saved_label);
  }

  const int ph = seq_playhead();
  M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.setCursor(0, 10);
  if (ph >= 0) M5.Display.printf("s%02d ", ph + 1);

  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.printf("root %s osc%d", note_name(seq_root()), s_sel_osc + 1);
  // note gate (v1.2): 100% of a step (dim) / 50% staccato (bright)
  M5.Display.setTextColor(seq_gate() ? TFT_YELLOW : TFT_DARKGREY, TFT_BLACK);
  M5.Display.printf(" g%d%%", seq_gate() ? 50 : 100);

  // step grid: 2 rows x 8 cells of the selected oscillator's offsets
  // (cell = 3 chars + 1 space = 24 px). navy bg = cursor, yellow = playhead
  const int phc = ph;   // playhead step
  for (int row = 0; row < 2; row++) {
    for (int col = 0; col < 8; col++) {
      const int step = row * 8 + col;
      const int x = 4 + col * 24;
      const int y = 28 + row * 14;
      const bool sel = (step == s_sel_step);
      const bool play = seq_running() && step == phc;
      const bool muted = seq_step_muted(step);
      M5.Display.fillRect(x, y - 2, 23, 12, sel ? TFT_NAVY : TFT_BLACK);
      M5.Display.setCursor(x, y);
      if (muted) {
        M5.Display.setTextColor(sel ? TFT_WHITE : TFT_RED,
                                sel ? TFT_NAVY : TFT_BLACK);
        M5.Display.print("---");
      } else {
        M5.Display.setTextColor(play ? TFT_YELLOW
                                     : (sel ? TFT_WHITE : TFT_GREENYELLOW),
                                sel ? TFT_NAVY : TFT_BLACK);
        M5.Display.printf("%+3d", (int)seq_step_offset(step, s_sel_osc));
      }
    }
  }

  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 62);
  M5.Display.print("spc/ent run   ,/. cursor ;. +-1st");
  M5.Display.setCursor(0, 72);
  M5.Display.print("y/u +-12  o scale  -/+ bpm");
  M5.Display.setCursor(0, 82);
  M5.Display.print("r rest  f gate  [/] pat  keys=root");
  M5.Display.setCursor(0, 92);
  M5.Display.print("a ALL-edit  sh+,/. root +-1oct");
  M5.Display.setCursor(0, 102);
  M5.Display.print("p+NN pat jump   w save");
}

// ------------------------------------------------------------------
// FX page (event-driven redraw, no scrolling)
// ------------------------------------------------------------------
static void draw_fx_page() {
  s_fx_dirty = false;

  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setCursor(0, 0);
  M5.Display.print("FX           TAB=page");

  static const char *kOctName[2] = { "off", "+1 all" };
  M5.Display.setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  M5.Display.setCursor(0, 16);
  M5.Display.printf("octaver  %s", kOctName[synth_octaver()]);

  M5.Display.setTextColor(synth_crush_bits() < 16 ? TFT_GREENYELLOW : TFT_DARKGREY,
                          TFT_BLACK);
  M5.Display.setCursor(0, 30);
  if (synth_crush_bits() < 16) M5.Display.printf("crusher %d bits", synth_crush_bits());
  else                         M5.Display.print("crusher off");

  M5.Display.setTextColor(synth_crush_hold() > 1 ? TFT_GREENYELLOW : TFT_DARKGREY,
                          TFT_BLACK);
  M5.Display.setCursor(0, 44);
  if (synth_crush_hold() > 1) M5.Display.printf("hold    %d smpl", synth_crush_hold());
  else                        M5.Display.print("hold    off");

  // v1.3 gate-LFO (tempo-synced volume): rate, wave, depth
  M5.Display.setCursor(0, 58);
  const int lfo_rate = seq_gate_lfo_rate();
  if (lfo_rate == 0) {
    M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
    M5.Display.print("gateLFO off");
  } else {
    static const char *const kLfoWaveName[2] = { "saw", "inv" };
    M5.Display.setTextColor(TFT_GREENYELLOW, TFT_BLACK);
    M5.Display.printf("gateLFO %-4s %-3s %d%%", seq_gate_lfo_rate_name(lfo_rate),
                      kLfoWaveName[seq_gate_lfo_wave() ? 1 : 0],
                      seq_gate_lfo_amount() * 25);
  }

  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 76);
  M5.Display.print("o octaver   ;/. bits +-1");
  M5.Display.setCursor(0, 86);
  M5.Display.print(",/. hold +-1  (shift x4/x8)");
  M5.Display.setCursor(0, 96);
  M5.Display.print("l rate  k wave  j amount");
}

// ------------------------------------------------------------------
// SONG page (event-driven redraw, no scrolling)
// ------------------------------------------------------------------
static void draw_song_page() {
  s_song_dirty = false;

  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setCursor(0, 0);
  M5.Display.print("SONG         TAB=page");
  if (s_saved_at && millis() - s_saved_at < 2000) {
    M5.Display.setTextColor(s_saved_label[0] == 'F' ? TFT_RED : TFT_GREEN,
                            TFT_BLACK);
    M5.Display.printf(" %s", s_saved_label);
  }

  // slot viewport: 2 rows x 8 cells of the 32-slot chain; the view follows
  // the cursor (slots 17-32 live on the second page). Each cell shows the
  // slot's pattern number (-- = empty). navy bg = cursor, yellow = the
  // slot playing now (when on this page).
  const int base = (s_sel_slot / 16) * 16;
  const int pos = seq_song_pos();
  for (int row = 0; row < 2; row++) {
    for (int col = 0; col < 8; col++) {
      const int slot = base + row * 8 + col;
      const int x = 4 + col * 29;
      const int y = 14 + row * 14;
      const bool sel = (slot == s_sel_slot);
      const bool play = (pos >= 0 && slot == pos);
      M5.Display.fillRect(x, y - 2, 28, 12, sel ? TFT_NAVY : TFT_BLACK);
      M5.Display.setCursor(x, y);
      const int pat = seq_song_get_slot(slot);
      M5.Display.setTextColor(play ? TFT_YELLOW
                                   : (sel ? TFT_WHITE
                                          : (pat ? TFT_GREENYELLOW : TFT_DARKGREY)),
                              sel ? TFT_NAVY : TFT_BLACK);
      if (pat) M5.Display.printf("%02d", pat);
      else     M5.Display.print("--");
    }
  }

  M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.setCursor(0, 44);
  M5.Display.printf("loop %s  pos %s  %02d-%02d",
                    seq_song_loop() ? "on " : "off",
                    pos >= 0 ? (String("slot ") + (pos + 1)).c_str() : "-",
                    base + 1, base + 16);

  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 62);
  M5.Display.print("spc/ent run  o loop  w save");
  M5.Display.setCursor(0, 72);
  M5.Display.print("e wav  n new  ,/. slot  ;/. pat");
}

// ------------------------------------------------------------------
// SD page: named file browser (patterns / songs sections); ENTER loads,
// w saves under a new name
// ------------------------------------------------------------------
static void draw_sd_page() {
  s_sd_dirty = false;

  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setCursor(0, 0);
  M5.Display.print("SD      ");
  if (s_sd_flash[0] && millis() - s_sd_flash_at < 2000) {
    M5.Display.setTextColor(s_sd_flash[0] == 'F' ? TFT_RED : TFT_GREEN,
                            TFT_BLACK);
    M5.Display.printf("%-7s", s_sd_flash);
  } else {
    M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
    M5.Display.print(sd_mounted() ? "mounted " : "no card ");
  }
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.print("TAB=page");

  // keep the cursor in the visible window (worst case a section header
  // pushes one row out — cosmetic, acceptable). Never below 0: a
  // negative scroll once made the loop read out of bounds (garbage rows).
  if (s_sd_scroll < 0) s_sd_scroll = 0;
  if (s_sel_sd < s_sd_scroll) s_sd_scroll = s_sel_sd;
  if (s_sel_sd > s_sd_scroll + kSdRows - 2)
    s_sd_scroll = s_sel_sd - (kSdRows - 2);

  // one list, two sections: a header row is drawn right before each
  // section's first entry when it falls inside the window
  int screen_row = 0;
  for (int idx = s_sd_scroll; idx < s_sd_n && screen_row < kSdRows; idx++) {
    const bool section_start = (idx == 0) || (idx == s_sd_pat_n);
    if (section_start) {
      const int hy = 12 + screen_row * 13;
      M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
      M5.Display.setCursor(4, hy);
      M5.Display.printf("%s", idx == 0 ? "PATTERNS" : "SONGS");
      screen_row++;
      if (screen_row >= kSdRows) break;
    }
    const int y = 12 + screen_row * 13;
    const bool sel = (idx == s_sel_sd);
    M5.Display.fillRect(0, y - 2, M5.Display.width(), 12,
                        sel ? TFT_NAVY : TFT_BLACK);
    M5.Display.setCursor(4, y);
    // show the tail of long names (they are <= 30 chars + ".json")
    char shown[27];
    const char *nm = s_sd_list[idx].name;
    const int len = strlen(nm);
    snprintf(shown, sizeof(shown), "%s", len > 25 ? nm + (len - 25) : nm);
    M5.Display.setTextColor(sel ? TFT_WHITE : TFT_GREENYELLOW,
                            sel ? TFT_NAVY : TFT_BLACK);
    M5.Display.printf("%-26s", shown);
    M5.Display.setTextColor(sel ? TFT_WHITE : TFT_DARKGREY,
                            sel ? TFT_NAVY : TFT_BLACK);
    M5.Display.printf("%6ub", s_sd_list[idx].size);
    screen_row++;
  }
  if (s_sd_n == 0) {
    M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
    M5.Display.setCursor(4, 24);
    M5.Display.print(s_sd_pat_n < 0 ? "no card" : "no files");
  }

  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 124);
  M5.Display.print("ent load  w pat  s song  u usb");
}

// ------------------------------------------------------------------
// "new project" confirmation screen (modal): big yellow !, ENTER erases
// ------------------------------------------------------------------
static void draw_newproj() {
  M5.Display.fillScreen(TFT_BLACK);

  // the big yellow exclamation mark
  M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.setTextSize(9);
  M5.Display.setCursor(4, 24);
  M5.Display.print("!");
  M5.Display.setTextSize(1);

  M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.setCursor(64, 12);
  M5.Display.print("NEW PROJECT");
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setCursor(64, 28);
  M5.Display.print("Erases ALL 50 patterns");
  M5.Display.setCursor(64, 40);
  M5.Display.print("and the song from FLASH");
  M5.Display.setCursor(64, 52);
  M5.Display.print("(factory settings back).");
  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(64, 72);
  M5.Display.print("The SD card is untouched.");

  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 124);
  M5.Display.print("ENT erase   ` / esc cancel");
}

// ------------------------------------------------------------------
// Name entry (modal) and WAV export progress screens
// ------------------------------------------------------------------
static void draw_wav_naming() {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setCursor(0, 0);
  if (s_naming == 2)      M5.Display.print("PATTERN SAVE     name");
  else if (s_naming == 3) M5.Display.print("SONG SAVE        name");
  else                    M5.Display.print("SONG EXPORT      name");

  // input line, size 2 (max ~19 chars visible: show the tail)
  char shown[24];
  const int len = strlen(s_wav_name);
  const int cut = len > 18 ? len - 18 : 0;
  snprintf(shown, sizeof(shown), "%s_", s_wav_name + cut);
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setTextSize(2);
  M5.Display.setCursor(0, 20);
  M5.Display.print(shown);
  M5.Display.setTextSize(1);

  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 56);
  M5.Display.print("a-z 0-9 type   DEL erase");
  M5.Display.setCursor(0, 68);
  M5.Display.print("ENT save   ` cancel");
  M5.Display.setCursor(0, 92);
  M5.Display.print("blank = pattern_/songproject_<GUID>");
}

static void draw_export_screen() {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setCursor(0, 0);
  M5.Display.print("SONG EXPORT");

  M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.setTextSize(4);
  M5.Display.setCursor(4, 16);
  M5.Display.printf("%d%%", wav_export_progress());
  M5.Display.setTextSize(1);
  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 48);
  M5.Display.print(wav_export_pass() == 1
                       ? "pass 1/2: peak scan (no bytes yet)"
                       : "pass 2/2: writing (normalized)");

  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setCursor(0, 58);
  M5.Display.print(wav_export_name());
  M5.Display.setCursor(0, 70);
  M5.Display.printf("%.1f MB written", (double)wav_export_bytes() / 1000000.0);

  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 124);
  M5.Display.print("` or fn+esc = abort");
}

// ------------------------------------------------------------------
// USB drive mode screen (modal): the card is a PC drive; reset to exit
// ------------------------------------------------------------------
static void draw_usb_drive_screen() {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setCursor(0, 0);
  M5.Display.print("USB DRIVE MODE");

  M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
  M5.Display.setCursor(0, 20);
  M5.Display.print("The SD card is on your PC");
  M5.Display.setCursor(0, 32);
  M5.Display.print("as a removable drive.");

  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setCursor(0, 56);
  M5.Display.print("Copy the /card-synth/ files");
  M5.Display.setCursor(0, 68);
  M5.Display.print("(e.g. badending.wav), safely");
  M5.Display.setCursor(0, 80);
  M5.Display.print("eject, then RESET the device");
  M5.Display.setCursor(0, 92);
  M5.Display.print("to return to the synth.");

  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5.Display.setCursor(0, 120);
  M5.Display.print("(serial monitor offline now)");
}

// ------------------------------------------------------------------
// battery indicator (v1.2): top-right of every page. Drawn after each
// page pass with an opaque background, so page redraws never wipe it.
// Green > 30 %, yellow > 15 %, red at or below 15 %; nothing shown when
// the reading is unavailable.
// ------------------------------------------------------------------
static void draw_battery() {
  M5.Display.fillRect(212, 0, 28, 13, TFT_BLACK);
  if (s_battery < 0) return;   // unsupported / not read yet: keep it dark
  M5.Display.setCursor(214, 4);
  const uint32_t color = s_battery > 30 ? TFT_GREEN
                          : (s_battery > 15 ? TFT_YELLOW : TFT_RED);
  M5.Display.setTextColor(color, TFT_BLACK);
  M5.Display.printf("%d%%", s_battery);
}

// ------------------------------------------------------------------
static void draw_status() {
  // boot hold: keep the splash / WDT dump readable for a moment
  static bool s_boot_hold = true;
  if (s_boot_hold) {
    if (millis() < 2500) return;
    s_boot_hold = false;
    s_play_dirty = s_seq_dirty = s_patch_dirty = s_fx_dirty = s_song_dirty = s_sd_dirty = true;
  }

  // WAV export modals take over the screen completely
  if (s_usb_drive)         { draw_usb_drive_screen(); return; }
  if (s_newproj)           { draw_newproj(); return; }
  if (s_naming)            { draw_wav_naming(); return; }
  if (wav_export_active()) { draw_export_screen(); return; }

  if (s_page == PAGE_PLAY) {
    draw_play_status();
  } else if (s_page == PAGE_SEQ) {
    // the playhead highlight must track playback while the page is open
    if (s_seq_dirty || seq_running()) draw_seq_page();
  } else if (s_page == PAGE_FX) {
    if (s_fx_dirty) draw_fx_page();
  } else if (s_page == PAGE_SONG) {
    if (s_song_dirty || seq_song_playing()) draw_song_page();
  } else if (s_page == PAGE_SD) {
    if (s_sd_dirty) draw_sd_page();
  } else if (s_patch_dirty) {
    draw_patch_page();
  }

  draw_battery();   // top-right of every page, modals included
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
    seq_tamper_check();
    const AudioStats &s = audio_core_stats();
    uint32_t isr = 0, ev = 0, pass = 0, ovf = 0;
    M5Cardputer.Keyboard.readerStats(isr, ev, pass, ovf);
    bool tca_ok = M5.In_I2C.scanID(0x34);   // TCA8418 keyboard controller
    bool es_ok  = M5.In_I2C.scanID(0x18);   // ES8311 codec
    s_batt_at = now;
    s_battery = M5.Power.getBatteryLevel(); // battery percent refresh
    Serial.printf("[hb] t=%lu held=%d seq=%s song=%s p%02d s%d underrun=%u load=%.1f%% max=%.1f%% ui_gap=%u kbd isr=%u ev=%u pass=%u ovf=%u i2c tca=%d es=%d bat=%d g=%d lfo=%s usb=att%d run%d lock%d bpm%d clk%u sta%u stp%u err%u\n",
                  (unsigned long)now, synth_note_stack_size(),
                  seq_running() ? "run" : "off",
                  seq_song_playing() ? (seq_song_loop() ? "loop" : "play") : "off",
                  seq_pattern() + 1, seq_playhead() + 1,
                  s.underruns, s.load_pct, s.load_pct_max, (unsigned)max_gap,
                  (unsigned)isr, (unsigned)ev, (unsigned)pass, (unsigned)ovf,
                  (int)tca_ok, (int)es_ok, s_battery, seq_gate() ? 50 : 100,
                  seq_gate_lfo_rate_name(seq_gate_lfo_rate()),
                  (int)usb_midi_attached(), (int)usb_midi_master_running(),
                  (int)usb_midi_locked(), usb_midi_bpm_x100(),
                  (unsigned)usb_midi_diag::clocks(),
                  (unsigned)usb_midi_diag::starts(),
                  (unsigned)usb_midi_diag::stops(),
                  (unsigned)usb_midi_diag::xfer_errors());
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

  // 'q'/'i' arm the USB-MIDI host/device roles (serial mode is the boot
  // default, so the USB-Serial-JTAG monitor and reflash stay available
  // any time); the gadget tracks its host's configure/unconfigure here
  midi_gadget_poll();

  phase(LP_DRAW);
  // end of the 2 s SAVED flash: force one redraw of the affected page so
  // the label disappears without waiting for another user event
  if (s_saved_at && millis() - s_saved_at >= 2000) {
    s_saved_at = 0;
    if (s_page == PAGE_SEQ)  s_seq_dirty = true;
    if (s_page == PAGE_SONG) s_song_dirty = true;
  }
  // end of the SD-page SAVED/LOADED/FAILED flash
  if (s_sd_flash_at && millis() - s_sd_flash_at >= 2000) {
    s_sd_flash_at = 0;
    if (s_page == PAGE_SD) s_sd_dirty = true;
  }
  // WAV export pump: one ~4 KB buffer per pass keeps the loop responsive;
  // on completion the flash label lands on the SONG page header
  if (wav_export_active()) {
    if (wav_export_tick()) sd_flash(wav_export_failed() ? "FAILED" : "SAVED");
  }
  // pattern quick-jump entry ('p' + two digits) times out after 3 s
  if (s_pat_entry && millis() - s_pat_entry_at > 3000) {
    s_pat_entry = 0;
    s_seq_dirty = true;
  }
  static uint32_t last = 0;
  // faster refresh while something is playing (playhead / note / VU)
  const bool playing = seq_running() || seq_song_playing();
  const bool fast_page =
      (s_page == PAGE_SEQ || s_page == PAGE_PLAY || s_page == PAGE_SONG ||
       s_page == PAGE_SD);
  if (millis() - last > (playing && fast_page ? 100 : 200)) {
    last = millis();
    draw_status();
  }

  phase(LP_DELAY);
  delay(2);
}
