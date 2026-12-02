#pragma once
// CardSynth sequencer: 16-step patterns, each step holding the 3
// per-osc semitone offsets (the mono voice's root comes from a held key
// or the per-pattern root). Step scale 1/1 .. 1/16, internal BPM clock.
// The clock source is deliberately isolated in seq_tick(): Phase 7's
// MIDI slave only has to re-anchor that call.
// Persistence (50 slots -> NVS bank blob) on an explicit user save;
// patterns are RAM otherwise.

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

void seq_set_bpm(float bpm);         // clamped 20..300
float seq_bpm();

void seq_set_pattern(int index);     // 0..9: select + edit target
int  seq_pattern();

void seq_set_scale(int index);       // 0..4 -> 1/1 1/2 1/4 1/8 1/16
int  seq_scale();
const char *seq_scale_name(int index);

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

// persistence: 10 patterns + patch/FX config + song in NVS
bool seq_nvs_save();                 // explicit user save ('w')
bool seq_nvs_load();                 // call once at boot; false if empty

} // namespace cardsynth
