#include "sequencer.h"

#include "synth_engine.h"
#include "audio_core.h"
#include "usb_midi.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include <Preferences.h>
#include <nvs.h>       // nvs_get_stats (save-failure diagnostics)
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
  // --- per-pattern settings (Phase 19; apply live on pattern select) ---
  int8_t   scale;                           // 0..4 -> 1/1 1/2 1/4 1/8 1/16
  int8_t   fine[kOscCount];                 // cents -50..+50 per osc
  uint8_t  octaver;                         // 0 off, 1 = +1
  uint8_t  crush_bits;                      // 2..16 (16 = clean)
  uint8_t  crush_hold;                      // 1..64 samples (1 = off)
  uint16_t bpm_x10;                         // tempo 20..300 -> 200..3000
  // --- per-pattern patch (Phase 19 follow-up) ---
  uint8_t  osc_type[kOscCount];             // OscType 0..3 per osc
  uint8_t  glide;                           // portamento ms (0/20/50/100/200)
  // --- v1.3.1: note gate + gate-LFO packed into ONE byte. The bank
  // blob lives in the same NVS partition as ~270 entries of foreign
  // data (16 other namespaces); every extra byte per record is ~50
  // bytes per bank write, and the 3400-byte bank wedged saves entirely
  // (see the split-bank note in seq_nvs_save). Layout:
  //   bit 0     note gate 50% (v1.2)
  //   bits 1..3 LFO rate 0..6 (v1.3)
  //   bit  4    LFO wave (0 saw, 1 inverted)
  //   bits 5..7 LFO amount 0..4 (x25 %)
  uint8_t  flags;
};

// packed-flag accessors (the only code that should touch .flags)
static inline bool    pat_gate50(const Pattern &p)  { return p.flags & 0x01; }
static inline void    pat_set_gate50(Pattern &p, bool on) {
  if (on) p.flags |= 0x01; else p.flags &= (uint8_t)~0x01;
}
static inline int     pat_lfo_rate(const Pattern &p)   { return (p.flags >> 1) & 0x07; }
static inline int     pat_lfo_wave(const Pattern &p)   { return (p.flags >> 4) & 0x01; }
static inline int     pat_lfo_amount(const Pattern &p) { return (p.flags >> 5) & 0x07; }
static inline void    pat_set_lfo(Pattern &p, int rate, int wave, int amount) {
  p.flags = (uint8_t)((p.flags & 0x01) | ((rate & 7) << 1) |
                      (wave ? 0x10 : 0) | ((amount & 7) << 5));
}

// Migration tiers for the NVS bank blob. The current Pattern's first
// fields are byte-identical to these layouts (fields are only ever
// appended), so a tier is read field-by-field into the current Pattern
// and the missing tail is defaulted / seeded from the config.
struct PatternLegacy {                    // 1.0 era: 52 bytes
  int8_t   offsets[kStepCount][kOscCount];
  uint16_t mute;
  uint8_t  root;
};
struct PatternPhase19 {                   // Phase 19: 60 bytes (global types/glide)
  int8_t   offsets[kStepCount][kOscCount];
  uint16_t mute;
  uint8_t  root;
  int8_t   scale;
  int8_t   fine[kOscCount];
  uint8_t  octaver;
  uint8_t  crush_bits;
  uint8_t  crush_hold;
  uint16_t bpm_x10;
};
struct Pattern11 {                        // v1.1: 64 bytes (no gate)
  int8_t   offsets[kStepCount][kOscCount];
  uint16_t mute;
  uint8_t  root;
  int8_t   scale;
  int8_t   fine[kOscCount];
  uint8_t  octaver;
  uint8_t  crush_bits;
  uint8_t  crush_hold;
  uint16_t bpm_x10;
  uint8_t  osc_type[kOscCount];
  uint8_t  glide;
};
struct Pattern13 {                        // v1.3: 68 bytes (4 loose tail bytes)
  int8_t   offsets[kStepCount][kOscCount];
  uint16_t mute;
  uint8_t  root;
  int8_t   scale;
  int8_t   fine[kOscCount];
  uint8_t  octaver;
  uint8_t  crush_bits;
  uint8_t  crush_hold;
  uint16_t bpm_x10;
  uint8_t  osc_type[kOscCount];
  uint8_t  glide;
  uint8_t  gate;                          // v1.2 byte, now flags bit 0
  uint8_t  gate_lfo_rate;                 // v1.3 bytes, now flags bits 1..7
  uint8_t  gate_lfo_wave;
  uint8_t  gate_lfo_amount;
};
static_assert(sizeof(PatternLegacy)  == 52, "legacy bank layout drifted");
static_assert(sizeof(PatternPhase19) == 60, "Phase 19 bank layout drifted");
static_assert(sizeof(Pattern11)      == 64, "v1.1 bank layout drifted");
static_assert(sizeof(Pattern13)      == 68, "v1.3 bank layout drifted");
static_assert(sizeof(Pattern)        == 66, "bank blob layout drifted");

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
// 50% note gate (v1.2): the gate closes at the half-step point, so the
// note rings for half a step and half a step is silence. The internal
// clock schedules the release as an absolute instant (s_gate_us); the
// external (MIDI master) clock counts MIDI clocks instead
// (s_ext_gate_clk) — clock boundaries are its musical time.
// ------------------------------------------------------------------
static bool     s_gate_pending = false;     // a half-step release is due
static uint64_t s_gate_us      = 0;         // esp_timer us of that release
static int      s_ext_gate_clk = 0;         // clocks until the ext release

// v1.3 gate-LFO: last master bpm reading pushed to the engine while a
// master drives (so the period is re-pushed only when it moves)
static int s_lfo_bpm_seen = 0;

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

// v1.3 gate-LFO rates: index 0 = off, 1..6 = beats per LFO cycle
// (dotted values sync back to the 16-step grid every 2 cycles)
static const float        kLfoBeats[7] = { 0.0f, 2.0f, 1.0f, 0.5f, 0.25f, 1.5f, 0.75f };
static const char *const kLfoName[7]   = { "off", "1/2", "1/4", "1/8", "1/16", "1/4D", "1/8D" };

// per-pattern settings defaults (seq_init + NVS migrations)
static void pattern_defaults(Pattern &p) {
  p.scale      = 4;                  // 1/16 (default per spec)
  for (int o = 0; o < kOscCount; o++) p.fine[o] = 0;
  p.octaver    = 0;
  p.crush_bits = 16;                 // clean
  p.crush_hold = 1;                  // off
  p.bpm_x10    = 1200;               // 120 BPM
  for (int o = 0; o < kOscCount; o++) p.osc_type[o] = 0;   // square
  p.glide      = 0;                  // glide off
  p.flags      = 0;                  // note gate 100% + gate-LFO off
}

void seq_init() {
  for (int i = 0; i < kPatternCount; i++) {
    memset(&s_patterns[i], 0, sizeof(Pattern));
    s_patterns[i].root = 60;                 // C4 default root
    pattern_defaults(s_patterns[i]);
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

// defined below (settings section): pushes a pattern's scale/tempo/fine/
// FX into the live state — used by every pattern-switch path
static void push_pattern_settings(const Pattern &p);

// ------------------------------------------------------------------
// v1.3: compute and push the gate-LFO period for one pattern at the
// given bpm. The engine keeps its phase (only rate/wave/depth change),
// so tempo edits stay click-free and musical. A pattern with the LFO
// off (rate 0) pushes period 0.
static void push_gate_lfo(const Pattern &p, float bpm) {
  const int rate = pat_lfo_rate(p);            // 0..6 by construction
  const float beats = kLfoBeats[rate];
  uint32_t period = 0;
  if (beats > 0.0f && bpm >= 20.0f) {
    period = (uint32_t)(60.0f / bpm * beats * (float)kSampleRate + 0.5f);
    if (period < 64) period = 64;   // paranoia: non-degenerate cycle
  }
  synth_set_gate_lfo(period, pat_lfo_wave(p), pat_lfo_amount(p) * 25);
}

// the tempo the LFO should follow right now: while a master drives the
// transport, that is the master's measured tempo (the pattern's own
// tempo is untouched underneath and comes back on disconnect)
static float live_bpm() {
  if (s_ext && usb_midi_locked()) {
    const int x100 = usb_midi_bpm_x100();
    if (x100 > 0) return (float)x100 / 100.0f;
  }
  return s_bpm;
}

// ------------------------------------------------------------------
// external clock helpers
static bool fire_step(int step);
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
  s_gate_pending = false;
  s_ext_gate_clk = 0;
  s_lfo_bpm_seen = 0;   // the next master clock re-pushes the LFO period
  s_next_us = (uint64_t)esp_timer_get_time();   // re-anchor the internal clock
  s_running = true;
  portEXIT_CRITICAL(&s_seq_mux);
  s_ext = true;
  s_first_clock = true;
  s_clk = 0;
  // a song START switched s_pattern: push that pattern's own scale/
  // tempo/fine/FX (outside the spinlock — the push writes engine state)
  push_pattern_settings(s_patterns[s_pattern]);
  synth_gate_lfo_resync();   // the LFO restarts on the downbeat
}

static void ext_transport_stop() {
  s_ext = false;
  s_first_clock = false;
  s_clk = 0;
  s_ext_gate_clk = 0;
  s_gate_pending = false;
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
  // the 50% gate counts MIDI clocks on the master's stream (all step
  // scales give an even clocks-per-step, so the half point is exact)
  const bool fired = fire_step(s_step);
  s_ext_gate_clk = (fired && pat_gate50(s_patterns[s_pattern]))
                     ? ext_clocks_per_step() / 2 : 0;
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
        } else if (s_ext_gate_clk > 0 && s_clk >= s_ext_gate_clk) {
          // 50% gate: close the gate at the half-step clock
          s_ext_gate_clk = 0;
          synth_seq_release();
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

// fire one step; returns true when a note was triggered (false on a
// rest — the gate was released instead). Callers schedule the 50%-gate
// release based on this.
static bool fire_step(int step) {
  const Pattern &p = s_patterns[s_pattern];
  s_playhead = step;
  if (p.mute & (uint16_t)(1u << step)) {
    synth_seq_release();               // rest: sequencer gate off, no retune
    return false;
  }
  for (int o = 0; o < kOscCount; o++)
    synth_set_osc_offset(o, p.offsets[step][o]);

  // a held key overrides the pattern root (live)
  const uint8_t root = (synth_note_stack_size() > 0)
                         ? synth_current_note() : p.root;
  synth_seq_trigger(root);
  return true;
}

// advance to the next filled song slot (order 0..kSongSlots-1, optional
// loop); returns false when the chain ends without looping
// returns false when the chain ends without looping

void seq_tick() {
  // USB-MIDI master transport first: it can start/stop/reposition us and,
  // while it drives (s_ext), it owns the steps completely.
  midi_pump();
  if (s_ext) {
    // v1.3: keep the gate-LFO on the master's tempo (measured, smoothed;
    // pushed only when the reading moves — not on every clock)
    const int x100 = usb_midi_bpm_x100();
    if (x100 > 0 && x100 != s_lfo_bpm_seen) {
      s_lfo_bpm_seen = x100;
      push_gate_lfo(s_patterns[s_pattern], (float)x100 / 100.0f);
    }
    return;
  }

  if (!s_running) return;
  const uint64_t now = (uint64_t)esp_timer_get_time();
  const uint64_t dur = step_duration_us();

  // 50% gate: close the gate at its scheduled half-step instant, BEFORE
  // the due loop — a release that lands exactly on a boundary happens
  // just before that boundary's retrigger (gate re-attack, no click)
  if (s_gate_pending && (int64_t)(now - s_gate_us) >= 0) {
    s_gate_pending = false;
    synth_seq_release();
  }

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

  // fire outside the lock: engine writes must not run in a spinlock.
  // b walks the boundary time of each due step (the ones just fired sit
  // at next - due*dur .. next - dur), anchoring the 50% gate schedule.
  uint64_t b = next - (uint64_t)due * dur;
  while (due--) {
    if (s_song_tail) {
      // the final step has now rung for its full duration: stop cleanly
      s_song_tail = false;
      s_running = false;
      s_gate_pending = false;
      synth_seq_release();
      s_song_pos = -1;
      s_playhead = -1;
      break;
    }
    const bool fired = fire_step(s_step);
    s_gate_pending = fired && pat_gate50(s_patterns[s_pattern]);
    if (s_gate_pending) s_gate_us = b + dur / 2;
    b += dur;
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
  push_pattern_settings(s_patterns[s_pattern]);   // the slot's own sound
  synth_gate_lfo_resync();       // each slot's LFO restarts on its downbeat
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
    s_gate_pending = false;
    s_next_us = (uint64_t)esp_timer_get_time();
    s_running = true;
    portEXIT_CRITICAL(&s_seq_mux);
    synth_gate_lfo_resync();   // the LFO restarts on the downbeat
  } else {
    s_running = false;
    s_gate_pending = false;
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
    s_gate_pending = false;
    s_next_us = (uint64_t)esp_timer_get_time();
    s_running = true;
    portEXIT_CRITICAL(&s_seq_mux);
    push_pattern_settings(s_patterns[s_pattern]);   // outside the spinlock
    synth_gate_lfo_resync();   // the LFO restarts on the downbeat
  } else {
    portENTER_CRITICAL(&s_seq_mux);
    s_song_mode = false;
    s_song_pos = -1;
    s_running = false;
    s_song_tail = false;
    s_gate_pending = false;
    portEXIT_CRITICAL(&s_seq_mux);
    synth_seq_release();
    s_playhead = -1;
  }
  return true;
}

bool seq_song_playing() { return s_song_mode && s_running; }
int  seq_song_pos() { return s_song_mode ? s_song_pos : -1; }

// ------------------------------------------------------------------
// per-pattern settings (Phase 19): scale, tempo, fine-tune and FX live in
// each Pattern. The live state (the s_scale/s_bpm caches plus the synth
// engine's fine/FX) is PUSHED from the current pattern on every pattern
// switch — including song-chain boundaries and a MIDI master's START.
// ------------------------------------------------------------------
static void push_pattern_settings(const Pattern &p) {
  int sc = p.scale;
  if (sc < 0) sc = 0;
  if (sc > 4) sc = 4;
  s_scale = sc;
  s_clk = 0;                       // external boundary counter: resync
  float bpm = (float)p.bpm_x10 / 10.0f;
  if (bpm < 20.0f)  bpm = 20.0f;
  if (bpm > 300.0f) bpm = 300.0f;
  s_bpm = bpm;
  // v1.3: this pattern's own gate-LFO, tempo-synced from its own bpm
  push_gate_lfo(p, bpm);
  for (int o = 0; o < kOscCount; o++) synth_set_osc_fine(o, p.fine[o]);
  synth_set_octaver(p.octaver ? 1 : 0);
  synth_set_crush_bits(p.crush_bits);
  synth_set_crush_hold(p.crush_hold);
  // per-pattern patch: oscillator types + glide time
  for (int o = 0; o < kOscCount; o++) {
    const uint8_t t = (p.osc_type[o] <= (uint8_t)OscType::Sine)
                        ? p.osc_type[o] : (uint8_t)OscType::Square;
    synth_set_osc_type(o, (OscType)t);
  }
  synth_set_glide_ms((float)p.glide);
}

void seq_apply_current_settings() {
  push_pattern_settings(s_patterns[s_pattern]);
}

void seq_pat_push_settings(int slot) {
  if (slot < 0 || slot >= kPatternCount) return;
  push_pattern_settings(s_patterns[slot]);   // no s_pattern change (export)
}

float seq_pat_bpm(int slot) {
  if (slot < 0 || slot >= kPatternCount) return 120.0f;
  float bpm = (float)s_patterns[slot].bpm_x10 / 10.0f;
  if (bpm < 20.0f)  bpm = 20.0f;
  if (bpm > 300.0f) bpm = 300.0f;
  return bpm;
}

int seq_pat_scale(int slot) {
  if (slot < 0 || slot >= kPatternCount) return 4;
  int sc = s_patterns[slot].scale;
  if (sc < 0) sc = 0;
  if (sc > 4) sc = 4;
  return sc;
}

void seq_set_bpm(float bpm) {
  // the tempo keys: write the CURRENT pattern's tempo (per-pattern);
  // the live s_bpm cache updates directly (no re-push needed)
  if (bpm < 20.0f)   bpm = 20.0f;
  if (bpm > 300.0f)  bpm = 300.0f;
  s_patterns[s_pattern].bpm_x10 = (uint16_t)(bpm * 10.0f + 0.5f);
  shadow_sync(s_pattern);
  s_bpm = bpm;
  // v1.3: the gate-LFO follows the live tempo (the master's while
  // slaved, else the freshly edited one)
  push_gate_lfo(s_patterns[s_pattern], live_bpm());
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
  if (s_pattern == index) return;
  s_pattern = index;
  push_pattern_settings(s_patterns[index]);   // the pattern's own sound
}
int seq_pattern() { return s_pattern; }

void seq_set_scale(int index) {
  if (index < 0) index = 0;
  if (index > 4) index = 4;
  s_patterns[s_pattern].scale = (int8_t)index;
  shadow_sync(s_pattern);
  s_scale = index;
  s_clk = 0;   // external clock: resync the boundary counter
}
int seq_scale() { return s_scale; }
const char *seq_scale_name(int index) {
  return (index >= 0 && index <= 4) ? kScaleName[index] : kScaleName[4];
}

// UI FX/fine edits: write the CURRENT pattern and push to the engine
void seq_set_fine(int osc, int8_t cents) {
  if (osc < 0 || osc >= kOscCount) return;
  if (cents < kFineMin) cents = kFineMin;
  if (cents > kFineMax) cents = kFineMax;
  s_patterns[s_pattern].fine[osc] = cents;
  shadow_sync(s_pattern);
  synth_set_osc_fine(osc, cents);
}

void seq_fx_set_octaver(int mode) {
  if (mode < 0) mode = 0;
  if (mode > 1) mode = 1;
  s_patterns[s_pattern].octaver = mode ? 1 : 0;
  shadow_sync(s_pattern);
  synth_set_octaver(mode);
}

void seq_fx_set_crush_bits(int bits) {
  if (bits < 2)   bits = 2;
  if (bits > 16)  bits = 16;
  s_patterns[s_pattern].crush_bits = (uint8_t)bits;
  shadow_sync(s_pattern);
  synth_set_crush_bits(bits);
}

void seq_fx_set_crush_hold(int hold) {
  if (hold < 1)  hold = 1;
  if (hold > 64) hold = 64;
  s_patterns[s_pattern].crush_hold = (uint8_t)hold;
  shadow_sync(s_pattern);
  synth_set_crush_hold(hold);
}

// per-pattern patch: oscillator type + glide time (the o / t cycles on
// PLAY and PATCH write the CURRENT pattern, then the engine)
void seq_set_osc_type(int osc, OscType type) {
  if (osc < 0 || osc >= kOscCount) return;
  if ((int)type < 0 || (int)type > (int)OscType::Sine) return;
  s_patterns[s_pattern].osc_type[osc] = (uint8_t)type;
  shadow_sync(s_pattern);
  synth_set_osc_type(osc, type);
}

void seq_set_glide_ms(float ms) {
  if (ms < 0.0f) ms = 0.0f;
  const uint8_t stored = (uint8_t)(ms + 0.5f);   // cycle values are 0..200
  s_patterns[s_pattern].glide = stored;
  shadow_sync(s_pattern);
  synth_set_glide_ms((float)stored);
}

// v1.2: per-pattern note gate — false = 100% of a step (default),
// true = 50% (the note rings half a step, half a step is silence).
// Nothing to push to the engine: fire_step reads the current pattern's
// gate when scheduling the half-step release.
void seq_set_gate(bool half) {
  pat_set_gate50(s_patterns[s_pattern], half);
  shadow_sync(s_pattern);
}
bool seq_gate() { return pat_gate50(s_patterns[s_pattern]); }

// ------------------------------------------------------------------
// v1.3: per-pattern tempo-synced gate-LFO (volume). UI edits write the
// CURRENT pattern and re-push the live period from the tempo the LFO
// should follow right now (the master's while slaved, else the
// pattern's own). Per-pattern like every other sound setting.
void seq_set_gate_lfo_rate(int rate) {
  if (rate < 0) rate = 0;
  if (rate > 6) rate = 6;
  pat_set_lfo(s_patterns[s_pattern], rate, pat_lfo_wave(s_patterns[s_pattern]),
              pat_lfo_amount(s_patterns[s_pattern]));
  shadow_sync(s_pattern);
  push_gate_lfo(s_patterns[s_pattern], live_bpm());
}
int seq_gate_lfo_rate() { return pat_lfo_rate(s_patterns[s_pattern]); }

void seq_set_gate_lfo_wave(int wave) {
  pat_set_lfo(s_patterns[s_pattern], pat_lfo_rate(s_patterns[s_pattern]),
              wave ? 1 : 0, pat_lfo_amount(s_patterns[s_pattern]));
  shadow_sync(s_pattern);
  push_gate_lfo(s_patterns[s_pattern], live_bpm());
}
int seq_gate_lfo_wave() { return pat_lfo_wave(s_patterns[s_pattern]); }

void seq_set_gate_lfo_amount(int index) {
  if (index < 0) index = 0;
  if (index > 4) index = 4;
  pat_set_lfo(s_patterns[s_pattern], pat_lfo_rate(s_patterns[s_pattern]),
              pat_lfo_wave(s_patterns[s_pattern]), index);
  shadow_sync(s_pattern);
  push_gate_lfo(s_patterns[s_pattern], live_bpm());
}
int seq_gate_lfo_amount() { return pat_lfo_amount(s_patterns[s_pattern]); }

const char *seq_gate_lfo_rate_name(int rate) {
  return (rate >= 0 && rate <= 6) ? kLfoName[rate] : kLfoName[0];
}

float seq_gate_lfo_beats(int rate) {
  return (rate >= 0 && rate <= 6) ? kLfoBeats[rate] : 0.0f;
}

int seq_gate_lfo_rate_from_beats(float beats) {
  if (beats <= 0.0f) return 0;
  for (int i = 1; i < 7; i++)
    if (fabsf(beats - kLfoBeats[i]) < 0.01f) return i;
  return 0;   // unknown value: off (never a mis-synced surprise)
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

// ------------------------------------------------------------------
// per-slot settings accessors (SD named-pattern import / song-bundle
// restore). Each setter clamps and refreshes the tamper shadow; a write
// to the CURRENT pattern does not re-push — the caller decides
// (sd_load_entry calls seq_apply_current_settings() afterwards).
void seq_pat_set_scale(int slot, int index) {
  if (slot < 0 || slot >= kPatternCount) return;
  if (index < 0) index = 0;
  if (index > 4) index = 4;
  s_patterns[slot].scale = (int8_t)index;
  shadow_sync(slot);
}

void seq_pat_set_bpm(int slot, float bpm) {
  if (slot < 0 || slot >= kPatternCount) return;
  if (bpm < 20.0f)  bpm = 20.0f;
  if (bpm > 300.0f) bpm = 300.0f;
  s_patterns[slot].bpm_x10 = (uint16_t)(bpm * 10.0f + 0.5f);
  shadow_sync(slot);
}

void seq_pat_set_fine(int slot, int osc, int8_t cents) {
  if (slot < 0 || slot >= kPatternCount) return;
  if (osc < 0 || osc >= kOscCount) return;
  if (cents < kFineMin) cents = kFineMin;
  if (cents > kFineMax) cents = kFineMax;
  s_patterns[slot].fine[osc] = cents;
  shadow_sync(slot);
}

void seq_pat_set_fx(int slot, int octaver, int bits, int hold) {
  if (slot < 0 || slot >= kPatternCount) return;
  if (octaver < 0) octaver = 0;
  if (octaver > 1) octaver = 1;
  if (bits < 2)   bits = 2;
  if (bits > 16)  bits = 16;
  if (hold < 1)   hold = 1;
  if (hold > 64)  hold = 64;
  s_patterns[slot].octaver    = (uint8_t)octaver;
  s_patterns[slot].crush_bits = (uint8_t)bits;
  s_patterns[slot].crush_hold = (uint8_t)hold;
  shadow_sync(slot);
}

void seq_pat_set_osc_type(int slot, int osc, int type) {
  if (slot < 0 || slot >= kPatternCount) return;
  if (osc < 0 || osc >= kOscCount) return;
  if (type < 0 || type > (int)OscType::Sine) type = 0;
  s_patterns[slot].osc_type[osc] = (uint8_t)type;
  shadow_sync(slot);
}

void seq_pat_set_glide(int slot, uint8_t ms) {
  if (slot < 0 || slot >= kPatternCount) return;
  s_patterns[slot].glide = ms;
  shadow_sync(slot);
}

void seq_pat_set_gate(int slot, bool half) {
  if (slot < 0 || slot >= kPatternCount) return;
  pat_set_gate50(s_patterns[slot], half);
  shadow_sync(slot);
}

void seq_pat_set_gate_lfo(int slot, int rate, int wave, int amount) {
  if (slot < 0 || slot >= kPatternCount) return;
  Pattern &p = s_patterns[slot];
  pat_set_lfo(p, (rate >= 0 && rate <= 6) ? rate : 0, wave ? 1 : 0,
              (amount >= 0 && amount <= 4) ? amount : 0);
  shadow_sync(slot);
}

int8_t seq_pat_fine(int slot, int osc) {
  if (slot < 0 || slot >= kPatternCount) return 0;
  if (osc < 0 || osc >= kOscCount) return 0;
  return s_patterns[slot].fine[osc];
}

int seq_pat_octaver(int slot) {
  return (slot >= 0 && slot < kPatternCount) ? s_patterns[slot].octaver : 0;
}

int seq_pat_crush_bits(int slot) {
  return (slot >= 0 && slot < kPatternCount) ? s_patterns[slot].crush_bits : 16;
}

int seq_pat_crush_hold(int slot) {
  return (slot >= 0 && slot < kPatternCount) ? s_patterns[slot].crush_hold : 1;
}

int seq_pat_osc_type(int slot, int osc) {
  if (slot < 0 || slot >= kPatternCount) return 0;
  if (osc < 0 || osc >= kOscCount) return 0;
  if (s_patterns[slot].osc_type[osc] > (uint8_t)OscType::Sine) return 0;
  return s_patterns[slot].osc_type[osc];
}

int seq_pat_glide(int slot) {
  return (slot >= 0 && slot < kPatternCount) ? s_patterns[slot].glide : 0;
}

int seq_pat_gate(int slot) {
  return (slot >= 0 && slot < kPatternCount) ? pat_gate50(s_patterns[slot]) : 0;
}

int seq_pat_gate_lfo_rate(int slot) {
  return (slot >= 0 && slot < kPatternCount) ? pat_lfo_rate(s_patterns[slot]) : 0;
}

int seq_pat_gate_lfo_wave(int slot) {
  return (slot >= 0 && slot < kPatternCount) ? pat_lfo_wave(s_patterns[slot]) : 0;
}

int seq_pat_gate_lfo_amount(int slot) {
  return (slot >= 0 && slot < kPatternCount) ? pat_lfo_amount(s_patterns[slot]) : 0;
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
// CSY7: per-osc fine-tune appended. `osc_fine[3]` sits in the struct's
// former tail padding, so sizeof is UNCHANGED: a CSY6 config loads at the
// same size (its zeroed pad reads as 0 cents) and patch settings survive
// the upgrade; fine values are only APPLIED for CSY7 magic (defensive —
// a CSY6 save's tail bytes are padding, not data).
// Phase 19: scale/tempo/fine/FX moved INTO the Pattern (bank records 52 →
// 60 bytes). A 1.0-era bank (52-byte records) is migrated field-by-field
// and every pattern is SEEDED from the config's global settings, so the
// upgrade changes nothing until per-pattern edits happen. The config's
// bpm/scale/octaver/crush fields are now only that seed (kept for future
// migrations) — the per-pattern values in the bank win once present.
// v1.2: per-pattern note gate appended (records 64 → 66 bytes); a v1.1
// bank (64-byte records) is migrated the same way, gate = 100%.
// v1.3: per-pattern gate-LFO appended (records 66 → 68 bytes); a v1.2
// bank (66-byte records) migrates the same way, LFO off.
// v1.3.1: the gate+LFO bytes PACKED into one flags byte (records
// 68 → 66 bytes) and the bank SPLIT into bank0/bank1 (see
// seq_nvs_save for why). A v1.3 bank (68-byte records) is migrated
// field-by-field with the tail repacked; a v1.2 bank (66-byte records)
// needs NO tier — its byte 64 is the gate byte (0/1), which reads
// correctly as flags bit 0 (LFO bits stay 0 = off).
static constexpr uint32_t kCfgMagic  = 0x43535937;   // "CSY7"
static constexpr uint32_t kCfgMagic6 = 0x43535936;   // "CSY6" (pre-fine-tune)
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
  int8_t   osc_fine[kOscCount];      // CSY7: fills the old tail padding
};
static_assert(sizeof(SavedConfig) == 72,
              "SavedConfig layout drifted — the CSY6 upgrade path assumes "
              "osc_fine sits in the old tail padding (size must stay 72)");

// ------------------------------------------------------------------
// "new project": erase patterns + song + config from FLASH (the whole
// cardsynth NVS namespace — bank blob, config, legacy patN) and reset
// the RAM state to factory defaults (per-pattern settings included:
// 1/16, 120 BPM, no glide/fine/FX, square oscillators, C4 roots; empty
// song chain). The SD card is never touched. Silence the transport
// before calling (the UI panics first).
bool seq_wipe_project() {
  Preferences prefs;
  bool ok = prefs.begin("cardsynth", false);
  if (ok) {
    prefs.clear();
    prefs.end();
    Serial.println("[nvs] project wiped from flash (new project)");
  } else {
    Serial.println("[nvs] wipe: cannot open prefs (RAM reset only)");
  }
  s_nvs_legacy = false;

  for (int i = 0; i < kPatternCount; i++) {
    memset(&s_patterns[i], 0, sizeof(Pattern));
    s_patterns[i].root = 60;                 // C4 default root
    pattern_defaults(s_patterns[i]);
    shadow_sync(i);
  }
  for (int i = 0; i < kSongSlots; i++) s_song[i] = 0;
  s_song_loop = false;
  s_song_mode = false;
  s_song_pos = -1;
  s_song_tail = false;
  s_pattern = 0;
  s_scale = 4;
  s_bpm = 120.0f;
  s_running = false;
  s_playhead = -1;
  // live patch snapshot: offsets zeroed; types/glide/fine/FX come from
  // pattern 0's defaults through the push below
  for (int o = 0; o < kOscCount; o++) synth_set_osc_offset(o, 0);
  seq_apply_current_settings();
  return ok;
}

// save-failure detail: which write failed + the NVS entry budget at that
// moment (each bank key is 1650 B = 53 entries; cfg 72 B = 4 entries)
static void nvs_save_fail_detail(const char *key, size_t bytes) {
  nvs_stats_t st = {};
  if (nvs_get_stats(nullptr, &st) == ESP_OK)
    Serial.printf("[nvs] %s write FAILED (%u B): used=%u free=%u avail=%u total=%u\n",
                  key, (unsigned)bytes, (unsigned)st.used_entries,
                  (unsigned)st.free_entries, (unsigned)st.available_entries,
                  (unsigned)st.total_entries);
  else
    Serial.printf("[nvs] %s write FAILED (%u B) (stats unavailable)\n",
                  key, (unsigned)bytes);
}

bool seq_nvs_save() {
  Preferences prefs;
  if (!prefs.begin("cardsynth", false)) {
    Serial.println("[nvs] save FAILED: cannot open prefs (rw)");
    return false;
  }
  // v1.3.1: the bank goes out SPLIT — "bank0" (patterns 1-25) +
  // "bank1" (26-50), 1650 B each = 53 entries per write. The single
  // 3400-byte blob needed 108 of a page's 126 entries per update, and
  // with ~270 entries of foreign namespaces in this partition (the NVS
  // budget is total − live − one reserved GC page) the two update
  // generations could no longer coexist — saves FAILED at the margin.
  // Both keys are written BEFORE the old single "bank" is retired: if
  // either write fails, that blob remains a fallback copy of the
  // previous save and the next save retries the transition.
  static const size_t kBankHalf = sizeof(s_patterns) / 2;   // 1650 B
  const uint8_t *base = (const uint8_t *)s_patterns;
  const bool transition = prefs.getBytesLength("bank") > 0;
  if (transition) {
    // split keys of another record era would sit dead on the entry
    // budget during the fresh writes — drop wrong-size leftovers
    if (prefs.getBytesLength("bank0") != kBankHalf) prefs.remove("bank0");
    if (prefs.getBytesLength("bank1") != kBankHalf) prefs.remove("bank1");
  }
  bool ok = prefs.putBytes("bank0", base, kBankHalf) > 0;
  if (ok) ok = prefs.putBytes("bank1", base + kBankHalf, kBankHalf) > 0;
  if (!ok) nvs_save_fail_detail(ok ? "bank1" : "bank0", kBankHalf);
  if (ok && transition) {
    prefs.remove("bank");
    Serial.println("[nvs] single-bank blob retired (bank0/bank1 now)");
  }

  SavedConfig cfg = {};
  cfg.magic = kCfgMagic;
  cfg.bpm = s_bpm;
  cfg.scale = s_scale;
  for (int o = 0; o < kOscCount; o++) {
    cfg.osc_type[o] = (uint8_t)synth_osc_type(o);
    cfg.osc_offset[o] = synth_osc_offset(o);
    cfg.osc_fine[o] = synth_osc_fine(o);
  }
  cfg.glide_ms = synth_glide_ms();
  cfg.octaver = synth_octaver();
  cfg.crush_bits = synth_crush_bits();
  cfg.crush_hold = synth_crush_hold();
  for (int i = 0; i < kSongSlots; i++) cfg.song[i] = s_song[i];
  cfg.song_loop = s_song_loop ? 1 : 0;
  if (ok) {
    ok = prefs.putBytes("cfg", &cfg, sizeof(cfg)) > 0;
    if (!ok) nvs_save_fail_detail("cfg", sizeof(cfg));
  }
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
  bool seed_settings = false;   // patterns lack scale/tempo/fine/FX
  bool seed_patch    = false;   // patterns lack osc types/glide
  static PatternLegacy  s_legacy_bank[kPatternCount];   // migration scratch
  static PatternPhase19 s_bank19[kPatternCount];
  static Pattern11      s_bank11[kPatternCount];
  static Pattern13      s_bank13[kPatternCount];

  // v1.3.1: the bank is stored SPLIT — "bank0" (patterns 1-25) +
  // "bank1" (26-50), 1650 B each. The original single 3400-byte blob
  // needs 108 of a page's 126 entries per write, and this partition
  // also carries ~270 entries of foreign namespaces (16 of them), so a
  // whole-bank update periodically found no page with room and saves
  // FAILED (the two generations briefly coexist during an update; the
  // NVS budget is total − live − one reserved page). Two 1650-byte
  // keys need 53 entries each — a fraction of any page. A single
  // "bank" of any era still loads (read below); it is retired on the
  // first successful save.
  static const size_t kBankHalf = sizeof(s_patterns) / 2;   // 1650 B

  if (prefs.getBytesLength("bank0") == kBankHalf &&
      prefs.getBytesLength("bank1") == kBankHalf) {
    size_t n0 = prefs.getBytes("bank0", s_patterns, kBankHalf);
    size_t n1 = prefs.getBytes("bank1",
                               (uint8_t *)s_patterns + kBankHalf, kBankHalf);
    if (n0 == kBankHalf && n1 == kBankHalf) {
      loaded = kPatternCount;
      Serial.println("[nvs] bank0/bank1 loaded");
    }
  }

  size_t nb = 0;
  if (loaded == 0) {
  // single "bank" blob, five record formats (fields are only ever
  // appended, so a tier is read field-by-field and its missing tail
  // defaults / seeds):
  //   66 B — current (v1.3.1: packed gate+LFO flags) — ALSO reads
  //          v1.2-era banks correctly (their byte 64 is the gate byte,
  //          0 or 1, which IS flags bit 0; LFO bits stay 0 = off)
  //   68 B — v1.3      (gate + 3 loose LFO bytes)
  //   64 B — v1.1      (per-pattern settings AND types/glide)
  //   60 B — Phase 19  (per-pattern settings, global types/glide)
  //   52 B — 1.0       (offsets/mute/root only)
  nb = prefs.getBytes("bank", s_patterns, sizeof(s_patterns));
  if (nb == sizeof(s_patterns)) {
    loaded = kPatternCount;
  } else if (prefs.getBytes("bank", s_bank13, sizeof(s_bank13)) ==
             sizeof(s_bank13)) {
    for (int i = 0; i < kPatternCount; i++) {
      Pattern &p = s_patterns[i];
      const Pattern13 &q = s_bank13[i];
      memcpy(p.offsets, q.offsets, sizeof(p.offsets));
      p.mute = q.mute;
      p.root = q.root;
      p.scale = q.scale;
      memcpy(p.fine, q.fine, sizeof(p.fine));
      p.octaver = q.octaver;
      p.crush_bits = q.crush_bits;
      p.crush_hold = q.crush_hold;
      p.bpm_x10 = q.bpm_x10;
      memcpy(p.osc_type, q.osc_type, sizeof(p.osc_type));
      p.glide = q.glide;
      pat_set_lfo(p, q.gate_lfo_rate, q.gate_lfo_wave, q.gate_lfo_amount);
      pat_set_gate50(p, q.gate != 0);
    }
    loaded = kPatternCount;
    Serial.println("[nvs] v1.3 bank migrated (gate+LFO packed, bank split)");
  } else if (prefs.getBytes("bank", s_bank11, sizeof(s_bank11)) ==
             sizeof(s_bank11)) {
    for (int i = 0; i < kPatternCount; i++) {
      Pattern &p = s_patterns[i];
      const Pattern11 &q = s_bank11[i];
      memcpy(p.offsets, q.offsets, sizeof(p.offsets));
      p.mute = q.mute;
      p.root = q.root;
      p.scale = q.scale;
      memcpy(p.fine, q.fine, sizeof(p.fine));
      p.octaver = q.octaver;
      p.crush_bits = q.crush_bits;
      p.crush_hold = q.crush_hold;
      p.bpm_x10 = q.bpm_x10;
      memcpy(p.osc_type, q.osc_type, sizeof(p.osc_type));
      p.glide = q.glide;
      p.flags = 0;   // v1.2 addition: whole-step gate; LFO off
    }
    loaded = kPatternCount;
    Serial.println("[nvs] v1.1 bank migrated (per-pattern note gate added)");
  } else if (prefs.getBytes("bank", s_bank19, sizeof(s_bank19)) ==
             sizeof(s_bank19)) {
    for (int i = 0; i < kPatternCount; i++) {
      Pattern &p = s_patterns[i];
      const PatternPhase19 &q = s_bank19[i];
      memcpy(p.offsets, q.offsets, sizeof(p.offsets));
      p.mute = q.mute;
      p.root = q.root;
      p.scale = q.scale;
      memcpy(p.fine, q.fine, sizeof(p.fine));
      p.octaver = q.octaver;
      p.crush_bits = q.crush_bits;
      p.crush_hold = q.crush_hold;
      p.bpm_x10 = q.bpm_x10;
      for (int o = 0; o < kOscCount; o++) p.osc_type[o] = 0;   // seeded below
      p.glide = 0;
    }
    loaded = kPatternCount;
    seed_patch = true;
    Serial.println("[nvs] Phase 19 bank migrated (per-pattern types/glide added)");
  } else if (prefs.getBytes("bank", s_legacy_bank, sizeof(s_legacy_bank)) ==
             sizeof(s_legacy_bank)) {
    for (int i = 0; i < kPatternCount; i++) {
      const PatternLegacy &L = s_legacy_bank[i];
      memcpy(s_patterns[i].offsets, L.offsets, sizeof(L.offsets));
      s_patterns[i].mute = L.mute;
      s_patterns[i].root = L.root;
      pattern_defaults(s_patterns[i]);
    }
    loaded = kPatternCount;
    seed_settings = true;
    seed_patch = true;
    Serial.println("[nvs] 1.0 pattern bank migrated "
                   "(per-pattern scale/tempo/fine/FX/types/glide added)");
  } else {
    // pre-bank format: per-pattern pat0..pat9 blobs (52-byte records)
    for (int i = 0; i < 10; i++) {
      PatternLegacy L;
      size_t nl = prefs.getBytes(("pat" + String(i)).c_str(), &L,
                                 sizeof(PatternLegacy));
      if (nl == sizeof(PatternLegacy)) {
        memcpy(s_patterns[i].offsets, L.offsets, sizeof(L.offsets));
        s_patterns[i].mute = L.mute;
        s_patterns[i].root = L.root;
        pattern_defaults(s_patterns[i]);
        loaded++;
      }
    }
    s_nvs_legacy = loaded > 0;
    if (s_nvs_legacy) {
      seed_settings = true;
      seed_patch = true;
      Serial.println("[nvs] legacy patN blobs loaded");
    }
  }
  }   // single-"bank" fallback chain (skipped when bank0/bank1 loaded)

  SavedConfig cfg = {};   // zero-init: a CSY6 tail (former pad) reads as 0 cents
  size_t n = prefs.getBytes("cfg", &cfg, sizeof(cfg));
  const bool have_cfg = (n == sizeof(cfg)) &&
                        (cfg.magic == kCfgMagic || cfg.magic == kCfgMagic6);
  if (!have_cfg && n > 0)
    Serial.println("[nvs] old-format config ignored (CSY5 or older) - song/patch/FX at defaults this boot");
  else if (have_cfg && cfg.magic == kCfgMagic6)
    Serial.println("[nvs] CSY6 config loaded (fine-tune defaults to 0 cents)");
  prefs.end();

  if (have_cfg) {
    // The config's osc_type/glide/bpm/scale/FX fields are now only the
    // SEED for legacy banks (below); seq_set_* are per-pattern setters,
    // and the per-pattern values (bank or seed) win at the apply below.
    // The live osc OFFSET stays a global-patch snapshot (offsets are
    // per-step per-pattern anyway).
    for (int o = 0; o < kOscCount; o++) {
      synth_set_osc_type(o, (OscType)cfg.osc_type[o]);
      synth_set_osc_offset(o, cfg.osc_offset[o]);
      if (cfg.magic == kCfgMagic)              // CSY6 tail is pad, not data
        synth_set_osc_fine(o, cfg.osc_fine[o]);
    }
    synth_set_glide_ms(cfg.glide_ms);
    for (int i = 0; i < kSongSlots; i++) s_song[i] = cfg.song[i];
    s_song_loop = cfg.song_loop != 0;
  }

  // seed the missing per-pattern fields of legacy (or absent) banks from
  // the config — the user's last global settings become every pattern's
  // starting point, so the upgrade is invisible until a per-pattern edit
  if (loaded == 0) { seed_settings = true; seed_patch = true; }  // config-only boot
  if (have_cfg && (seed_settings || seed_patch)) {
    for (int i = 0; i < kPatternCount; i++) {
      Pattern &p = s_patterns[i];
      if (seed_settings) {
        float bpm = cfg.bpm;
        if (bpm < 20.0f)  bpm = 20.0f;
        if (bpm > 300.0f) bpm = 300.0f;
        p.bpm_x10 = (uint16_t)(bpm * 10.0f + 0.5f);
        int sc = cfg.scale;
        if (sc < 0) sc = 0;
        if (sc > 4) sc = 4;
        p.scale = (int8_t)sc;
        for (int o = 0; o < kOscCount; o++)
          p.fine[o] = (cfg.magic == kCfgMagic) ? cfg.osc_fine[o] : 0;
        int oct = cfg.octaver;   // old saves stored a +1/+2 bitmask; clamp
        p.octaver = (oct > 0) ? 1 : 0;
        int bits = cfg.crush_bits;
        if (bits < 2)   bits = 2;
        if (bits > 16)  bits = 16;
        p.crush_bits = (uint8_t)bits;
        int hold = cfg.crush_hold;
        if (hold < 1)  hold = 1;
        if (hold > 64) hold = 64;
        p.crush_hold = (uint8_t)hold;
      }
      if (seed_patch) {
        for (int o = 0; o < kOscCount; o++) {
          const uint8_t t = cfg.osc_type[o];
          p.osc_type[o] = (t <= (uint8_t)OscType::Sine)
                            ? t : (uint8_t)OscType::Square;
        }
        float g = cfg.glide_ms;
        if (g < 0.0f) g = 0.0f;
        p.glide = (uint8_t)(g + 0.5f);
      }
    }
  }

  // shadow sync after all migration/seeding, then boot with the current
  // pattern's own settings pushed into the engine
  for (int i = 0; i < kPatternCount; i++) shadow_sync(i);
  seq_apply_current_settings();
  return loaded > 0 || have_cfg;
}

} // namespace cardsynth
