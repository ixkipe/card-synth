#include "wav_export.h"

#include "audio_core.h"
#include "sd_card.h"
#include "sequencer.h"
#include "synth_engine.h"
#include "SD_MMC.h"

#include "esp_random.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>

namespace cardsynth {

static constexpr int      kBufFrames    = 2048;   // 4 KB write bursts
static constexpr uint64_t kTailSamples  = 4410;   // 100 ms release tail
static constexpr int      kSongSlotMax  = 32;     // mirrors kSongSlots

enum ExPhase : uint8_t { EX_IDLE = 0, EX_PEAK = 1, EX_WRITE = 2 };

static uint8_t  s_phase = EX_IDLE;
static bool     s_failed = false;

static int      s_filled[kSongSlotMax];
static int      s_filled_n = 0;
static int      s_pos = 0;             // index into s_filled
static int      s_step = 0;            // step within the current pattern
static uint64_t s_step_len = 0;        // samples per step (tempo/scale)
static uint64_t s_in_step = 0;
static uint64_t s_total = 0;           // samples incl. tail
static uint64_t s_done = 0;
static uint64_t s_tail_left = 0;
static int16_t  s_peak = 0;
static float    s_gain = 1.0f;
static uint64_t s_bytes = 0;
static uint32_t s_t0 = 0;
static char     s_name[48] = "";
static int16_t  s_buf[kBufFrames];
static File     s_file;
// 50% note gate (v1.2): the current slot's gate state; the half-step
// release fires once per step, exactly like the live sequencer's
static bool     s_gate_half = false;
static bool     s_gate_done = true;

// ------------------------------------------------------------------
static uint64_t umin64(uint64_t a, uint64_t b) { return a < b ? a : b; }

// fire the current step of the current pattern on the offline voice
static void fire_current() {
  const int slot = s_filled[s_pos];
  s_gate_half = seq_pat_gate(slot) != 0;
  s_gate_done = true;                  // nothing scheduled until a trigger
  if (seq_pat_step_muted(slot, s_step)) {
    synth_seq_release();               // rest: sequencer gate off
    return;
  }
  for (int o = 0; o < 3; o++)
    synth_set_osc_offset(o, seq_pat_step_offset(slot, s_step, o));
  synth_seq_trigger(seq_pat_root(slot));
  s_gate_done = false;                 // 50% gate: release at the half step
}

// enter a chain slot: push THAT slot's scale/tempo/fine/FX into the live
// state and recompute this slot's step length (per-pattern settings,
// Phase 19), then fire its first step
static void enter_slot() {
  const int slot = s_filled[s_pos];
  seq_pat_push_settings(slot);
  synth_gate_lfo_resync();   // each slot's LFO restarts on its downbeat
  const float bpm = seq_pat_bpm(slot);
  const int den = 1 << seq_pat_scale(slot);
  s_step_len = (uint64_t)(60.0f / bpm * (4.0f / (float)den) * 44100.0f + 0.5f);
  if (s_step_len == 0) s_step_len = 1;   // paranoia: never stall the walk
  fire_current();
}

// called when the current step has fully rendered
static void advance_position() {
  s_in_step = 0;
  s_step++;
  if (s_step < 16) { fire_current(); return; }
  s_step = 0;
  s_pos++;
  if (s_pos < s_filled_n) { enter_slot(); return; }
  // chain done: release + tail, one pass (loop flag ignored)
  synth_seq_release();
  s_tail_left = kTailSamples;
}

static void reset_render_state() {
  synth_voice_reset();                 // identical seed for both passes
  s_pos = 0;
  s_step = 0;
  s_in_step = 0;
  s_done = 0;
  s_tail_left = 0;
  enter_slot();   // fire slot 0 step 1 (was never fired before — the
                  // chain's first step used to render as silence)
}

static void fail(const char *what) {
  if (s_phase == EX_IDLE) return;        // already failed/finished
  Serial.printf("[wav] EXPORT FAILED: %s\n", what);
  if (s_file) s_file.close();
  char path[64];
  snprintf(path, sizeof(path), "/card-synth/%s", s_name);
  SD_MMC.remove(path);                 // no partial files on the card
  s_phase = EX_IDLE;
  s_failed = true;
  audio_core_set_bypass(false);
  seq_apply_current_settings();        // restore the live pattern's settings
}

// 44-byte canonical PCM WAV header (mono 16-bit 44.1 kHz)
static bool write_header(uint32_t data_size) {
  uint8_t h[44];
  memcpy(h +  0, "RIFF", 4);
  const uint32_t riff = 36 + data_size;
  memcpy(h +  4, &riff, 4);
  memcpy(h +  8, "WAVE", 4);
  memcpy(h + 12, "fmt ", 4);
  const uint32_t fmt = 16;
  memcpy(h + 16, &fmt, 4);
  const uint16_t pcm = 1, ch = 1, align = 2, bits = 16;
  memcpy(h + 20, &pcm, 2);
  memcpy(h + 22, &ch, 2);
  const uint32_t rate = 44100, brate = 44100 * 2;
  memcpy(h + 24, &rate, 4);
  memcpy(h + 28, &brate, 4);
  memcpy(h + 32, &align, 2);
  memcpy(h + 34, &bits, 2);
  memcpy(h + 36, "data", 4);
  memcpy(h + 40, &data_size, 4);
  return s_file.write(h, 44) == 44;
}

// the current pass has rendered everything: transition (or finish)
static void finish_pass() {
  if (s_phase == EX_PEAK) {
    s_gain = s_peak > 0 ? 32767.0f / (float)s_peak : 1.0f;
    SD_MMC.mkdir("/card-synth");
    char path[64];
    snprintf(path, sizeof(path), "/card-synth/%s", s_name);
    s_file = SD_MMC.open(path, FILE_WRITE, true);
    if (!s_file) { fail("cannot create file"); return; }
    if (!write_header((uint32_t)(s_total * 2))) { fail("header write"); return; }
    reset_render_state();
    s_phase = EX_WRITE;
    s_bytes = 0;
    Serial.printf("[wav] peak %d, gain %.4f - writing %s\n",
                  s_peak, s_gain, s_name);
  } else {                             // EX_WRITE
    s_file.close();
    // verify what actually landed on the card: close() flushes the FATFS
    // cache (directory entry + FAT + tail sectors) — a silent failure
    // there would otherwise report success with nothing on the card
    char path[64];
    snprintf(path, sizeof(path), "/card-synth/%s", s_name);
    File v = SD_MMC.open(path, FILE_READ);
    const int32_t on_card = v ? (int32_t)v.size() : -1;
    if (v) v.close();
    const int32_t expect = (int32_t)(s_total * 2) + 44;
    if (on_card != expect) {
      char det[96];
      snprintf(det, sizeof(det), "on-card %d bytes, expected %d",
               on_card, expect);
      fail(det);
      return;
    }
    s_phase = EX_IDLE;
    const uint32_t ms = millis() - s_t0;
    seq_apply_current_settings();        // restore the live pattern's settings
    Serial.printf("[wav] export done: %s, %llu KB in %u ms, gain %.3f (verified on card)\n",
                  s_name, (unsigned long long)(s_bytes / 1024),
                  (unsigned)ms, s_gain);
  }
}

// ------------------------------------------------------------------
bool wav_export_start(const char *name) {
  if (wav_export_active()) return false;
  if (!sd_mount()) { Serial.println("[wav] no card"); return false; }

  // stop the sequencer: its live clock would fight the offline render
  seq_song_run(false);

  // one pass over the filled chain slots (order 0..31, empty skipped)
  s_filled_n = 0;
  for (int i = 0; i < kSongSlotMax; i++) {
    const int p = seq_song_get_slot(i);
    if (p) s_filled[s_filled_n++] = p - 1;
  }
  if (s_filled_n == 0) { Serial.println("[wav] nothing chained"); return false; }

  // total length: each slot renders with ITS OWN tempo/scale (per-pattern
  // settings), so sum the per-slot step lengths
  s_total = kTailSamples;
  for (int i = 0; i < s_filled_n; i++) {
    const int slot = s_filled[i];
    const float bpm = seq_pat_bpm(slot);
    const int den = 1 << seq_pat_scale(slot);   // scale 0..4 -> 1/1..1/16
    const uint64_t len =
      (uint64_t)(60.0f / bpm * (4.0f / (float)den) * 44100.0f + 0.5f);
    if (len == 0) { Serial.println("[wav] bad tempo"); return false; }
    s_total += 16ULL * len;
  }

  // name: sanitize the user input (alphanumeric, <= 30), empty -> GUID
  char clean[32];
  int n = 0;
  if (name) {
    for (const char *p = name; *p && n < 30; p++)
      if ((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
          (*p >= 'a' && *p <= 'z'))
        clean[n++] = *p;
  }
  clean[n] = 0;
  if (n == 0) {
    // song_<guid>.wav: GUID v4 from the hardware RNG (the ADV has no RTC)
    uint8_t g[16];
    for (int i = 0; i < 16; i += 4) {
      const uint32_t r = esp_random();
      memcpy(g + i, &r, 4);
    }
    g[6] = (g[6] & 0x0f) | 0x40;
    g[8] = (g[8] & 0x3f) | 0x80;
    snprintf(s_name, sizeof(s_name),
             "song_%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x.wav",
             g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7],
             g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
  } else {
    snprintf(s_name, sizeof(s_name), "%s.wav", clean);
  }

  audio_core_set_bypass(true);         // silence the live stream, own the voice
  s_peak = 0;
  s_gain = 1.0f;
  s_bytes = 0;
  s_failed = false;
  s_t0 = millis();
  reset_render_state();
  s_phase = EX_PEAK;
  Serial.printf("[wav] export start: %d slot(s), %llu samples (%.1f s), "
                "first step %llu samples, file %s\n",
                s_filled_n, (unsigned long long)s_total,
                (float)s_total / 44100.0f, (unsigned long long)s_step_len,
                s_name);
  return true;
}

bool wav_export_active() { return s_phase != EX_IDLE; }
bool wav_export_failed() { return s_failed; }
int  wav_export_progress() {
  return s_total ? (int)(s_done * 100 / s_total) : 0;
}
int  wav_export_pass() { return s_phase == EX_WRITE ? 2 : 1; }
uint64_t wav_export_bytes() { return s_bytes; }
const char *wav_export_name() { return s_name; }

void wav_export_abort() {
  if (wav_export_active()) fail("aborted");
}

// one pump per UI loop pass: fill (and on pass 2 write) one ~4 KB buffer.
// Returns true when the export has finished (success or failure).
bool wav_export_tick() {
  if (s_phase == EX_IDLE) return true;

  const uint8_t phase0 = s_phase;
  int made = 0;
  bool pass_ended = false;   // the pass finished mid-buffer this tick
  while (made < kBufFrames && !pass_ended && s_phase == phase0) {
    if (s_tail_left > 0) {
      const size_t n = (size_t)umin64((uint64_t)(kBufFrames - made), s_tail_left);
      synth_render(s_buf + made, n);   // gate closed: renders the release
      s_tail_left -= n;
      s_done += n;
      made += n;
      if (s_tail_left == 0) pass_ended = true;   // finish AFTER the write
      continue;
    }
    if (s_in_step >= s_step_len) advance_position();
    if (s_tail_left > 0) continue;     // chain just ended: render the tail
    const size_t n = (size_t)umin64((uint64_t)(kBufFrames - made),
                                    s_step_len - s_in_step);
    synth_render(s_buf + made, n);
    s_in_step += n;
    s_done += n;
    made += n;
    // 50% gate: close the gate at the half-step point (the release ramp
    // renders through the same offline voice — matches live playback)
    if (s_gate_half && !s_gate_done && s_in_step >= (s_step_len >> 1)) {
      synth_seq_release();
      s_gate_done = true;
    }
  }

  if (phase0 == EX_PEAK) {
    for (int i = 0; i < made; i++) {
      const int16_t a = s_buf[i] < 0 ? (int16_t)(-s_buf[i]) : s_buf[i];
      if (a > s_peak) s_peak = a;
    }
  } else if (phase0 == EX_WRITE) {
    if (s_gain != 1.0f) {
      for (int i = 0; i < made; i++) {
        float x = (float)s_buf[i] * s_gain;
        if (x > 32767.0f) x = 32767.0f;
        else if (x < -32767.0f) x = -32767.0f;
        s_buf[i] = (int16_t)x;
      }
    }
    if (made > 0) {
      if (s_file.write((uint8_t *)s_buf, made * 2) != made * 2) {
        fail("write error");
        return true;
      }
      s_bytes += made * 2;
    }
  }

  // the pass's last buffer is on the card (or counted) — NOW transition
  if (pass_ended) finish_pass();
  return s_phase == EX_IDLE;
}

} // namespace cardsynth
