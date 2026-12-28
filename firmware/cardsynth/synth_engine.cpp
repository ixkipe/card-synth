#include "synth_engine.h"

#include "audio_core.h"

#include <cmath>
#include <string.h>

namespace cardsynth {

// ------------------------------------------------------------------
// mono voice: one sounding note, three free-running oscillators.
// The oscillators never reset phase on a new note — only the phase
// increments move, which keeps legato transitions click-free and lets
// glide start from the previous pitch (mono classic).
// ------------------------------------------------------------------
struct Voice {
  float   phase[kOscCount]      = {0, 0, 0};   // 0..1, free-running
  float   inc[kOscCount]        = {0, 0, 0};   // current (glide-slewed) increments
  float   target_inc[kOscCount] = {0, 0, 0};   // destination increments
  float   layer_phase[kOscCount] = {0, 0, 0};  // octaver layer: +1 oct copy of each osc
  float   layer_inc[kOscCount]   = {0, 0, 0};
  float   layer_target[kOscCount]= {0, 0, 0};
  float   gate                  = 0.0f;        // de-click gain 0..1
  int8_t  gate_dir              = 0;           // +1 attack, -1 release, 0 steady
  float   glide_a               = 1.0f;        // per-sample slew coefficient (1 = none)
  uint8_t note                  = 0;           // target base note
  bool    has_played            = false;       // increments valid as a glide source
};

static Voice s_voice;

// last-note-priority stack of held notes (top = sounding note)
static constexpr int kStackSize = 16;
static uint8_t s_stack[kStackSize];
static int     s_stack_len = 0;

static OscType s_osc_type[kOscCount]   = { OscType::Square, OscType::Square, OscType::Square };
static int8_t  s_osc_offset[kOscCount] = { 0, 0, 0 };
static int8_t  s_osc_fine[kOscCount]   = { 0, 0, 0 };   // cents, -50..+50
static float   s_glide_ms              = 0.0f;

// FX state
static int s_octaver_mode = 0;         // 0 off, 1 = +1 (per-osc copies)
static int s_crush_bits   = 16;        // 2..16 (16 = clean)
static int s_crush_hold   = 1;         // 1..64 samples (1 = off)
static int s_hold_cnt     = 0;
static float s_hold_val   = 0.0f;

// v1.3 gate-LFO (volume): tempo-synced saw / inverted-saw envelope
// multiplying the voice gain before the FX. Phase = rendered frames
// modulo the pushed period — incremental (add + wrap), so it never
// drifts and a tempo change keeps the phase. Runs through silence too:
// the modulation is time, not signal.
static uint32_t s_lfo_period = 0;      // samples per cycle; 0 = off
static int      s_lfo_wave   = 0;      // 0 saw (0->1), 1 inverted (1->0)
static float    s_lfo_depth  = 0.0f;   // 0..1 amount
static uint32_t s_lfo_pos    = 0;      // phase position in samples

static constexpr float kAttackS  = 1.0f / (0.002f * (float)kSampleRate); // 2 ms
static constexpr float kReleaseS = 1.0f / (0.010f * (float)kSampleRate); // 10 ms
// gain staging: peak sum is capped at ~1.0 in every octaver mode. 3 plain
// oscs x 0.20 = 0.6 (the verified pre-Phase-8 level); with the octaver the
// three +1 layers join at 1/6 each so 6 active oscs also sum to ~1.0.
static constexpr float kOscGain      = 0.20f;               // octaver off
static constexpr float kOscGainOct   = 1.0f / 6.0f;         // octaver on

static inline float midi_to_freq(float n) {
  return 440.0f * powf(2.0f, (n - 69.0f) / 12.0f);
}

void synth_init() {
  s_voice = Voice{};
  s_stack_len = 0;
  s_lfo_period = 0;
  s_lfo_wave = 0;
  s_lfo_depth = 0.0f;
  s_lfo_pos = 0;
  for (int i = 0; i < kOscCount; i++) {
    s_osc_type[i]   = OscType::Square;
    s_osc_offset[i] = 0;
    s_osc_fine[i]   = 0;
  }
  s_glide_ms = 0.0f;
  s_octaver_mode = 0;
  s_crush_bits = 16;
  s_crush_hold = 1;
  s_hold_cnt = 0;
  s_hold_val = 0.0f;
}

// ------------------------------------------------------------------
// per-osc destination increments for the current target note. Fine-tune
// (patch-level cents) folds into the effective note as a fraction of a
// semitone — the octaver layers inherit it, glide and the sequencer are
// untouched (no per-sample cost).
static void voice_update_targets() {
  const float sr = (float)kSampleRate;
  for (int o = 0; o < kOscCount; o++) {
    float eff = (float)s_voice.note + (float)s_osc_offset[o]
              + (float)s_osc_fine[o] / 100.0f;
    if (eff < 0.0f)   eff = 0.0f;      // clamp below the audible MIDI range
    if (eff > 127.0f) eff = 127.0f;
    s_voice.target_inc[o] = midi_to_freq(eff) / sr;
  }
  // octaver layers: one copy per oscillator, one octave above it — with
  // per-osc offsets sequenced the layers follow the chord, not the base
  // note (C4+E4+G4 -> also C5+E5+G5)
  for (int o = 0; o < kOscCount; o++) {
    if (s_octaver_mode) {
      float eff = (float)s_voice.note + (float)s_osc_offset[o]
                + (float)s_osc_fine[o] / 100.0f + 12.0f;
      if (eff < 0.0f)   eff = 0.0f;
      if (eff > 127.0f) eff = 127.0f;
      s_voice.layer_target[o] = midi_to_freq(eff) / sr;
    } else {
      s_voice.layer_target[o] = 0.0f;
    }
  }
}

static float glide_coeff() {
  // tau = glide_ms/3 so we reach ~95% within the glide time
  float tau = s_glide_ms / 3000.0f;
  return expf(-1.0f / (tau * (float)kSampleRate));
}

// snap the increments straight to their targets for a no-glide note change.
// The octaver layers MUST be snapped here too: outside an active glide their
// increments are only ever written by the snap-on-enable in
// synth_set_octaver(), so without this they would keep sounding the pitch
// the note had when the octaver was switched on ("fixed" octaver notes).
static void voice_snap_increments() {
  Voice &v = s_voice;
  for (int o = 0; o < kOscCount; o++) v.inc[o] = v.target_inc[o];
  for (int o = 0; o < kOscCount; o++) v.layer_inc[o] = v.layer_target[o];
}

static void stack_remove(uint8_t note) {
  for (int i = 0; i < s_stack_len; i++) {
    if (s_stack[i] == note) {
      for (int j = i; j < s_stack_len - 1; j++) s_stack[j] = s_stack[j + 1];
      s_stack_len--;
      return;
    }
  }
}

// ------------------------------------------------------------------
void synth_note_on(uint8_t note) {
  if (note > 127) return;
  Voice &v = s_voice;

  stack_remove(note);                    // no duplicates in the stack
  if (s_stack_len == kStackSize) {       // full: drop the oldest held note
    for (int i = 1; i < kStackSize; i++) s_stack[i - 1] = s_stack[i];
    s_stack_len--;
  }
  s_stack[s_stack_len++] = note;

  v.note = note;
  voice_update_targets();

  if (s_glide_ms > 0.0f && v.has_played) {
    // portamento: slew exponentially from the last sounded pitch; the
    // oscillators keep their phase, only the increments move
    v.glide_a = glide_coeff();
  } else {
    voice_snap_increments();
  }

  if (v.gate <= 0.0f)      v.gate_dir = +1;   // attack from silence
  else if (v.gate_dir < 0) v.gate_dir = +1;   // re-attack out of a release ramp
  // else: legato over a sounding note — the gate stays open
  v.has_played = true;
}

void synth_note_off(uint8_t note) {
  Voice &v = s_voice;
  bool was_top = (s_stack_len > 0 && s_stack[s_stack_len - 1] == note);
  stack_remove(note);

  if (s_stack_len == 0) {
    if (was_top) v.gate_dir = -1;          // nothing held: release ramp
    return;
  }
  if (!was_top) return;                    // releasing a lower key: no sonic change

  // last-note-priority fallback: glide to the most recent still-held note
  v.note = s_stack[s_stack_len - 1];
  voice_update_targets();
  if (s_glide_ms > 0.0f) {
    v.glide_a = glide_coeff();
  } else {
    voice_snap_increments();
  }
}

void synth_all_notes_off() {
  s_stack_len = 0;
  if (s_voice.gate > 0.0f || s_voice.gate_dir > 0) s_voice.gate_dir = -1;
}

void synth_voice_reset() {
  s_voice = Voice{};
  s_stack_len = 0;
  s_hold_cnt = 0;
  s_hold_val = 0.0f;
  s_lfo_pos = 0;   // both WAV normalize passes start from phase 0
}

// ------------------------------------------------------------------
void synth_set_osc_type(int osc, OscType type) {
  if (osc < 0 || osc >= kOscCount) return;
  if ((int)type > (int)OscType::Sine) return;
  s_osc_type[osc] = type;
}

void synth_set_osc_offset(int osc, int8_t semitones) {
  if (osc < 0 || osc >= kOscCount) return;
  if (semitones < kOffsetMin) semitones = kOffsetMin;
  if (semitones > kOffsetMax) semitones = kOffsetMax;
  if (s_osc_offset[osc] == semitones) return;
  s_osc_offset[osc] = semitones;
  // live edit: retune the sounding note immediately
  voice_update_targets();
}

void synth_set_osc_fine(int osc, int8_t cents) {
  if (osc < 0 || osc >= kOscCount) return;
  if (cents < kFineMin) cents = kFineMin;
  if (cents > kFineMax) cents = kFineMax;
  if (s_osc_fine[osc] == cents) return;
  s_osc_fine[osc] = cents;
  // live edit: retune the sounding note immediately
  voice_update_targets();
}

void synth_set_glide_ms(float ms) { s_glide_ms = ms > 0.0f ? ms : 0.0f; }

// ------------------------------------------------------------------
void synth_set_octaver(int mode) {
  if (mode < 0) mode = 0;
  if (mode > 1) mode = 1;
  if (s_octaver_mode == mode) return;
  s_octaver_mode = mode;
  voice_update_targets();
  // late-joining layers snap straight to pitch (a finished glide would
  // otherwise leave their increments at 0 forever)
  for (int o = 0; o < kOscCount; o++) {
    if (s_octaver_mode) s_voice.layer_inc[o] = s_voice.layer_target[o];
    else                s_voice.layer_inc[o] = 0.0f;
  }
}
int synth_octaver() { return s_octaver_mode; }

void synth_set_crush_bits(int bits) {
  if (bits < 2)   bits = 2;
  if (bits > 16)  bits = 16;
  s_crush_bits = bits;
}
int synth_crush_bits() { return s_crush_bits; }

void synth_set_crush_hold(int hold) {
  if (hold < 1)  hold = 1;
  if (hold > 64) hold = 64;
  s_crush_hold = hold;
}
int synth_crush_hold() { return s_crush_hold; }

// ------------------------------------------------------------------
// v1.3 gate-LFO
void synth_set_gate_lfo(uint32_t period_samples, int wave, int amount_pct) {
  if (amount_pct < 0)   amount_pct = 0;
  if (amount_pct > 100) amount_pct = 100;
  s_lfo_period = period_samples;
  s_lfo_wave   = wave ? 1 : 0;
  s_lfo_depth  = (float)amount_pct / 100.0f;
  // a shrunk period must not strand the phase outside the new cycle
  if (s_lfo_period && s_lfo_pos >= s_lfo_period)
    s_lfo_pos %= s_lfo_period;
}

void synth_gate_lfo_resync() { s_lfo_pos = 0; }

OscType synth_osc_type(int osc) {
  return (osc >= 0 && osc < kOscCount) ? s_osc_type[osc] : OscType::Square;
}
int8_t synth_osc_offset(int osc) {
  return (osc >= 0 && osc < kOscCount) ? s_osc_offset[osc] : (int8_t)0;
}
int8_t synth_osc_fine(int osc) {
  return (osc >= 0 && osc < kOscCount) ? s_osc_fine[osc] : (int8_t)0;
}
float synth_glide_ms() { return s_glide_ms; }

int  synth_note_stack_size() { return s_stack_len; }
bool synth_note_is_held(uint8_t note) {
  for (int i = 0; i < s_stack_len; i++)
    if (s_stack[i] == note) return true;
  return false;
}
uint8_t synth_current_note() {
  return s_stack_len > 0 ? s_stack[s_stack_len - 1] : (uint8_t)0xFF;
}

// output level of the last rendered block (post-FX peak, 0..1, with a
// slow decay across blocks) — for the UI's VU meter
static float s_level = 0.0f;
float synth_level() { return s_level; }

// ------------------------------------------------------------------
// sequencer hooks
void synth_seq_trigger(uint8_t root_note) {
  Voice &v = s_voice;
  v.note = root_note;
  voice_update_targets();
  if (s_glide_ms > 0.0f && v.has_played) {
    v.glide_a = glide_coeff();               // glide from the last pitch
  } else {
    voice_snap_increments();
  }
  // fresh step: open the gate from silence if closed; if it is already
  // sounding (or mid-release) just make sure it is not releasing —
  // no hard gate reset, so there is no click at the step boundary
  v.gate_dir = +1;
  v.has_played = true;
}

void synth_seq_release() {
  if (s_stack_len == 0 && (s_voice.gate > 0.0f || s_voice.gate_dir > 0))
    s_voice.gate_dir = -1;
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

// sine: bandlimited for free (no PolyBLEP, no aliasing). One sinf per
// sample per oscillator; measured headroom: Phase 1 bring-up rendered a
// sinf/sample voice at 4.1% load, so 6 sines (3 oscs + 3 octaver layers)
// stay far under budget — re-measured in Phase 16 via heartbeat load.
static inline float sine_sample(float phase) {
  return sinf(phase * 6.28318530718f);   // 2*pi, phase 0..1
}

// ------------------------------------------------------------------
void synth_render(int16_t *out, size_t frames) {
  Voice &v = s_voice;
  float peak = 0.0f;
  // gain staging: see the kOscGain constants — peak sum capped ~1.0 in
  // every octaver mode
  const float gain = s_octaver_mode ? kOscGainOct : kOscGain;

  for (size_t n = 0; n < frames; n++) {
    // gate / de-click ramp
    if (v.gate_dir > 0) {
      v.gate += kAttackS;
      if (v.gate >= 1.0f) { v.gate = 1.0f; v.gate_dir = 0; }
    } else if (v.gate_dir < 0) {
      v.gate -= kReleaseS;
      if (v.gate <= 0.0f) { v.gate = 0.0f; v.gate_dir = 0; }
    }

    // gate-LFO (v1.3): advance the phase every frame — time-based, it
    // keeps running through silence — then shape the gain
    float lfo = 1.0f;
    if (s_lfo_period) {
      if (++s_lfo_pos >= s_lfo_period) s_lfo_pos = 0;
      if (s_lfo_depth > 0.0f) {
        const float ph = (float)s_lfo_pos / (float)s_lfo_period;
        const float val = s_lfo_wave ? (1.0f - ph) : ph;
        lfo = (1.0f - s_lfo_depth) + s_lfo_depth * val;
      }
    }

    if (v.gate <= 0.0f && v.gate_dir == 0) {
      // silent: keep the oscillators free-running (glide source for the
      // next note) but skip the wave math
      for (int o = 0; o < kOscCount; o++) {
        v.phase[o] += v.inc[o];
        if (v.phase[o] >= 1.0f) v.phase[o] -= 1.0f;
      }
      for (int L = 0; L < kOscCount; L++) {
        v.layer_phase[L] += v.layer_inc[L];
        if (v.layer_phase[L] >= 1.0f) v.layer_phase[L] -= 1.0f;
      }
      out[n] = 0;
      continue;
    }

    // glide slew (exponential in frequency = linear in increment space)
    if (v.glide_a < 1.0f) {
      const float k = 1.0f - v.glide_a;
      bool done = true;
      for (int o = 0; o < kOscCount; o++) {
        v.inc[o] += (v.target_inc[o] - v.inc[o]) * k;
        if (fabsf(v.inc[o] - v.target_inc[o]) < 1e-7f) v.inc[o] = v.target_inc[o];
        else done = false;
      }
      for (int L = 0; L < kOscCount; L++) {
        v.layer_inc[L] += (v.layer_target[L] - v.layer_inc[L]) * k;
        if (fabsf(v.layer_inc[L] - v.layer_target[L]) < 1e-7f) v.layer_inc[L] = v.layer_target[L];
        else done = false;
      }
      if (done) v.glide_a = 1.0f;
    }

    float acc = 0.0f;
    for (int o = 0; o < kOscCount; o++) {
      const float dt = v.inc[o];
      float s;
      if (s_osc_type[o] == OscType::Sine) {
        s = sine_sample(v.phase[o]);
      } else if (s_osc_type[o] == OscType::Saw) {
        s = saw_sample(v.phase[o], dt);
      } else {
        s = pulse_sample(v.phase[o],
                         s_osc_type[o] == OscType::Pulse ? 0.25f : 0.5f, dt);
      }
      acc += s;
      v.phase[o] += dt;
      if (v.phase[o] >= 1.0f) v.phase[o] -= 1.0f;
    }

    // octaver layers: one copy per oscillator, one octave above it, in its
    // own waveform, gated with the voice. dt>0 guard: a layer whose
    // increment is still 0 (just enabled, before the snap) must not feed
    // poly_blep's division.
    for (int L = 0; L < kOscCount; L++) {
      if (!s_octaver_mode) break;
      const float dt = v.layer_inc[L];
      if (dt <= 0.0f) continue;
      const float ph = v.layer_phase[L];
      if (s_osc_type[L] == OscType::Sine) {
        acc += sine_sample(ph);
      } else if (s_osc_type[L] == OscType::Saw) {
        acc += saw_sample(ph, dt);
      } else {
        acc += pulse_sample(ph, s_osc_type[L] == OscType::Pulse ? 0.25f : 0.5f, dt);
      }
      v.layer_phase[L] += dt;
      if (v.layer_phase[L] >= 1.0f) v.layer_phase[L] -= 1.0f;
    }

    float sm = acc * gain * v.gate * lfo;

    // bitcrusher: sample-hold then bit-depth quantization, post voice-sum
    if (s_crush_hold > 1) {
      if (s_hold_cnt-- <= 0) { s_hold_val = sm; s_hold_cnt = s_crush_hold; }
      sm = s_hold_val;
    }
    if (s_crush_bits < 16) {
      const float levels = (float)(1 << s_crush_bits);
      float x = (sm + 1.0f) * 0.5f;             // to 0..1
      if (x < 0.0f) x = 0.0f;
      if (x > 1.0f) x = 1.0f;
      x = floorf(x * levels) / (levels - 1.0f); // quantize
      sm = x * 2.0f - 1.0f;                     // back to -1..1
    }

    const float ab = fabsf(sm);
    if (ab > peak) peak = ab;
    if (sm > 1.0f) sm = 1.0f;
    else if (sm < -1.0f) sm = -1.0f;
    out[n] = (int16_t)(sm * 32767.0f);
  }

  // block peak -> VU level with a slow decay across blocks
  s_level = (peak > s_level * 0.90f) ? peak : s_level * 0.90f;
}

} // namespace cardsynth
