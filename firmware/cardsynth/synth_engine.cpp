#include "synth_engine.h"

#include "audio_core.h"

#include <cmath>
#include <string.h>

namespace cardsynth {

// ------------------------------------------------------------------
// Voice
// ------------------------------------------------------------------
struct Voice {
  bool     active    = false;
  uint8_t  note      = 0;
  float    phase     = 0.0f;      // 0..1
  float    phase_inc = 0.0f;      // current (slew) frequency / kSampleRate
  float    target_f  = 0.0f;      // target frequency in Hz
  float    glide_a   = 0.0f;      // per-sample exponential slew coefficient (1 = no glide)
  float    gate      = 0.0f;      // de-click gain 0..1
  int8_t   gate_dir  = 0;         // +1 attack, -1 release, 0 steady
  uint32_t order     = 0;         // monotonic note id (oldest = smallest)
};

static Voice s_voices[kVoiceCount];
static uint32_t s_note_seq = 0;
static float s_last_played_freq = 0.0f;   // glide source frequency

static OscType s_osc = OscType::Square;
static float s_glide_ms = 0.0f;

static constexpr float kAttackS  = 1.0f / (0.002f * (float)kSampleRate); // 2 ms
static constexpr float kReleaseS = 1.0f / (0.010f * (float)kSampleRate); // 10 ms
static constexpr float kVoiceGain = 0.16f;  // 6 voices sum to ~1.0 worst case

static inline float midi_to_freq(float n) {
  return 440.0f * powf(2.0f, (n - 69.0f) / 12.0f);
}

void synth_init() {
  for (auto &v : s_voices) v = Voice{};
  s_osc = OscType::Square;
  s_glide_ms = 0.0f;
  s_note_seq = 0;
  s_last_played_freq = 0.0f;
}

// ------------------------------------------------------------------
void synth_set_osc(OscType t)     { s_osc = t; }
void synth_set_glide_ms(float ms) { s_glide_ms = ms > 0.0f ? ms : 0.0f; }
OscType synth_osc()               { return s_osc; }
float synth_glide_ms()            { return s_glide_ms; }

int synth_active_voices() {
  int n = 0;
  for (const auto &v : s_voices) if (v.active) n++;
  return n;
}

uint8_t synth_playing_notes(uint8_t *out, int max) {
  int n = 0;
  for (const auto &v : s_voices) {
    if (v.active && n < max) out[n++] = v.note;
  }
  return (uint8_t)n;
}

// ------------------------------------------------------------------
// voice allocation: free voice first, then quietest release, then oldest
static Voice *find_voice() {
  Voice *oldest = nullptr;
  for (auto &v : s_voices) {
    if (!v.active) return &v;              // free voice: ideal
    if (!oldest || v.order < oldest->order) oldest = &v;
  }
  return oldest;                           // steal oldest (oldest-note rotation)
}

void synth_note_on(uint8_t note) {
  if (note > 127) return;
  Voice *v = find_voice();
  if (!v) return;

  float target = midi_to_freq((float)note);
  v->note      = note;
  v->target_f  = target;
  v->phase_inc = target / (float)kSampleRate;
  v->gate_dir  = 1;
  if (v->gate <= 0.0f) v->gate = 0.0f;     // fresh voice: start silent
  v->active    = true;
  v->order     = ++s_note_seq;

  if (s_glide_ms > 0.0f && s_last_played_freq > 0.0f) {
    // portamento: start from the previous pitch, slew exponentially;
    // tau = glide_ms/3 so we reach ~95% within the glide time
    float tau = (s_glide_ms / 3000.0f);
    v->glide_a = expf(-1.0f / (tau * (float)kSampleRate));
    v->phase_inc = s_last_played_freq / (float)kSampleRate;
  } else {
    v->glide_a = 1.0f;
  }
  s_last_played_freq = target;
}

void synth_note_off(uint8_t note) {
  for (auto &v : s_voices) {
    if (v.active && v.note == note) {
      v.gate_dir = -1;   // begins release ramp; freed when gate hits 0
    }
  }
}

void synth_all_notes_off() {
  for (auto &v : s_voices) {
    if (v.active) v.gate_dir = -1;
  }
}

// ------------------------------------------------------------------
// polyBLEP residual (subtracted from the naive waveform)
static inline float poly_blep(float t, float dt) {
  if (t < dt) {
    t /= dt;
    return t + t - t * t - 1.0f;
  } else if (t > 1.0f - dt) {
    t = (t - 1.0f) / dt;
    return t * t + t + t + 1.0f;
  }
  return 0.0f;
}

static inline float saw_sample(float phase, float dt) {
  return (2.0f * phase - 1.0f) - poly_blep(phase, dt);
}

static inline float pulse_sample(float phase, float duty, float dt) {
  // pulse = difference of two phase-shifted saws; both edges get the
  // identical blep correction. duty 0.5 == square.
  return 0.5f * (saw_sample(phase, dt) - saw_sample(fmodf(phase + duty, 1.0f), dt));
}

// ------------------------------------------------------------------
void synth_render(int16_t *out, size_t frames) {
  const float sr = (float)kSampleRate;
  const float duty = (s_osc == OscType::Pulse) ? 0.25f : 0.5f;

  for (size_t n = 0; n < frames; n++) {
    float acc = 0.0f;
    for (auto &v : s_voices) {
      if (!v.active) continue;

      // gate / de-click ramp
      if (v.gate_dir > 0) {
        v.gate += kAttackS;
        if (v.gate >= 1.0f) { v.gate = 1.0f; v.gate_dir = 0; }
      } else if (v.gate_dir < 0) {
        v.gate -= kReleaseS;
        if (v.gate <= 0.0f) { v.gate = 0.0f; v.active = false; continue; }
      }

      // glide slew
      if (v.glide_a < 1.0f) {
        v.phase_inc += (v.target_f / sr - v.phase_inc) * (1.0f - v.glide_a);
        if (fabsf(v.phase_inc - v.target_f / sr) < 1e-7f) v.glide_a = 1.0f;
      }

      float s;
      if (s_osc == OscType::Saw) {
        s = saw_sample(v.phase, v.phase_inc);
      } else {
        s = pulse_sample(v.phase, duty, v.phase_inc);
      }

      acc += s * v.gate;
      v.phase += v.phase_inc;
      if (v.phase >= 1.0f) v.phase -= 1.0f;
    }

    float o = acc * kVoiceGain;
    if (o > 1.0f) o = 1.0f;
    else if (o < -1.0f) o = -1.0f;
    out[n] = (int16_t)(o * 32767.0f);
  }
}

} // namespace cardsynth
