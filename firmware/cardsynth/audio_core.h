#pragma once
// CardSynth audio core: FreeRTOS render task streaming to the M5Unified
// speaker (ES8311 codec path). Phase 1 scope: sine test source + CPU
// load / underrun measurement to size the real synth engine against.

#include <stddef.h>
#include <stdint.h>

namespace cardsynth {

constexpr uint32_t kSampleRate   = 44100;
constexpr size_t   kFramesPerBuf = 256;   // ~5.8 ms per buffer
constexpr int      kBufferCount  = 3;

struct AudioStats {
  uint32_t buffers_rendered = 0;
  uint32_t underruns        = 0;   // stream gaps (render task starved)
  float    load_pct         = 0.0f; // EMA of fill-time / buffer-time
  float    load_pct_max     = 0.0f; // slow-decaying max
};

bool audio_core_start();                 // spawn render task + prime stream
void audio_core_set_running(bool run);   // true = synth passes through, false = muted
bool audio_core_running();
const AudioStats &audio_core_stats();
// WAV export: true = the render task outputs silence and skips seq_tick +
// synth_render, so the offline export exclusively owns the synth voice
void audio_core_set_bypass(bool bypass);
bool audio_core_bypass();

} // namespace cardsynth
