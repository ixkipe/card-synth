#pragma once
// CardSynth song -> WAV export (offline render + normalize).
//
// Renders the current song chain through the real engine (same voice,
// step logic and FX as playback) without realtime pacing, in two passes:
// pass 1 scans the peak, pass 2 writes mono 16-bit 44.1 kHz PCM with the
// scale factor that puts the peak at full scale (+0 dB). The render task
// is bypassed (audio_core_set_bypass) while the export owns the voice.
//
// The caller pumps wav_export_tick() once per loop pass — one ~4 KB
// buffer per pass keeps the UI loop responsive (watchdog-safe) and the
// export screen responsive. ESC calls wav_export_abort().
//
// Naming: pass a name (alphanumeric, <= 30 chars) or an empty string —
// the empty string falls back to song_<guid>.wav with a random GUID from
// esp_random() (the ADV has no RTC). Overwrites an existing file.

#include <stdint.h>

namespace cardsynth {

bool wav_export_start(const char *name);  // false = no card / empty chain
bool wav_export_active();
bool wav_export_failed();                 // meaningful once inactive
int  wav_export_progress();               // 0..100 (scan + write passes)
int  wav_export_pass();                   // 1 = peak scan, 2 = write
uint64_t wav_export_bytes();              // bytes written to the card
const char *wav_export_name();            // final file name (no dir)
bool wav_export_tick();                   // true = export finished
void wav_export_abort();

} // namespace cardsynth
