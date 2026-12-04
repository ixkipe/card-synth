#include "sd_files.h"

#include "sd_card.h"
#include "sequencer.h"
#include "synth_engine.h"
#include "SD_MMC.h"

#include <Arduino.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace cardsynth {

static constexpr int kSongSlotCount = 32;   // mirrors kSongSlots (sequencer.h)

static const char *kDir       = "/card-synth";
static const char *kPatDir    = "/card-synth/patterns";
static const char *kSongPath  = "/card-synth/song.json";
static const char *kFxPath    = "/card-synth/fx.json";

// ------------------------------------------------------------------
// minimal JSON helpers (tolerant of whitespace; numbers only)
static const char *json_value_after(const char *s, const char *key) {
  char pat[32];
  snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char *p = strstr(s, pat);
  if (!p) return nullptr;
  p += strlen(pat);
  p = strchr(p, ':');
  return p ? p + 1 : nullptr;
}

static int json_scalar_int(const char *s, const char *key) {
  const char *p = json_value_after(s, key);
  if (!p) return -1;
  return (int)strtol(p, nullptr, 10);
}

// collect up to max integers from the array after "key" (handles nested
// arrays; returns the count, or -1 if the key/array is missing)
static int json_array_ints(const char *s, const char *key, int *out, int max) {
  const char *p = json_value_after(s, key);
  if (!p) return -1;
  while (*p && *p != '[') {
    if (*p == '}') return -1;   // hit the end of an object: no array here
    p++;
  }
  if (*p != '[') return -1;
  p++;
  int n = 0, depth = 1;
  while (*p && depth > 0) {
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

static void pattern_path(int slot, char *out, size_t len) {
  snprintf(out, len, "%s/p%02d.json", kPatDir, slot + 1);
}

int sdf_file_size(const char *path) {
  if (!sd_mount()) return -1;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) return -1;
  const int n = (int)f.size();
  f.close();
  return n;
}

// ------------------------------------------------------------------
// patterns
bool sdf_export_pattern(int slot) {
  if (slot < 0 || slot >= kPatternCount) return false;
  if (!sd_mount()) return false;
  SD_MMC.mkdir(kDir);
  SD_MMC.mkdir(kPatDir);
  char path[48];
  pattern_path(slot, path, sizeof(path));

  File f = SD_MMC.open(path, FILE_WRITE, true);
  if (!f) {
    Serial.printf("[sd] export: cannot write %s\n", path);
    return false;
  }
  f.printf("{\n\"type\":\"cardsynth-pattern\",\n\"version\":1,\n\"index\":%d,\n\"root\":%d,\n",
           slot + 1, (int)seq_pat_root(slot));
  f.print("\"rests\":[");
  for (int s = 0; s < kStepCount; s++)
    f.printf("%s%d", s ? "," : "", seq_pat_step_muted(slot, s) ? 1 : 0);
  f.print("],\n\"steps\":[\n");
  for (int s = 0; s < kStepCount; s++) {
    f.print("[");
    for (int o = 0; o < kOscCount; o++)
      f.printf("%s%d", o ? "," : "", (int)seq_pat_step_offset(slot, s, o));
    f.printf("]%s\n", s < kStepCount - 1 ? "," : "");
  }
  // meta: written for reference on the PC, ignored on import
  static const char *kOscName[4] = { "square", "saw", "pulse", "sine" };
  f.print("],\n\"meta\":{\"osc\":[");
  for (int o = 0; o < kOscCount; o++)
    f.printf("%s\"%s\"", o ? "," : "", kOscName[(int)synth_osc_type(o)]);
  f.printf("],\"glide_ms\":%.0f}\n}\n", synth_glide_ms());
  f.close();
  return true;
}

bool sdf_import_pattern(int slot) {
  if (slot < 0 || slot >= kPatternCount) return false;
  if (!sd_mount()) return false;
  char path[48];
  pattern_path(slot, path, sizeof(path));

  File f = SD_MMC.open(path, FILE_READ);
  if (!f) {
    Serial.printf("[sd] import: %s missing\n", path);
    return false;
  }
  const int size = (int)f.size();
  bool ok = false;
  if (size > 0 && size < 4096) {
    char buf[4100];
    const int got = f.read((uint8_t *)buf, size);
    buf[got] = 0;
    f.close();

    int steps[48], rests[16];
    const int ns = json_array_ints(buf, "steps", steps, 48);
    const int nr = json_array_ints(buf, "rests", rests, 16);
    const int root = json_scalar_int(buf, "root");
    if (ns == 48 && nr == 16 && root >= 0 && root <= 127) {
      for (int s = 0; s < kStepCount; s++)
        seq_pat_set_step_mute(slot, s, rests[s] != 0);
      for (int s = 0; s < kStepCount; s++)
        for (int o = 0; o < kOscCount; o++)
          seq_pat_set_step_offset(slot, s, o, (int8_t)steps[s * kOscCount + o]);
      seq_pat_set_root(slot, (uint8_t)root);
      ok = true;
    } else {
      Serial.printf("[sd] import: bad content in %s (steps %d, rests %d, root %d)\n",
                    path, ns, nr, root);
    }
  } else {
    f.close();
    Serial.printf("[sd] import: %s bad size %d\n", path, size);
  }
  return ok;
}

// ------------------------------------------------------------------
// song
bool sdf_export_song() {
  if (!sd_mount()) return false;
  SD_MMC.mkdir(kDir);
  File f = SD_MMC.open(kSongPath, FILE_WRITE, true);
  if (!f) {
    Serial.printf("[sd] export: cannot write %s\n", kSongPath);
    return false;
  }
  f.printf("{\n\"type\":\"cardsynth-song\",\n\"version\":1,\n\"loop\":%d,\n\"slots\":[",
           seq_song_loop() ? 1 : 0);
  for (int i = 0; i < kSongSlotCount; i++)
    f.printf("%s%d", i ? "," : "", seq_song_get_slot(i));
  f.print("]\n}\n");
  f.close();
  return true;
}

bool sdf_import_song() {
  if (!sd_mount()) return false;
  File f = SD_MMC.open(kSongPath, FILE_READ);
  if (!f) {
    Serial.printf("[sd] import: %s missing\n", kSongPath);
    return false;
  }
  const int size = (int)f.size();
  bool ok = false;
  if (size > 0 && size < 1024) {
    char buf[1100];
    const int got = f.read((uint8_t *)buf, size);
    buf[got] = 0;
    f.close();

    int slots[kSongSlotCount];
    const int n = json_array_ints(buf, "slots", slots, kSongSlotCount);
    if (n == kSongSlotCount) {
      for (int i = 0; i < kSongSlotCount; i++) {
        int v = slots[i];
        if (v < 0) v = 0;
        if (v > kPatternCount) v = kPatternCount;
        seq_song_set_slot(i, v);
      }
      const int loop = json_scalar_int(buf, "loop");
      seq_song_set_loop(loop == 1);
      ok = true;
    } else {
      Serial.printf("[sd] import: bad slots in %s (%d)\n", kSongPath, n);
    }
  } else {
    f.close();
    Serial.printf("[sd] import: %s bad size %d\n", kSongPath, size);
  }
  return ok;
}

// ------------------------------------------------------------------
// fx
bool sdf_export_fx() {
  if (!sd_mount()) return false;
  SD_MMC.mkdir(kDir);
  File f = SD_MMC.open(kFxPath, FILE_WRITE, true);
  if (!f) {
    Serial.printf("[sd] export: cannot write %s\n", kFxPath);
    return false;
  }
  f.printf("{\n\"type\":\"cardsynth-fx\",\n\"version\":1,\n\"octaver\":%d,\n\"crush_bits\":%d,\n\"crush_hold\":%d\n}\n",
           synth_octaver(), synth_crush_bits(), synth_crush_hold());
  f.close();
  return true;
}

bool sdf_import_fx() {
  if (!sd_mount()) return false;
  File f = SD_MMC.open(kFxPath, FILE_READ);
  if (!f) {
    Serial.printf("[sd] import: %s missing\n", kFxPath);
    return false;
  }
  const int size = (int)f.size();
  bool ok = false;
  if (size > 0 && size < 512) {
    char buf[560];
    const int got = f.read((uint8_t *)buf, size);
    buf[got] = 0;
    f.close();

    const int oct = json_scalar_int(buf, "octaver");
    const int bits = json_scalar_int(buf, "crush_bits");
    const int hold = json_scalar_int(buf, "crush_hold");
    if (oct >= 0 && bits > 0 && hold > 0) {
      synth_set_octaver(oct ? 1 : 0);
      synth_set_crush_bits(bits);
      synth_set_crush_hold(hold);
      ok = true;
    } else {
      Serial.printf("[sd] import: bad content in %s\n", kFxPath);
    }
  } else {
    f.close();
    Serial.printf("[sd] import: %s bad size %d\n", kFxPath, size);
  }
  return ok;
}

} // namespace cardsynth
