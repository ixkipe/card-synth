#pragma once
// CardSynth SD import/export (Phase 18): hand-rolled JSON round-trips of
// NAMED pattern files and NAMED self-contained song bundles.
// Human-editable on a PC; no JSON library dependency.
//
// File layout on the card:
//   /card-synth/patterns/<name>.json — JSON v2 pattern: steps/rests/root
//                                      + a "settings" block with all the
//                                      per-pattern values (scale, bpm,
//                                      fine, FX, osc types, glide).
//                                      v1 files (steps/root/rests only)
//                                      still import, pattern-only.
//   /card-synth/songs/<name>.json    — self-contained song bundle: the
//                                      32-slot chain + loop + FULL v2
//                                      pattern data for every referenced
//                                      slot (deduped). Depends on
//                                      nothing external.
//
// Import semantics:
//   pattern -> loads into the CURRENT pattern (settings included)
//   bundle  -> restores the bundled patterns into their recorded slot
//              numbers (overwriting what is there) and loads the chain.

#include <stdint.h>

namespace cardsynth {

// directory listing (one flat list of file names incl. ".json")
struct SdFileEntry {
  char name[40];   // file name incl. ".json" (30-char name + ext)
  int  size;       // bytes, -1 unknown
};
int sdf_scan_dir(const char *sub, SdFileEntry *out, int max);

bool sdf_export_pattern_named(const char *name);  // current pattern
bool sdf_import_pattern_named(const char *name);  // -> current pattern
bool sdf_export_song_named(const char *name);     // chain as bundle
bool sdf_import_song_named(const char *name);     // -> slots + chain

} // namespace cardsynth
