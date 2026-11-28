#pragma once
// CardSynth synth engine: 6 truly-polyphonic voices, polyBLEP
// square/saw/pulse oscillators, exponential portamento glide and
// fixed short de-click ramps. No envelope, no filter, no LFO (per spec).

#include <stddef.h>
#include <stdint.h>

namespace cardsynth {

enum class OscType : uint8_t { Square = 0, Saw = 1, Pulse = 2 };

constexpr int kVoiceCount = 6;

void synth_init();

void synth_note_on(uint8_t midi_note);
void synth_note_off(uint8_t midi_note);
void synth_all_notes_off();

void synth_set_osc(OscType t);
void synth_set_glide_ms(float ms);

OscType synth_osc();
float   synth_glide_ms();
int     synth_active_voices();
uint8_t synth_playing_notes(uint8_t *out_notes, int max); // for UI

// render one block of mono int16 samples (called by the audio task)
void synth_render(int16_t *out, size_t frames);

} // namespace cardsynth
