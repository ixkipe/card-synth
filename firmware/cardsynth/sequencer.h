#pragma once
// CardSynth sequencer: 16-step patterns, each step holding the 3
// per-osc semitone offsets (the mono voice's root comes from a held key
// or the per-pattern root). Step scale, tempo, fine-tune, FX, osc types
// and glide are per-pattern (Phase 19). The clock source is deliberately
// isolated in seq_tick(): Phase 7's MIDI slave only has to re-anchor that
// call.
// Persistence (50 slots -> NVS bank blob) on an explicit user save;
// patterns are RAM otherwise.

#include "synth_engine.h"   // OscType (per-pattern osc types)

#include <stdint.h>

namespace cardsynth {

constexpr int kPatternCount = 50;
constexpr int kSongSlots    = 32;
constexpr int kStepCount    = 16;

void seq_init();

// clock: call from a fixed-cadence context (the audio render task);
// fires due steps and drives the synth engine
void seq_tick();

void seq_run(bool run);              // start from step 1 / stop + release
bool seq_running();

// user transport (SPACE / ENTER): internal start-stop when no master is
// attached; with a USB-MIDI master attached it becomes a join/arm that
// follows the master's clock (START/STOP still always win)
void seq_user_run(bool run);         // SEQ page
bool seq_user_song_run(bool run);    // SONG page (false = nothing chained)

// MIDI master (out) support for the emitter task: transport state and
// the user's own tempo (never the borrowed incoming-master bpm)
bool  seq_master_transport_running();   // internal transport active
float seq_internal_bpm();

void seq_set_bpm(float bpm);         // clamped 20..300; writes the CURRENT
                                     // pattern's tempo (per-pattern)
float seq_bpm();

void seq_set_pattern(int index);     // 0..49: select + edit target; also
                                     // applies the pattern's own settings
int  seq_pattern();

void seq_set_scale(int index);       // 0..4 -> 1/1 1/2 1/4 1/8 1/16;
                                     // writes the CURRENT pattern (per-pattern)
int  seq_scale();
const char *seq_scale_name(int index);

// per-pattern settings: scale, tempo, fine-tune and FX live in each
// pattern and apply live when the pattern is selected (song chains change
// them at every pattern boundary). The FX/fine setters write the current
// pattern AND push to the engine — the UI routes through these, never
// through the synth setters directly.
void seq_set_fine(int osc, int8_t cents);          // -50..+50, current pattern
void seq_set_osc_type(int osc, OscType type);      // current pattern
void seq_set_glide_ms(float ms);                   // current pattern (ms)

// v1.2: per-pattern note gate — false = 100% of a step (default), true =
// 50% (the note rings for half the step, then half a step of silence).
// Honored on the internal clock, a MIDI master's clock and the offline
// WAV render alike.
void seq_set_gate(bool half);
bool seq_gate();
void seq_pat_set_gate(int slot, bool half);        // SD import/export
int  seq_pat_gate(int slot);                       // 0 = 100%, 1 = 50%

// v1.3: per-pattern tempo-synced gate-LFO (volume). rate 0 = off,
// 1..6 -> 1/2 1/4 1/8 1/16 1/4D 1/8D (dotted = 1.5 / 0.75 beats per
// cycle); wave 0 = saw (ramps 0->1), 1 = inverted (1->0); amount index
// 0..4 -> 0/25/50/75/100 % depth. The period is pushed to the engine
// from the pattern's own tempo (or the master's measured tempo while
// slaved); phase re-anchors on transport start / pattern switch.
void seq_set_gate_lfo_rate(int rate);
int  seq_gate_lfo_rate();
void seq_set_gate_lfo_wave(int wave);
int  seq_gate_lfo_wave();
void seq_set_gate_lfo_amount(int index);
int  seq_gate_lfo_amount();
const char *seq_gate_lfo_rate_name(int rate);      // "off"/"1/2"/"1/4D"...
float seq_gate_lfo_beats(int rate);                // beats per cycle (0 = off)
int   seq_gate_lfo_rate_from_beats(float beats);   // SD import (unknown -> off)
void  seq_pat_set_gate_lfo(int slot, int rate, int wave, int amount);
int   seq_pat_gate_lfo_rate(int slot);
int   seq_pat_gate_lfo_wave(int slot);
int   seq_pat_gate_lfo_amount(int slot);
void seq_fx_set_octaver(int mode);                 // 0 off, 1 = +1
void seq_fx_set_crush_bits(int bits);              // 2..16 (16 = clean)
void seq_fx_set_crush_hold(int hold);              // 1..64 samples (1 = off)
void seq_apply_current_settings();   // push current pattern's settings to
                                     // the engine/caches (SD import, boot)
void seq_pat_push_settings(int slot);// push a slot's settings WITHOUT
                                     // switching (WAV export walks slots)
float seq_pat_bpm(int slot);         // per-slot tempo (WAV export)
int   seq_pat_scale(int slot);       // per-slot scale (WAV export)

void seq_set_step_offset(int step, int osc, int8_t semitones); // -36..+36
int8_t seq_step_offset(int step, int osc);
void seq_set_step_offset_all(int step, int delta); // add delta to all 3 oscs

// per-slot access for the SD import/export (slot 0..kPatternCount-1);
// each setter clamps and refreshes the tamper shadow
int8_t  seq_pat_step_offset(int slot, int step, int osc);
bool    seq_pat_step_muted(int slot, int step);
uint8_t seq_pat_root(int slot);
void    seq_pat_set_step_offset(int slot, int step, int osc, int8_t v);
void    seq_pat_set_step_mute(int slot, int step, bool muted);
void    seq_pat_set_root(int slot, uint8_t note);

// per-slot settings accessors (SD named-pattern import / song-bundle
// restore). Each setter clamps and refreshes the tamper shadow; a write
// to the CURRENT pattern does not re-push — the caller decides
// (call seq_apply_current_settings() after importing into it).
void seq_pat_set_scale(int slot, int index);
void seq_pat_set_bpm(int slot, float bpm);
void seq_pat_set_fine(int slot, int osc, int8_t cents);
void seq_pat_set_fx(int slot, int octaver, int bits, int hold);
void seq_pat_set_osc_type(int slot, int osc, int type);
void seq_pat_set_glide(int slot, uint8_t ms);
int8_t seq_pat_fine(int slot, int osc);
int   seq_pat_octaver(int slot);
int   seq_pat_crush_bits(int slot);
int   seq_pat_crush_hold(int slot);
int   seq_pat_osc_type(int slot, int osc);
int   seq_pat_glide(int slot);

void seq_toggle_mute(int step);      // rest: step makes no sound
void seq_set_mute(int step, bool muted);
bool seq_step_muted(int step);

void seq_set_root(uint8_t midi_note);   // root used when no key is held
uint8_t seq_root();
const void *seq_pattern_ptr();          // base of the current pattern (diag)

void seq_tamper_check();                // heartbeat: memory tamper report

int  seq_playhead();                 // last fired step (0-based), -1 idle

// song mode: chain of up to 4 patterns (slot value 0 = empty, 1..10 = pattern)
void seq_song_set_slot(int slot, int pattern);
int  seq_song_get_slot(int slot);
void seq_song_set_loop(bool loop);
bool seq_song_loop();
bool seq_song_run(bool run);         // true = start (needs a filled slot)
bool seq_song_playing();
int  seq_song_pos();                 // current slot, -1 idle

// persistence: 50 patterns (incl. per-pattern scale/tempo/fine/FX) in one
// NVS bank blob + config + song in NVS
bool seq_nvs_save();                 // explicit user save ('w')
bool seq_nvs_load();                 // call once at boot; false if empty
bool seq_wipe_project();             // "new project": erase flash + reset

} // namespace cardsynth
