// CardSynth SD JSON (Phase 18) — host-side unit tests.
// Compiles the REAL firmware/cardsynth/sd_files.cpp against a fake
// sequencer/pattern store and an in-memory SD card, then verifies the
// full round trips: named pattern export -> import (v2 with the
// per-pattern settings block), v1 tolerance, song bundles (chain +
// deduped full patterns -> slots + chain), directory scanning, and
// malformed-input rejection.
//
// Build+run via: powershell tools\test-sdjson.ps1

#include "hoststub/Arduino.h"
#include "hoststub/SD_MMC.h"
#include "hoststub/esp_random.h"

#include "../firmware/cardsynth/sd_files.h"
#include "../firmware/cardsynth/sequencer.h"
#include "../firmware/cardsynth/sd_card.h"

#include <stdio.h>
#include <string.h>

using namespace cardsynth;

SerialClass Serial;
SDMMCStub SD_MMC;
std::map<std::string, FsNode> g_fs;

static int fails = 0;
static void check(int cond, const char *msg) {
  printf("%s: %s\n", cond ? "PASS" : "FAIL", msg);
  if (!cond) fails++;
}

// ------------------------------------------------------------------
// fake pattern bank + song chain (mirrors the real per-pattern fields)
namespace cardsynth {

struct FakePattern {
  int8_t  offsets[kStepCount][kOscCount] = {};
  uint16_t mute = 0;
  uint8_t root = 60;
  int     scale = 4;
  int8_t  fine[kOscCount] = {0, 0, 0};
  int     octaver = 0, bits = 16, hold = 1;
  int     types[kOscCount] = {0, 0, 0};
  int     glide = 0;
  float   bpm = 120.0f;
};
static FakePattern FP[kPatternCount];
static int   g_cur = 0;
static uint8_t g_song[kSongSlots] = {};
static bool  g_song_loop = false;

bool sd_mount() { return true; }
bool sd_mounted() { return true; }

int seq_pattern() { return g_cur; }

uint8_t seq_pat_root(int s)             { return FP[s].root; }
bool    seq_pat_step_muted(int s, int st) { return (FP[s].mute >> st) & 1; }
int8_t  seq_pat_step_offset(int s, int st, int o) { return FP[s].offsets[st][o]; }
int     seq_pat_scale(int s)           { return FP[s].scale; }
float   seq_pat_bpm(int s)             { return FP[s].bpm; }
int8_t  seq_pat_fine(int s, int o)     { return FP[s].fine[o]; }
int     seq_pat_octaver(int s)         { return FP[s].octaver; }
int     seq_pat_crush_bits(int s)      { return FP[s].bits; }
int     seq_pat_crush_hold(int s)      { return FP[s].hold; }
int     seq_pat_osc_type(int s, int o) { return FP[s].types[o]; }
int     seq_pat_glide(int s)           { return FP[s].glide; }

void seq_pat_set_step_mute(int s, int st, bool m) {
  if (m) FP[s].mute |= (uint16_t)(1u << st); else FP[s].mute &= (uint16_t)~(1u << st);
}
void seq_pat_set_step_offset(int s, int st, int o, int8_t v) { FP[s].offsets[st][o] = v; }
void seq_pat_set_root(int s, uint8_t n) { FP[s].root = n; }
void seq_pat_set_scale(int s, int i)    { FP[s].scale = i; }
void seq_pat_set_bpm(int s, float b)    { FP[s].bpm = b; }
void seq_pat_set_fine(int s, int o, int8_t c) { FP[s].fine[o] = c; }
void seq_pat_set_fx(int s, int oct, int bits, int hold) {
  FP[s].octaver = oct; FP[s].bits = bits; FP[s].hold = hold;
}
void seq_pat_set_osc_type(int s, int o, int t) { FP[s].types[o] = t; }
void seq_pat_set_glide(int s, uint8_t ms)      { FP[s].glide = ms; }

int  seq_song_get_slot(int i)          { return g_song[i]; }
void seq_song_set_slot(int i, int p)   { if (i >= 0 && i < kSongSlots) g_song[i] = (uint8_t)p; }
bool seq_song_loop()                   { return g_song_loop; }
void seq_song_set_loop(bool l)         { g_song_loop = l; }
void seq_apply_current_settings()      {}

} // namespace cardsynth

// ------------------------------------------------------------------
static void seed_pattern(int slot) {
  FakePattern &p = FP[slot];
  p = FakePattern{};
  p.root = 62;                       // D4
  p.mute = (1u << 3) | (1u << 11);   // rests at steps 4 and 12
  for (int st = 0; st < kStepCount; st++)
    for (int o = 0; o < kOscCount; o++)
      p.offsets[st][o] = (int8_t)((st * 3 - 12) + o * 7);
  p.scale = 2;                       // 1/4
  p.fine[0] = -37; p.fine[1] = 0; p.fine[2] = 50;
  p.octaver = 1; p.bits = 7; p.hold = 13;
  p.types[0] = 1; p.types[1] = 3; p.types[2] = 2;   // saw, sine, pulse
  p.glide = 50;
}

static bool fields_match(const FakePattern &a, const FakePattern &b) {
  return memcmp(a.offsets, b.offsets, sizeof(a.offsets)) == 0 &&
         a.mute == b.mute && a.root == b.root &&
         a.scale == b.scale &&
         memcmp(a.fine, b.fine, sizeof(a.fine)) == 0 &&
         a.octaver == b.octaver && a.bits == b.bits && a.hold == b.hold &&
         memcmp(a.types, b.types, sizeof(a.types)) == 0 &&
         a.glide == b.glide;
}

int main() {
  // 1) named pattern round trip (v2, settings included)
  {
    seed_pattern(7);
    g_cur = 7;
    check(sdf_export_pattern_named("alpha"), "pattern export");
    check(g_fs.count("/card-synth/patterns/alpha.json") == 1, "pattern file on card");

    FP[12] = FakePattern{};           // wipe the target
    g_cur = 12;
    // import via the SCANNED entry name (with ".json"), exactly as the
    // SD page does — regression: the loader used to double-append the
    // extension and fail every load
    SdFileEntry list[4];
    const int np = sdf_scan_dir("/card-synth/patterns", list, 4);
    int alpha_i = -1;
    for (int i = 0; i < np; i++)
      if (strcmp(list[i].name, "alpha.json") == 0) alpha_i = i;
    check(alpha_i >= 0, "scan finds alpha.json");
    check(sdf_import_pattern_named(list[alpha_i].name),
          "pattern import via listed name");
    check(fields_match(FP[7], FP[12]), "pattern round trip (steps+settings)");
  }

  // 2) v1 tolerance: steps/root/rests only -> pattern applied, settings untouched
  {
    const char *v1 =
      "{\"type\":\"cardsynth-pattern\",\"version\":1,\"index\":5,\"root\":48,\n"
      "\"rests\":[0,0,1,0,0,0,0,0,0,0,0,0,0,0,0,1],\n"
      "\"steps\":[[1,2,3],[4,5,6],[7,8,9],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],"
      "[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0]]}";
    g_fs["/card-synth/patterns/old.json"] = FsNode{false, v1};

    seed_pattern(3);                  // known settings state
    g_cur = 3;
    const FakePattern before = FP[3];
    check(sdf_import_pattern_named("old"), "v1 import");
    check(FP[3].root == 48, "v1 root applied");
    check(FP[3].offsets[1][0] == 4 && FP[3].offsets[0][2] == 3, "v1 steps applied");
    check((FP[3].mute & 1) == 0 && (FP[3].mute & (1u << 2)) != 0 &&
          (FP[3].mute & (1u << 15)) != 0, "v1 rests applied");
    check(FP[3].scale == before.scale && FP[3].bits == before.bits &&
          FP[3].types[1] == before.types[1] && FP[3].glide == before.glide,
          "v1 leaves settings untouched");
  }

  // 3) song bundle: chain + deduped patterns, full restore
  {
    seed_pattern(0);
    seed_pattern(4);
    FP[4].root = 55;                  // make slot 5 distinguishable
    for (int i = 0; i < kSongSlots; i++) g_song[i] = 0;
    g_song[0] = 1;                    // pattern 1 (slot 0)
    g_song[2] = 5;                    // pattern 5 (slot 4)
    g_song[4] = 5;                    // same pattern again (dedup check)
    g_song_loop = true;

    check(sdf_export_song_named("songa"), "bundle export");
    const std::string &j = g_fs["/card-synth/songs/songa.json"].data;
    check(j.find("\"index\":1") != std::string::npos &&
          j.find("\"index\":5") != std::string::npos, "bundle has both patterns");
    // dedup: exactly 2 "index" keys
    int idx_count = 0;
    for (size_t p = j.find("\"index\""); p != std::string::npos;
         p = j.find("\"index\"", p + 1)) idx_count++;
    check(idx_count == 2, "bundle dedups the twice-referenced pattern");

    // wipe everything, restore
    for (int i = 0; i < kPatternCount; i++) FP[i] = FakePattern{};
    for (int i = 0; i < kSongSlots; i++) g_song[i] = 0;
    g_song_loop = false;
    // import via the scanned listed name (regression, same as patterns)
    SdFileEntry slist[8];
    const int nsl = sdf_scan_dir("/card-synth/songs", slist, 8);
    check(nsl == 1 && strcmp(slist[0].name, "songa.json") == 0,
          "song scan finds songa.json");
    check(sdf_import_song_named(slist[0].name), "bundle import via listed name");
    check(g_song[0] == 1 && g_song[2] == 5 && g_song[4] == 5, "bundle chain restored");
    check(g_song_loop, "bundle loop restored");
    check(FP[0].root == 62 && FP[0].scale == 2 && FP[0].types[1] == 3 &&
          FP[0].glide == 50 && FP[0].fine[2] == 50, "bundle slot 1 restored");
    check(FP[4].root == 55, "bundle slot 5 restored");
  }

  // 4) directory scan: patterns then songs, with sizes
  {
    SdFileEntry list[8];
    const int np = sdf_scan_dir("/card-synth/patterns", list, 8);
    check(np == 2, "pattern scan count");
    check(np > 0 &&
          (strcmp(list[0].name, "alpha.json") == 0 ||
           strcmp(list[1].name, "alpha.json") == 0), "pattern scan name");
    check(np > 0 && list[0].size > 100, "pattern scan size");
    const int ns = sdf_scan_dir("/card-synth/songs", list, 8);
    check(ns == 1 && strcmp(list[0].name, "songa.json") == 0, "song scan");
  }

  // 5) malformed: missing rests -> import fails, store untouched
  {
    const char *bad =
      "{\"type\":\"cardsynth-pattern\",\"version\":2,\"root\":60,"
      "\"steps\":[[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],"
      "[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0]]}";
    g_fs["/card-synth/patterns/bad.json"] = FsNode{false, bad};
    g_cur = 9;
    const FakePattern before = FP[9];
    check(!sdf_import_pattern_named("bad"), "malformed import rejected");
    check(memcmp(FP[9].offsets, before.offsets, sizeof(before.offsets)) == 0 &&
          FP[9].root == before.root, "malformed import left the slot alone");
  }

  // 6) blank name -> prefixed GUID fallback (pattern_ / songproject_)
  {
    g_cur = 0;
    seed_pattern(0);
    check(sdf_export_pattern_named(""), "blank-name pattern export");
    check(sdf_export_song_named(""), "blank-name song export");
    SdFileEntry list[8];
    const int n = sdf_scan_dir("/card-synth/patterns", list, 8);
    check(n == 4, "GUID-fallback file listed");
    bool pat_prefixed = false;
    for (int i = 0; i < n; i++)
      if (strncmp(list[i].name, "pattern_", 8) == 0) pat_prefixed = true;
    check(pat_prefixed, "pattern GUID fallback is pattern_-prefixed");
    const int ns = sdf_scan_dir("/card-synth/songs", list, 8);
    bool song_prefixed = false;
    for (int i = 0; i < ns; i++)
      if (strncmp(list[i].name, "songproject_", 12) == 0) song_prefixed = true;
    check(ns == 2 && song_prefixed, "song GUID fallback is songproject_-prefixed");
    // and the generated names load back (round trip via listed name)
    for (int i = 0; i < ns; i++)
      if (strncmp(list[i].name, "songproject_", 12) == 0)
        check(sdf_import_song_named(list[i].name),
              "GUID-named bundle reloads");
  }

  printf("\n%s (%d failure(s))\n", fails ? "TESTS FAILED" : "ALL TESTS PASSED", fails);
  return fails ? 1 : 0;
}
