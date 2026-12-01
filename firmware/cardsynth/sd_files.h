#pragma once
// CardSynth SD import/export: hand-rolled JSON round-trips for patterns,
// the song chain and the FX settings. Human-editable on a PC; sizes are
// tiny (a pattern is ~400 bytes), so no JSON library dependency.
//
// File layout on the card:
//   /card-synth/song.json          — the 32-slot chain + loop flag
//   /card-synth/fx.json            — octaver + bitcrusher
//   /card-synth/patterns/pNN.json  — pattern slot NN (file name = slot)
//
// A pattern file carries a "meta" block (osc types, glide) for reference
// on the PC, but import applies ONLY the pattern itself (steps, rests,
// root) — the patch stays untouched.

#include <stdint.h>

namespace cardsynth {

bool sdf_export_pattern(int slot);   // slot 0..49 -> patterns/pNN.json
bool sdf_import_pattern(int slot);   // patterns/pNN.json -> slot
bool sdf_export_song();
bool sdf_import_song();
bool sdf_export_fx();
bool sdf_import_fx();

int  sdf_file_size(const char *path);  // -1 = missing, else bytes (mounts)

} // namespace cardsynth
