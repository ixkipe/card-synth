#include "sd_files.h"

#include "sd_card.h"
#include "sequencer.h"
#include "synth_engine.h"
#include "SD_MMC.h"

#include "esp_random.h"

#include <Arduino.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace cardsynth {

static const char *kDir       = "/card-synth";
static const char *kPatDir    = "/card-synth/patterns";
static const char *kSongDir   = "/card-synth/songs";

// bundle import cap: 50 patterns x ~500 bytes of JSON is ~25 KB; 64 KB
// is a generous ceiling that still refuses runaway files
static constexpr int kImportMax = 64 * 1024;

static const char *kOscName[4] = { "square", "saw", "pulse", "sine" };

// ------------------------------------------------------------------
// minimal JSON helpers (tolerant of whitespace; numbers only). The _b
// variants take an END bound so the bundle scanner can parse one object
// at a time out of a multi-object file.
static const char *json_value_after(const char *s, const char *key,
                                    const char *end) {
  char pat[32];
  snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char *p = strstr(s, pat);
  if (!p || (end && p >= end)) return nullptr;
  p += strlen(pat);
  if (end && p >= end) return nullptr;
  p = strchr(p, ':');
  if (!p || (end && p >= end)) return nullptr;
  return p + 1;
}

static int json_scalar_int(const char *s, const char *key, const char *end,
                           int def) {
  const char *p = json_value_after(s, key, end);
  if (!p) return def;
  return (int)strtol(p, nullptr, 10);
}

static float json_scalar_float(const char *s, const char *key, const char *end,
                               float def) {
  const char *p = json_value_after(s, key, end);
  if (!p) return def;
  return strtof(p, nullptr);
}

// collect up to max integers from the array after "key" (handles nested
// arrays; returns the count, or -1 if the key/array is missing)
static int json_array_ints(const char *s, const char *key, int *out, int max,
                           const char *end) {
  const char *p = json_value_after(s, key, end);
  if (!p) return -1;
  while (p != end && *p && *p != '[') {
    if (*p == '}') return -1;   // hit the end of an object: no array here
    p++;
  }
  if (!p || p == end || *p != '[') return -1;
  p++;
  int n = 0, depth = 1;
  while (p != end && *p && depth > 0) {
    if (*p == '[') { depth++; p++; continue; }
    if (*p == ']') {
      depth--;
      if (depth == 0) break;
      p++;
      continue;
    }
    if (n < max && (*p == '-' || isdigit((unsigned char)*p))) {
      out[n++] = (int)strtol(p, (char **)&p, 10);
      continue;
    }
    p++;
  }
  return n;
}

// array of oscillator names after "key" ("square"/"saw"/"pulse"/"sine");
// returns the count (0..3), -1 if missing
static int json_array_osc(const char *s, const char *key, int *out,
                          const char *end) {
  const char *p = json_value_after(s, key, end);
  if (!p) return -1;
  while (p != end && *p && *p != '[') {
    if (*p == '}') return -1;
    p++;
  }
  if (!p || p == end || *p != '[') return -1;
  int n = 0;
  while (p != end && *p && *p != ']' && n < kOscCount) {
    if (*p != '"') { p++; continue; }
    p++;
    const char *q = p;
    while (p != end && *p && *p != '"') p++;
    if (p == end || !*p) break;
    const int len = (int)(p - q);
    int v = 0;   // square
    if      (len == 3 && strncmp(q, "saw", 3) == 0)   v = 1;
    else if (len == 5 && strncmp(q, "pulse", 5) == 0) v = 2;
    else if (len == 4 && strncmp(q, "sine", 4) == 0)  v = 3;
    out[n++] = v;
    p++;
  }
  return n;
}

// sanitize a user name into a file path under dir (alnum only — the
// naming modal already enforces this, belt and braces). A trailing
// ".json" in the input is stripped FIRST: the loaders pass the LISTED
// file name (with extension) while the savers pass the typed base name —
// both must land on the same file.
static bool entry_path(const char *dir, const char *name, const char *ext,
                       char *out, size_t len) {
  char raw[40];
  snprintf(raw, sizeof(raw), "%s", name ? name : "");
  const size_t rl = strlen(raw);
  if (rl > 5 && strcasecmp(raw + rl - 5, ".json") == 0) raw[rl - 5] = 0;
  char clean[32];
  int n = 0;
  // underscore is allowed too: the GUID fallback names carry it, and
  // keeping it makes listed names round-trip (the on-device modal never
  // produces one, and '_' is path-safe)
  for (const char *p = raw; *p && n < 30; p++)
    if ((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
        (*p >= 'a' && *p <= 'z') || (*p == '_'))
      clean[n++] = *p;
  clean[n] = 0;
  if (n == 0) return false;
  snprintf(out, len, "%s/%s%s", dir, clean, ext);
  return true;
}

// blank names fall back to a prefixed random name (no RTC on the ADV;
// GUID from the hardware RNG, like the WAV export). Built directly —
// these names are generated here and already safe, so they must NOT go
// through entry_path()'s sanitizer (it would strip the underscore).
static void guid_pattern_path(char *out, size_t len) {
  snprintf(out, len, "%s/pattern_%08lx.json", kPatDir,
           (unsigned long)esp_random());
}
static void guid_song_path(char *out, size_t len) {
  snprintf(out, len, "%s/songproject_%08lx.json", kSongDir,
           (unsigned long)esp_random());
}

// ------------------------------------------------------------------
// read a whole file into a heap buffer (NUL-terminated); the caller
// frees it. Returns nullptr on failure (missing / too big / OOM).
static char *read_file(const char *path, int *out_size) {
  if (!sd_mount()) return nullptr;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) {
    Serial.printf("[sd] import: %s missing\n", path);
    return nullptr;
  }
  const int size = (int)f.size();
  if (size <= 0 || size >= kImportMax) {
    f.close();
    Serial.printf("[sd] import: %s bad size %d\n", path, size);
    return nullptr;
  }
  char *buf = (char *)malloc(size + 1);
  if (!buf) { f.close(); return nullptr; }
  const int got = f.read((uint8_t *)buf, size);
  buf[got] = 0;
  f.close();
  if (got != size) { free(buf); return nullptr; }
  *out_size = size;
  return buf;
}

// ------------------------------------------------------------------
// apply one parsed pattern object (steps, rests, root + optional
// settings) to a slot. s..end bound the object (end = file end for
// single-pattern files). Returns false on structural failure.
static bool parse_pattern_obj(const char *s, const char *end, int slot) {
  if (slot < 0 || slot >= kPatternCount) return false;

  int steps[48], rests[16];
  const int ns = json_array_ints(s, "steps", steps, 48, end);
  const int nr = json_array_ints(s, "rests", rests, 16, end);
  const int root = json_scalar_int(s, "root", end, -1);
  if (ns != 48 || nr != 16 || root < 0 || root > 127) {
    Serial.printf("[sd] import: bad pattern content in slot %d "
                  "(steps %d, rests %d, root %d)\n", slot + 1, ns, nr, root);
    return false;
  }

  for (int st = 0; st < kStepCount; st++)
    seq_pat_set_step_mute(slot, st, rests[st] != 0);
  for (int st = 0; st < kStepCount; st++)
    for (int o = 0; o < kOscCount; o++)
      seq_pat_set_step_offset(slot, st, o, (int8_t)steps[st * kOscCount + o]);
  seq_pat_set_root(slot, (uint8_t)root);

  // settings block (v2; a v1 file has none -> pattern-only import)
  if (json_value_after(s, "settings", end)) {
    seq_pat_set_scale(slot, json_scalar_int(s, "scale", end, 4));
    float bpm = json_scalar_float(s, "bpm", end, 120.0f);
    if (bpm < 20.0f)  bpm = 20.0f;
    if (bpm > 300.0f) bpm = 300.0f;
    seq_pat_set_bpm(slot, bpm);
    int fine[3];
    if (json_array_ints(s, "fine", fine, 3, end) == 3)
      for (int o = 0; o < kOscCount; o++)
        seq_pat_set_fine(slot, o, (int8_t)fine[o]);
    const int oct = json_scalar_int(s, "octaver", end, 0);
    const int bits = json_scalar_int(s, "crush_bits", end, 16);
    const int hold = json_scalar_int(s, "crush_hold", end, 1);
    seq_pat_set_fx(slot, oct, bits, hold);
    int osc[3];
    if (json_array_osc(s, "osc", osc, end) >= 0)
      for (int o = 0; o < kOscCount; o++)
        seq_pat_set_osc_type(slot, o, osc[o]);
    float glide = json_scalar_float(s, "glide_ms", end, 0.0f);
    if (glide < 0.0f)   glide = 0.0f;
    if (glide > 200.0f) glide = 200.0f;
    seq_pat_set_glide(slot, (uint8_t)(glide + 0.5f));
    const int gate = json_scalar_int(s, "gate", end, 100);   // percent
    seq_pat_set_gate(slot, gate == 50);   // anything else reads as 100%
    // v1.3 gate-LFO (absent in older files -> off); amount in % steps
    // of 25, rate recovered from the beats-per-cycle value
    const float glb = json_scalar_float(s, "gate_lfo_beats", end, 0.0f);
    const int   glw = json_scalar_int(s, "gate_lfo_wave", end, 0);
    const int   gla = json_scalar_int(s, "gate_lfo_amount", end, 0);
    seq_pat_set_gate_lfo(slot, seq_gate_lfo_rate_from_beats(glb), glw,
                         gla / 25);
  }
  return true;
}

// write one pattern's steps/rests/root + settings block
static void write_pattern_body(File &f, int slot) {
  f.printf("\"root\":%d,\n\"rests\":[",
           (int)seq_pat_root(slot));
  for (int st = 0; st < kStepCount; st++)
    f.printf("%s%d", st ? "," : "", seq_pat_step_muted(slot, st) ? 1 : 0);
  f.print("],\n\"steps\":[\n");
  for (int st = 0; st < kStepCount; st++) {
    f.print("[");
    for (int o = 0; o < kOscCount; o++)
      f.printf("%s%d", o ? "," : "", (int)seq_pat_step_offset(slot, st, o));
    f.printf("]%s\n", st < kStepCount - 1 ? "," : "");
  }
  f.printf("],\n\"settings\":{\"scale\":%d,\"bpm\":%.1f,\"fine\":[", (int)seq_pat_scale(slot), seq_pat_bpm(slot));
  f.printf("%d,%d,%d",
           (int)seq_pat_fine(slot, 0), (int)seq_pat_fine(slot, 1),
           (int)seq_pat_fine(slot, 2));
  f.printf("],\"octaver\":%d,\"crush_bits\":%d,\"crush_hold\":%d,\"osc\":[",
           seq_pat_octaver(slot), seq_pat_crush_bits(slot),
           seq_pat_crush_hold(slot));
  for (int o = 0; o < kOscCount; o++)
    f.printf("%s\"%s\"", o ? "," : "", kOscName[seq_pat_osc_type(slot, o)]);
  f.printf("],\"glide_ms\":%d,\"gate\":%d,\"gate_lfo_beats\":%.4g,"
           "\"gate_lfo_wave\":%d,\"gate_lfo_amount\":%d}\n",
           seq_pat_glide(slot), seq_pat_gate(slot) ? 50 : 100,
           (double)seq_gate_lfo_beats(seq_pat_gate_lfo_rate(slot)),
           seq_pat_gate_lfo_wave(slot),
           seq_pat_gate_lfo_amount(slot) * 25);
}

// ------------------------------------------------------------------
// named patterns
bool sdf_export_pattern_named(const char *name) {
  char fixed[56];
  if (!entry_path(kPatDir, name, ".json", fixed, sizeof(fixed)))
    guid_pattern_path(fixed, sizeof(fixed));
  if (!sd_mount()) return false;
  SD_MMC.mkdir(kDir);
  SD_MMC.mkdir(kPatDir);

  File f = SD_MMC.open(fixed, FILE_WRITE, true);
  if (!f) {
    Serial.printf("[sd] export: cannot write %s\n", fixed);
    return false;
  }
  f.print("{\n\"type\":\"cardsynth-pattern\",\n\"version\":2,\n");
  write_pattern_body(f, seq_pattern());
  f.print("}\n");
  f.close();
  Serial.printf("[sd] exported pattern -> %s\n", fixed);
  return true;
}

bool sdf_import_pattern_named(const char *name) {
  char fixed[64];
  if (!entry_path(kPatDir, name, ".json", fixed, sizeof(fixed))) return false;
  int size = 0;
  char *buf = read_file(fixed, &size);
  if (!buf) return false;
  // into the CURRENT pattern (settings included when present)
  const bool ok = parse_pattern_obj(buf, buf + size, seq_pattern());
  free(buf);
  return ok;
}

// ------------------------------------------------------------------
// song bundles
bool sdf_export_song_named(const char *name) {
  char fixed[56];
  if (!entry_path(kSongDir, name, ".json", fixed, sizeof(fixed)))
    guid_song_path(fixed, sizeof(fixed));
  if (!sd_mount()) return false;
  SD_MMC.mkdir(kDir);
  SD_MMC.mkdir(kSongDir);

  // the distinct referenced slots, in first-appearance order
  int order[kSongSlots];
  int n = 0;
  for (int i = 0; i < kSongSlots; i++) {
    const int v = seq_song_get_slot(i);
    if (!v) continue;
    const int idx = v - 1;
    if (idx < 0 || idx >= kPatternCount) continue;
    int dup = -1;
    for (int j = 0; j < n; j++) if (order[j] == idx) dup = j;
    if (dup < 0 && n < kSongSlots) order[n++] = idx;
  }

  File f = SD_MMC.open(fixed, FILE_WRITE, true);
  if (!f) {
    Serial.printf("[sd] export: cannot write %s\n", fixed);
    return false;
  }
  f.printf("{\n\"type\":\"cardsynth-songbook\",\n\"version\":1,\n\"loop\":%d,\n\"slots\":[",
           seq_song_loop() ? 1 : 0);
  for (int i = 0; i < kSongSlots; i++)
    f.printf("%s%d", i ? "," : "", seq_song_get_slot(i));
  f.print("],\n\"patterns\":[\n");
  for (int j = 0; j < n; j++) {
    f.printf("{\"index\":%d,\n", order[j] + 1);
    write_pattern_body(f, order[j]);
    f.printf("}%s\n", j < n - 1 ? "," : "");
  }
  f.print("]\n}\n");
  f.close();
  Serial.printf("[sd] exported bundle (%d pattern(s)) -> %s\n", n, fixed);
  return true;
}

bool sdf_import_song_named(const char *name) {
  char fixed[64];
  if (!entry_path(kSongDir, name, ".json", fixed, sizeof(fixed))) return false;
  int size = 0;
  char *buf = read_file(fixed, &size);
  if (!buf) return false;
  bool ok = false;

  int slots[kSongSlots];
  const int ns = json_array_ints(buf, "slots", slots, kSongSlots, buf + size);
  if (ns == kSongSlots) {
    for (int i = 0; i < kSongSlots; i++) {
      int v = slots[i];
      if (v < 0) v = 0;
      if (v > kPatternCount) v = kPatternCount;
      seq_song_set_slot(i, v);
    }
    seq_song_set_loop(json_scalar_int(buf, "loop", buf + size, 0) == 1);
    ok = true;
  } else {
    Serial.printf("[sd] import: bad slots in %s (%d)\n", fixed, ns);
  }

  // pattern objects, scanned one "index" key at a time (each object is
  // bounded by the next "index" or the file end)
  const char *cursor = buf;
  const char *end = buf + size;
  int restored = 0, failed = 0;
  for (;;) {
    const char *hit = strstr(cursor, "\"index\"");
    if (!hit) break;
    const char *nxt = strstr(hit + 1, "\"index\"");
    const char *obj_end = nxt ? nxt : end;
    const int idx = json_scalar_int(hit, "index", obj_end, -1);
    if (!parse_pattern_obj(hit, obj_end, idx - 1)) failed++;
    else restored++;
    cursor = obj_end;
    if (!nxt) break;
  }
  if (ok) {
    Serial.printf("[sd] bundle %s: chain ok, %d pattern(s) restored, %d bad\n",
                  fixed, restored, failed);
    // the current pattern may just have been restored: its settings are
    // already written to the slot — re-push them into the engine
    seq_apply_current_settings();
  }
  free(buf);
  return ok;
}

// ------------------------------------------------------------------
// directory listing (flat, one level; sorted by mkdir/name order of the
// FAT layer — good enough for a browser)
int sdf_scan_dir(const char *sub, SdFileEntry *out, int max) {
  if (!sd_mount()) return -1;
  File dir = SD_MMC.open(sub);
  if (!dir || !dir.isDirectory()) return -1;
  int n = 0;
  for (File f = dir.openNextFile(); f && n < max; f = dir.openNextFile()) {
    if (f.isDirectory()) continue;
    const char *fn = f.name();
    // only .json files (skip hidden/temp junk)
    const size_t len = strlen(fn);
    if (len < 6 || len >= sizeof(out[0].name)) continue;
    if (strcasecmp(fn + len - 5, ".json") != 0) continue;
    snprintf(out[n].name, sizeof(out[0].name), "%s", fn);
    out[n].size = (int)f.size();
    n++;
  }
  dir.close();
  return n;
}

} // namespace cardsynth