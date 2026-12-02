#include "sequencer.h"

#include "synth_engine.h"
#include "audio_core.h"
#include "usb_midi.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include <Preferences.h>
#include <string.h>
#include <Arduino.h>   // Serial (tamper report)

namespace cardsynth {

// ------------------------------------------------------------------
// state
// ------------------------------------------------------------------
static void master_clk_task(void *);   // emitter task (defined below)

struct Pattern {
  int8_t   offsets[kStepCount][kOscCount];  // per-step, per-osc semitones
  uint16_t mute;                            // bit per step: rest (no sound)
  uint8_t  root;                            // root when no key is held
};

static Pattern s_patterns[kPatternCount];
static Pattern s_shadow[kPatternCount];   // pristine copy: tamper detection

static void shadow_sync(int idx) { s_shadow[idx] = s_patterns[idx]; }
static int  s_pattern = 0;
static int  s_scale   = 4;                  // 1/16 (default per spec)
static float s_bpm    = 120.0f;
static bool s_running = false;

static int     s_step     = 0;              // next step to fire
static int     s_playhead = -1;             // last fired step (for the UI)
static uint64_t s_next_us = 0;              // esp_timer us of the next step
// 64-bit state is touched from two tasks (UI setters vs render-task
// clock); this spinlock only guards the 64-bit timing words
static portMUX_TYPE s_seq_mux = portMUX_INITIALIZER_UNLOCKED;

// ------------------------------------------------------------------
// USB-MIDI slave mode (Phase 7): while a master drives us (s_ext), the
// steps fire on its timing clocks and the internal clock is frozen.
// The master's first clock after START/CONTINUE marks the start of the
// arming step; each subsequent boundary lands after 6 clocks per 16th
// (scaled: one step = 16/scaleDen MIDI 16ths = 6*16/scaleDen clocks).
// ------------------------------------------------------------------
static bool s_ext = false;                  // master drives the steps now
static bool s_first_clock = false;          // arm: next clock fires the step
static int  s_clk = 0;                      // clocks since the last boundary

// song mode: chain of up to kSongSlots patterns (0 = empty slot, 1..50 =
// pattern)
static uint8_t s_song[kSongSlots];
static bool    s_song_loop   = false;
static bool    s_song_mode   = false;       // playing the song (vs one pattern)
static int     s_song_pos    = -1;          // current song slot
// chain end without loop: the final step has fired but must ring for its
// full duration before the release — one silent tail step, then stop
static bool    s_song_tail   = false;

static const int        kScaleDen[5]  = { 1, 2, 4, 8, 16 };
static const char *const kScaleName[5] = { "1/1", "1/2", "1/4", "1/8", "1/16" };

void seq_init() {
  for (int i = 0; i < kPatternCount; i++) {
    memset(&s_patterns[i], 0, sizeof(Pattern));
    s_patterns[i].root = 60;                 // C4 default root
    shadow_sync(i);
  }
  s_pattern = 0;
  s_scale = 4;
  s_bpm = 120.0f;
  s_running = false;
  s_song_mode = false;
  s_song_pos = -1;
  s_song_tail = false;
  for (int i = 0; i < kSongSlots; i++) s_song[i] = 0;
  s_song_loop = false;
  s_next_us = 0;
  s_ext = false;
  s_first_clock = false;
  s_clk = 0;
  if (xTaskCreatePinnedToCore(master_clk_task, "midi-clk", 3072, nullptr,
                              /*prio*/ 4, nullptr, /*core*/ 0) != pdPASS) {
    Serial.println("[seq] midi-clk task FAILED");
  }
}

// ------------------------------------------------------------------
static uint64_t step_duration_us() {
  const float beats = 4.0f / (float)kScaleDen[s_scale];
  return (uint64_t)(60.0e6f / s_bpm * beats);
}

// ------------------------------------------------------------------
// external clock helpers
static void fire_step(int step);
static bool song_advance();

static int ext_clocks_per_step() {
  // one step = 16/scaleDen MIDI 16ths; 24 clocks per quarter, 6 per 16th
  return 6 * kStepCount / kScaleDen[s_scale];
}

static int spp16_per_step() {
  // song position pointer counts MIDI 16ths (1/1 step = 16 of them)
  return kStepCount / kScaleDen[s_scale];
}

static void ext_transport_start(int step, int song_slot) {
  portENTER_CRITICAL(&s_seq_mux);
  if (s_song_mode) {    if (song_slot >= 0) {
      s_song_pos = song_slot;
      s_pattern = s_song[song_slot] - 1;
    } else {
      // plain master START: the chain plays from the first filled slot
      int n = 0;
      while (n < kSongSlots && s_song[n] == 0) n++;
      if (n < kSongSlots) {
        s_song_pos = n;
        s_pattern = s_song[n] - 1;
      } else {
        s_song_mode = false;
      }
    }
  } else {
    s_song_pos = -1;
  }
  s_step = step;
  s_playhead = -1;
  s_song_tail = false;
  s_next_us = (uint64_t)esp_timer_get_time();   // re-anchor the internal clock
  s_running = true;
  portEXIT_CRITICAL(&s_seq_mux);
  s_ext = true;
  s_first_clock = true;
  s_clk = 0;
}

static void ext_transport_stop() {
  s_ext = false;
  s_first_clock = false;
  s_clk = 0;
  portENTER_CRITICAL(&s_seq_mux);
  s_running = false;
  s_next_us = (uint64_t)esp_timer_get_time();   // re-anchor the internal clock
  portEXIT_CRITICAL(&s_seq_mux);
  synth_seq_release();
  s_playhead = -1;
}

static void ext_fire_step() {
  if (s_song_tail) {
    // the final step rang for its full duration: stop cleanly
    s_song_tail = false;
    ext_transport_stop();
    return;
  }
  fire_step(s_step);
  s_step++;
  if (s_step >= kStepCount) {
    s_step = 0;
    if (s_song_mode && !song_advance()) {
      s_song_tail = true;   // no loop: let the last step ring out first
    }
  }
}

// consume the transport event queue (runs on the render task from seq_tick)
static void midi_pump() {
  const bool master = usb_midi_master_on();
  MidiEvType ev;
  while (usb_midi_next_event(&ev)) {
    // master mode: the sequencer is the transport source — drain the
    // queue but ignore every incoming event (mutual exclusion)
    if (master) continue;
    switch (ev) {
      case MIDI_EV_START: {
        // master START: the song chain wins when it has content (plays
        // from the first filled slot), else the currently selected pattern
        int n = 0;
        while (n < kSongSlots && s_song[n] == 0) n++;
        portENTER_CRITICAL(&s_seq_mux);
        s_song_mode = (n < kSongSlots);
        portEXIT_CRITICAL(&s_seq_mux);
        ext_transport_start(0, n < kSongSlots ? n : -1);
        break;
      }
      case MIDI_EV_STOP:
        if (s_ext) ext_transport_stop();
        break;
      case MIDI_EV_CONTINUE: {
        // SPP + CONTINUE resumes at the song position
        const int spp = usb_midi_take_spp();
        int step = 0, slot = -1;
        if (spp >= 0) {
          const int whole = spp / spp16_per_step();
          step = whole % kStepCount;
          if (s_song_mode) {
            int filled[kSongSlots];
            int nf = 0;
            for (int i = 0; i < kSongSlots; i++)
              if (s_song[i]) filled[nf++] = i;
            if (nf > 0) slot = filled[(whole / kStepCount) % nf];
          }
        }
        ext_transport_start(step, slot);
        break;
      }
      case MIDI_EV_CLOCK:
        if (!s_ext) break;   // idle clocks: tempo is still measured
        if (s_first_clock) {
          // the master's first clock marks the start of the armed step
          s_first_clock = false;
          s_clk = 0;
          ext_fire_step();
          break;
        }
        if (++s_clk >= ext_clocks_per_step()) {
          s_clk = 0;
          ext_fire_step();
        }
        break;
    }
  }
  // auto fallback: master detached -> back to the internal clock
  if (!master && s_ext && !usb_midi_attached()) ext_transport_stop();
}

// ------------------------------------------------------------------
// MIDI master (out): a dedicated emitter task derives 24 clocks/quarter
// (plus START/STOP) from the internal transport and pushes them to the
// armed USB sink (usb_midi). 1 ms scheduling granularity is inside the
// slave's smoothed tempo-lock tolerance.
// ------------------------------------------------------------------
static void master_clk_task(void *) {
  bool prev = false;
  uint64_t next_clk = 0;   // esp_timer us of the next F8
  for (;;) {
    const bool on = usb_midi_master_on();
    // internal transport only: the slave path (s_ext) is frozen while
    // master mode is on, but keep the guard for role mid-flight changes
    const bool run = on && s_running && !s_ext;
    const uint64_t now = (uint64_t)esp_timer_get_time();

    if (run && !prev) {
      // START + an immediate first clock: both slave flavours fire their
      // first step ON the first clock after START
      usb_midi_master_transport_start();
      usb_midi_master_clock();
      next_clk = now + 60000000.0 / (double)seq_internal_bpm() / 24.0;
    } else if (!run && prev) {
      usb_midi_master_transport_stop();
    }
    prev = run;

    if (run) {
      const double interval = 60000000.0 / (double)seq_internal_bpm() / 24.0;
      int guard = 0;
      while ((int64_t)(now - next_clk) >= 0 && guard++ < 8) {
        usb_midi_master_clock();
        next_clk += interval;
      }
      // tempo change or stall: re-anchor instead of bursting
      if ((int64_t)(now - next_clk) > (int64_t)(interval * 2.0))
        next_clk = now + interval;
    }
    vTaskDelay(pdMS_TO_TICKS(1));
  }
}

bool seq_master_transport_running() { return s_running && !s_ext; }
float seq_internal_bpm() { return s_bpm; }

static void fire_step(int step) {
  const Pattern &p = s_patterns[s_pattern];
  s_playhead = step;
  if (p.mute & (uint16_t)(1u << step)) {
    synth_seq_release();               // rest: sequencer gate off, no retune
    return;
  }
  for (int o = 0; o < kOscCount; o++)
    synth_set_osc_offset(o, p.offsets[step][o]);

  // a held key overrides the pattern root (live)
  const uint8_t root = (synth_note_stack_size() > 0)
                         ? synth_current_note() : p.root;
  synth_seq_trigger(root);
}

// advance to the next filled song slot (order 0..kSongSlots-1, optional
// loop); returns false when the chain ends without looping
// returns false when the chain ends without looping

void seq_tick() {
  // USB-MIDI master transport first: it can start/stop/reposition us and,
  // while it drives (s_ext), it owns the steps completely.
  midi_pump();
  if (s_ext) return;

  if (!s_running) return;
  const uint64_t now = (uint64_t)esp_timer_get_time();
  const uint64_t dur = step_duration_us();

  int due = 0;
  portENTER_CRITICAL(&s_seq_mux);
  uint64_t next = s_next_us;
  while ((int64_t)(now - next) >= 0 && due < 8) {
    next += dur;
    due++;
  }
  // resync if we fell hopelessly behind (stall, debugger, boot spike)
  if ((int64_t)(now - next) > (int64_t)dur) next = now;
  s_next_us = next;
  portEXIT_CRITICAL(&s_seq_mux);

  // fire outside the lock: engine writes must not run in a spinlock
  while (due--) {
    if (s_song_tail) {
      // the final step has now rung for its full duration: stop cleanly
      s_song_tail = false;
      s_running = false;
      synth_seq_release();
      s_song_pos = -1;
      s_playhead = -1;
      break;
    }
    fire_step(s_step);
    s_step++;
    if (s_step >= kStepCount) {
      s_step = 0;
      if (s_song_mode && !song_advance()) {
        // end of the chain, no loop: the final step must ring out for its
        // full duration before the release — one silent tail step
        s_song_tail = true;
      }
    }
  }
}

// advance to the next filled song slot (order 0..kSongSlots-1, optional
// loop); returns false when the chain ends without looping
static bool song_advance() {
  int n = s_song_pos + 1;
  while (n < kSongSlots && s_song[n] == 0) n++;
  if (n >= kSongSlots && s_song_loop) {
    n = 0;
    while (n < kSongSlots && s_song[n] == 0) n++;
  }
  if (n >= kSongSlots) return false;
  s_song_pos = n;
  s_pattern = s_song[n] - 1;     // edits follow what is heard
  return true;
}

// ------------------------------------------------------------------
void seq_run(bool run) {
  if (run) {
    portENTER_CRITICAL(&s_seq_mux);
    s_song_mode = false;                 // single-pattern mode wins
    s_step = 0;
    s_playhead = -1;
    s_song_tail = false;
    s_next_us = (uint64_t)esp_timer_get_time();
    s_running = true;
    portEXIT_CRITICAL(&s_seq_mux);
  } else {
    s_running = false;
    synth_seq_release();
    s_playhead = -1;
  }
}

bool seq_running() { return s_running; }

// ------------------------------------------------------------------
// user transport: SPACE / ENTER. With a USB-MIDI master attached these
// become a join/arm: the pattern (or the armed song) plays under the
// master's clock, starting on its next step boundary; the master's own
// START/STOP always take over regardless.
void seq_user_run(bool run) {
  if (!run) {
    if (s_ext) ext_transport_stop();
    else seq_run(false);
    return;
  }
  // master mode: SPACE starts the internal transport — the emitter task
  // broadcasts it (START + clocks) to the slave
  if (usb_midi_master_on()) {
    seq_run(true);
    return;
  }
  if (usb_midi_attached()) {
    if (s_ext) return;             // already slaving to the master
    ext_transport_start(0, -1);    // join: first step on the next clock
    return;
  }
  seq_run(true);
}

bool seq_user_song_run(bool run) {
  if (!run) {
    if (s_ext) {
      ext_transport_stop();
      return true;
    }
    return seq_song_run(false);
  }
  if (usb_midi_master_on()) {
    return seq_song_run(true);     // master: the song runs on our clock
  }
  if (usb_midi_attached()) {
    if (s_ext) return true;
    int n = 0;
    while (n < kSongSlots && s_song[n] == 0) n++;
    if (n >= kSongSlots) return false;      // nothing chained
    portENTER_CRITICAL(&s_seq_mux);
    s_song_mode = true;
    portEXIT_CRITICAL(&s_seq_mux);
    ext_transport_start(0, -1);    // plays on the master's next START
    return true;
  }
  return seq_song_run(true);
}

// ------------------------------------------------------------------
// song mode
void seq_song_set_slot(int slot, int pattern) {
  if (slot < 0 || slot >= kSongSlots) return;
  if (pattern < 0) pattern = 0;
  if (pattern > kPatternCount) pattern = kPatternCount;
  s_song[slot] = (uint8_t)pattern;
}

int seq_song_get_slot(int slot) {
  return (slot >= 0 && slot < kSongSlots) ? s_song[slot] : 0;
}

void seq_song_set_loop(bool loop) { s_song_loop = loop; }
bool seq_song_loop() { return s_song_loop; }

bool seq_song_run(bool run) {
  if (run) {
    int n = 0;
    while (n < kSongSlots && s_song[n] == 0) n++;
    if (n >= kSongSlots) return false;            // nothing chained
    portENTER_CRITICAL(&s_seq_mux);
    s_song_mode = true;
    s_song_pos = n;
    s_pattern = s_song[n] - 1;
    s_step = 0;
    s_playhead = -1;
    s_song_tail = false;
    s_next_us = (uint64_t)esp_timer_get_time();
    s_running = true;
    portEXIT_CRITICAL(&s_seq_mux);
  } else {
    portENTER_CRITICAL(&s_seq_mux);
    s_song_mode = false;
    s_song_pos = -1;
    s_running = false;
    s_song_tail = false;
    portEXIT_CRITICAL(&s_seq_mux);
    synth_seq_release();
    s_playhead = -1;
  }
  return true;
}

bool seq_song_playing() { return s_song_mode && s_running; }
int  seq_song_pos() { return s_song_mode ? s_song_pos : -1; }

void seq_set_bpm(float bpm) {
  if (bpm < 20.0f)   bpm = 20.0f;
  if (bpm > 300.0f)  bpm = 300.0f;
  s_bpm = bpm;
}
float seq_bpm() {
  // while a USB-MIDI master is synced, its measured tempo is only borrowed
  // (the user's own tempo stays untouched underneath)
  if (usb_midi_attached() && usb_midi_locked())
    return (float)usb_midi_bpm_x100() / 100.0f;
  return s_bpm;
}

void seq_set_pattern(int index) {
  if (index < 0) index = 0;
  if (index >= kPatternCount) index = kPatternCount - 1;
  s_pattern = index;
}
int seq_pattern() { return s_pattern; }

void seq_set_scale(int index) {
  if (index < 0) index = 0;
  if (index > 4) index = 4;
  s_scale = index;
  s_clk = 0;   // external clock: resync the boundary counter
}
int seq_scale() { return s_scale; }
const char *seq_scale_name(int index) {
  return (index >= 0 && index <= 4) ? kScaleName[index] : kScaleName[4];
}

void seq_set_step_offset(int step, int osc, int8_t semitones) {
  if (step < 0 || step >= kStepCount) return;
  if (osc < 0 || osc >= kOscCount) return;
  if (semitones < kOffsetMin) semitones = kOffsetMin;
  if (semitones > kOffsetMax) semitones = kOffsetMax;
  s_patterns[s_pattern].offsets[step][osc] = semitones;
  shadow_sync(s_pattern);
}

void seq_set_step_offset_all(int step, int delta) {
  if (step < 0 || step >= kStepCount) return;
  for (int o = 0; o < kOscCount; o++) {
    int off = (int)s_patterns[s_pattern].offsets[step][o] + delta;
    if (off < kOffsetMin) off = kOffsetMin;
    if (off > kOffsetMax) off = kOffsetMax;
    s_patterns[s_pattern].offsets[step][o] = (int8_t)off;
  }
  shadow_sync(s_pattern);
}

// ------------------------------------------------------------------
// per-slot access for the SD import/export
static int8_t clamp_off(int v) {
  if (v < kOffsetMin) return (int8_t)kOffsetMin;
  if (v > kOffsetMax) return (int8_t)kOffsetMax;
  return (int8_t)v;
}

int8_t seq_pat_step_offset(int slot, int step, int osc) {
  if (slot < 0 || slot >= kPatternCount) return 0;
  if (step < 0 || step >= kStepCount) return 0;
  if (osc < 0 || osc >= kOscCount) return 0;
  return s_patterns[slot].offsets[step][osc];
}

bool seq_pat_step_muted(int slot, int step) {
  if (slot < 0 || slot >= kPatternCount) return false;
  if (step < 0 || step >= kStepCount) return false;
  return (s_patterns[slot].mute & (uint16_t)(1u << step)) != 0;
}

uint8_t seq_pat_root(int slot) {
  return (slot >= 0 && slot < kPatternCount) ? s_patterns[slot].root : 60;
}

void seq_pat_set_step_offset(int slot, int step, int osc, int8_t v) {
  if (slot < 0 || slot >= kPatternCount) return;
  if (step < 0 || step >= kStepCount) return;
  if (osc < 0 || osc >= kOscCount) return;
  s_patterns[slot].offsets[step][osc] = clamp_off(v);
  shadow_sync(slot);
}

void seq_pat_set_step_mute(int slot, int step, bool muted) {
  if (slot < 0 || slot >= kPatternCount) return;
  if (step < 0 || step >= kStepCount) return;
  if (muted) s_patterns[slot].mute |=  (uint16_t)(1u << step);
  else       s_patterns[slot].mute &= ~(uint16_t)(1u << step);
  shadow_sync(slot);
}

void seq_pat_set_root(int slot, uint8_t note) {
  if (slot < 0 || slot >= kPatternCount) return;
  s_patterns[slot].root = note;
  shadow_sync(slot);
}

const void *seq_pattern_ptr() { return &s_patterns[s_pattern]; }

// tamper check: report any byte of the pattern bank that changed without
// going through a setter (called from the UI heartbeat)
void seq_tamper_check() {
  for (int p = 0; p < kPatternCount; p++) {
    if (memcmp(&s_patterns[p], &s_shadow[p], sizeof(Pattern)) == 0) continue;
    const uint8_t *a = (const uint8_t *)&s_patterns[p];
    const uint8_t *b = (const uint8_t *)&s_shadow[p];
    char det[200]; int n = 0;
    n += snprintf(det, sizeof(det), "[seq] TAMPER p%d @0x%08x:",
                  p + 1, (unsigned)(uintptr_t)&s_patterns[p]);
    for (int i = 0; i < (int)sizeof(Pattern) && n < (int)sizeof(det) - 24; i++) {
      if (a[i] != b[i])
        n += snprintf(det + n, sizeof(det) - n, " b%d(%d->%d)",
                      i, (int)(int8_t)b[i], (int)(int8_t)a[i]);
    }
    Serial.println(det);
    shadow_sync(p);   // resync: report each corruption event once
  }
}

int8_t seq_step_offset(int step, int osc) {
  if (step < 0 || step >= kStepCount) return 0;
  if (osc < 0 || osc >= kOscCount) return 0;
  return s_patterns[s_pattern].offsets[step][osc];
}

void seq_set_root(uint8_t midi_note) {
  s_patterns[s_pattern].root = midi_note;
  shadow_sync(s_pattern);
}
uint8_t seq_root() { return s_patterns[s_pattern].root; }

void seq_toggle_mute(int step) {
  seq_set_mute(step, !seq_step_muted(step));
}

void seq_set_mute(int step, bool muted) {
  if (step < 0 || step >= kStepCount) return;
  if (muted) s_patterns[s_pattern].mute |=  (uint16_t)(1u << step);
  else       s_patterns[s_pattern].mute &= ~(uint16_t)(1u << step);
  shadow_sync(s_pattern);
}

bool seq_step_muted(int step) {
  if (step < 0 || step >= kStepCount) return false;
  return (s_patterns[s_pattern].mute & (uint16_t)(1u << step)) != 0;
}

int seq_playhead() { return s_playhead; }

// ------------------------------------------------------------------
// persistence: all 50 patterns in ONE NVS bank blob + config + song in NVS
// (written only on an explicit user save to spare flash wear; loaded once
// at boot). Legacy saves stored 10 per-pattern blobs ("pat0".."pat9");
// they are loaded once and dropped from NVS on the next save.
// CSY6: song chain grew to kSongSlots slots — old CSY5 configs fall back
// to defaults (song/patch/FX only; patterns live in the bank blob).
static constexpr uint32_t kCfgMagic = 0x43535936;   // "CSY6"
static bool s_nvs_legacy = false;   // loaded from the legacy patN format

struct SavedConfig {
  uint32_t magic;
  float    bpm;
  int32_t  scale;
  uint8_t  osc_type[kOscCount];
  int8_t   osc_offset[kOscCount];
  float    glide_ms;
  int32_t  octaver;
  int32_t  crush_bits;
  int32_t  crush_hold;
  uint8_t  song[kSongSlots];
  uint8_t  song_loop;
};

bool seq_nvs_save() {
  Preferences prefs;
  if (!prefs.begin("cardsynth", false)) return false;
  bool ok = true;
  ok = prefs.putBytes("bank", s_patterns, sizeof(s_patterns)) > 0;

  SavedConfig cfg = {};
  cfg.magic = kCfgMagic;
  cfg.bpm = s_bpm;
  cfg.scale = s_scale;
  for (int o = 0; o < kOscCount; o++) {
    cfg.osc_type[o] = (uint8_t)synth_osc_type(o);
    cfg.osc_offset[o] = synth_osc_offset(o);
  }
  cfg.glide_ms = synth_glide_ms();
  cfg.octaver = synth_octaver();
  cfg.crush_bits = synth_crush_bits();
  cfg.crush_hold = synth_crush_hold();
  for (int i = 0; i < kSongSlots; i++) cfg.song[i] = s_song[i];
  cfg.song_loop = s_song_loop ? 1 : 0;
  if (ok) ok = prefs.putBytes("cfg", &cfg, sizeof(cfg)) > 0;
  // legacy migration: the per-pattern blobs are dead weight once the bank
  // blob exists — drop them on this save
  if (ok && s_nvs_legacy) {
    for (int i = 0; i < 10; i++) prefs.remove(("pat" + String(i)).c_str());
    s_nvs_legacy = false;
    Serial.println("[nvs] legacy patN blobs removed (bank format now)");
  }
  prefs.end();
  return ok;
}

bool seq_nvs_load() {
  Preferences prefs;
  if (!prefs.begin("cardsynth", true)) return false;

  int loaded = 0;
  // bank blob first (50 patterns in one putBytes); legacy saves fall back
  // to the per-pattern pat0..pat9 blobs
  size_t nb = prefs.getBytes("bank", s_patterns, sizeof(s_patterns));
  if (nb == sizeof(s_patterns)) {
    loaded = kPatternCount;
    for (int i = 0; i < kPatternCount; i++) shadow_sync(i);
  } else {
    for (int i = 0; i < 10; i++) {
      Pattern p;
      size_t n = prefs.getBytes(("pat" + String(i)).c_str(), &p, sizeof(Pattern));
      if (n == sizeof(Pattern)) {
        s_patterns[i] = p;
        shadow_sync(i);
        loaded++;
      }
    }
    s_nvs_legacy = loaded > 0;
    if (s_nvs_legacy) Serial.println("[nvs] legacy patN blobs loaded");
  }

  SavedConfig cfg;
  size_t n = prefs.getBytes("cfg", &cfg, sizeof(cfg));
  const bool have_cfg = (n == sizeof(cfg)) && (cfg.magic == kCfgMagic);
  if (!have_cfg && n > 0)
    Serial.println("[nvs] old-format config ignored (CSY5) - song/patch/FX at defaults this boot");
  prefs.end();

  if (have_cfg) {
    seq_set_bpm(cfg.bpm);
    seq_set_scale(cfg.scale);
    for (int o = 0; o < kOscCount; o++) {
      synth_set_osc_type(o, (OscType)cfg.osc_type[o]);
      synth_set_osc_offset(o, cfg.osc_offset[o]);
    }
    synth_set_glide_ms(cfg.glide_ms);
    // old saves stored the +1/+2 bitmask (0..3); the octaver is now
    // per-osc +1 only — clamp 2/3 down to on
    int oct = cfg.octaver;
    if (oct < 0) oct = 0;
    if (oct > 1) oct = 1;
    synth_set_octaver(oct);
    synth_set_crush_bits(cfg.crush_bits);
    synth_set_crush_hold(cfg.crush_hold);
    for (int i = 0; i < kSongSlots; i++) s_song[i] = cfg.song[i];
    s_song_loop = cfg.song_loop != 0;
  }
  return loaded > 0 || have_cfg;
}

} // namespace cardsynth
