#pragma once
// CardSynth synth engine: MONOPHONIC voice, last-note-priority note
// stack, three simultaneous oscillators — polyBLEP square / saw / pulse
// (alias-free) plus a table-free sinf sine — each pitched -36/+36
// semitones relative to the played note, exponential
// portamento glide and fixed short de-click ramps. No envelope, no
// filter; the only modulation is the v1.3 tempo-synced gate-LFO
// (volume) pushed in by the sequencer.

#include <stddef.h>
#include <stdint.h>

namespace cardsynth {

enum class OscType : uint8_t { Square = 0, Saw = 1, Pulse = 2, Sine = 3 };

constexpr int kOscCount  = 3;
constexpr int kOffsetMin = -36;
constexpr int kOffsetMax = +36;
constexpr int kFineMin   = -50;   // cents
constexpr int kFineMax   = +50;

void synth_init();

// mono note handling: last-note priority — the newest held note sounds;
// releasing it falls back to the most recent still-held note; releasing
// the last one triggers the release ramp
void synth_note_on(uint8_t midi_note);
void synth_note_off(uint8_t midi_note);
void synth_all_notes_off();

// patch parameters: per-osc type + semitone offset + cents fine-tune
// (-50..+50, patch-level — for unison-detune thickness), global glide.
// Offsets, fine and types apply to the sounding note immediately (live edit).
void synth_set_osc_type(int osc, OscType type);
void synth_set_osc_offset(int osc, int8_t semitones);
void synth_set_osc_fine(int osc, int8_t cents);
void synth_set_glide_ms(float ms);

OscType synth_osc_type(int osc);
int8_t  synth_osc_offset(int osc);
int8_t  synth_osc_fine(int osc);
float   synth_glide_ms();

// note-stack state (for the UI / heartbeat)
int     synth_note_stack_size();               // number of held notes
bool    synth_note_is_held(uint8_t midi_note); // note present in the stack
uint8_t synth_current_note();                  // sounding note, 0xFF when none

// sequencer hooks: (re)trigger the voice at the given root note with the
// current per-osc offsets (called each sequencer step from the clock
// context), and release the gate when the pattern stops. Independent of
// the live-key note stack: a held key still wins as the root.
void synth_seq_trigger(uint8_t root_note);
void synth_seq_release();

// v1.3: tempo-synced gate-LFO (volume tremolo / trance gate). The LFO
// multiplies the voice gain BEFORE the FX, so the crusher crunches the
// modulated signal. period = samples per LFO cycle (0 = off), computed
// by the sequencer from the pattern's own tempo (or a MIDI master's
// measured tempo while slaved); wave 0 = saw (ramps 0 -> 1, hard wrap
// click at the top is part of the sound), 1 = inverted (1 -> 0,
// click-free); amount 0..100 % depth. The phase advances once per
// rendered frame (runs through silence too) and wraps at the period —
// incremental, so it never drifts and a tempo change keeps the phase.
void synth_set_gate_lfo(uint32_t period_samples, int wave, int amount_pct);
void synth_gate_lfo_resync();          // phase -> 0 (transport start)

// FX (post voice-sum): octaver adds one oscillator per voice oscillator,
// each copying its source one octave up (C4+E4+G4 -> also C5+E5+G5);
// bitcrusher = bit depth + sample-hold.
void synth_set_octaver(int mode);      // 0 off, 1 = +1 (per-osc copies)
int  synth_octaver();
void synth_set_crush_bits(int bits);   // 2..16 (16 = clean)
int  synth_crush_bits();
void synth_set_crush_hold(int hold);   // 1..64 samples (1 = off)
int  synth_crush_hold();

// post-FX output level of the last rendered block (0..1, decayed), for
// the UI's VU meter
float synth_level();

// render one block of mono int16 samples (called by the audio task)
void synth_render(int16_t *out, size_t frames);

// reset the sounding voice (phases, glide, gate, note stack, crusher
// hold) without touching the patch or FX — used before an offline render
// (WAV export) so both normalize passes start from identical state
void synth_voice_reset();

} // namespace cardsynth
