#include "sd_card.h"

#include "SD_MMC.h"
#include "esp_timer.h"

#include <Arduino.h>
#include <stdio.h>

namespace cardsynth {

// Cardputer ADV microSD: dedicated 1-bit SDMMC bus (see sd_card.h)
static constexpr int kSdClk = 40;
static constexpr int kSdCmd = 14;
static constexpr int kSdD0  = 39;
// D3 (GPIO12) is left to the board's pull-up: in 1-bit mode the driver
// does not drive it, and the slot schematic pulls it high so the card
// powers up in SDMMC mode instead of SPI mode.

static bool s_mounted = false;

bool sd_mount() {
  if (s_mounted) return true;
  if (!SD_MMC.setPins(kSdClk, kSdCmd, kSdD0)) {   // 1-bit: clk, cmd, d0
    Serial.println("[sd] setPins failed (already mounted?)");
    return false;
  }
  // mode1bit = true; default 20 MHz. begin() fails fast (~100 ms) when
  // no card is inserted, so a lazy retry on the next access is cheap.
  if (!SD_MMC.begin("/sdcard", true)) {
    Serial.println("[sd] no card / mount failed");
    return false;
  }
  s_mounted = true;
  return true;
}

bool sd_unmount() {
  if (!s_mounted) return true;
  SD_MMC.end();
  s_mounted = false;
  return true;
}

bool sd_mounted() { return s_mounted; }

bool sd_present() {
  if (!s_mounted) return false;   // detection-by-mount for the spike
  return SD_MMC.cardType() != CARD_NONE;
}

uint64_t sd_size_mb() {
  if (!s_mounted) return 0;
  const uint64_t bytes = SD_MMC.cardSize();
  return bytes / (1024ULL * 1024ULL);
}

// ------------------------------------------------------------------
// bring-up spike: card info, root peek, write/read/verify/erase timing
bool sd_spi_test() {
  if (!sd_mount()) return false;

  const char *type_name = "unknown";
  switch (SD_MMC.cardType()) {
    case CARD_MMC:  type_name = "MMC";  break;
    case CARD_SD:   type_name = "SDSC"; break;
    case CARD_SDHC: type_name = "SDHC"; break;
    case CARD_NONE: type_name = "none"; break;
    default: break;
  }
  Serial.printf("[sd] mounted: %s, %llu MB (FAT total %llu MB, used %llu MB)\n",
                type_name, (unsigned long long)sd_size_mb(),
                (unsigned long long)(SD_MMC.totalBytes() / (1024ULL * 1024ULL)),
                (unsigned long long)(SD_MMC.usedBytes() / (1024ULL * 1024ULL)));

  // root peek (first entries)
  File root = SD_MMC.open("/");
  if (root) {
    int shown = 0;
    File f;
    while (shown < 8 && (f = root.openNextFile())) {
      if (!f.isDirectory())
        Serial.printf("[sd]   /%s (%u bytes)\n", f.name(), (unsigned)f.size());
      else
        Serial.printf("[sd]   /%s/\n", f.name());
      f.close();
      shown++;
    }
    root.close();
  }

  // write / read / verify / erase a 256 KB test file
  static constexpr size_t kChunk = 4096;
  static constexpr size_t kChunks = 64;          // 256 KB
  static uint8_t buf[kChunk];
  for (size_t i = 0; i < kChunk; i++) buf[i] = (uint8_t)(i * 7 + 0x5A);  // pattern

  const char *path = "/card-synth/spike.bin";
  SD_MMC.mkdir("/card-synth");

  uint64_t t0 = esp_timer_get_time();
  File w = SD_MMC.open(path, FILE_WRITE, true);
  if (!w) {
    Serial.println("[sd] TEST FAILED: cannot open for write");
    return false;
  }
  for (size_t c = 0; c < kChunks; c++) {
    buf[0] = (uint8_t)c;                          // chunk marker
    if (w.write(buf, kChunk) != kChunk) {
      Serial.printf("[sd] TEST FAILED: write chunk %u\n", (unsigned)c);
      w.close();
      return false;
    }
  }
  w.close();
  const uint64_t write_us = esp_timer_get_time() - t0;

  t0 = esp_timer_get_time();
  File r = SD_MMC.open(path, FILE_READ);
  if (!r) {
    Serial.println("[sd] TEST FAILED: cannot open for read");
    return false;
  }
  bool verify_ok = true;
  for (size_t c = 0; c < kChunks && verify_ok; c++) {
    if (r.read(buf, kChunk) != kChunk) { verify_ok = false; break; }
    if (buf[0] != (uint8_t)c) { verify_ok = false; break; }  // chunk marker
    for (size_t i = 1; i < kChunk; i++) {
      if (buf[i] != (uint8_t)(i * 7 + 0x5A)) { verify_ok = false; break; }
    }
  }
  r.close();
  const uint64_t read_us = esp_timer_get_time() - t0;

  const uint64_t bytes = (uint64_t)kChunk * kChunks;
  const uint32_t wr_kbps = (uint32_t)(bytes / (write_us / 1000.0));
  const uint32_t rd_kbps = (uint32_t)(bytes / (read_us / 1000.0));
  Serial.printf("[sd] write %llu KB in %llu ms (%u KB/s); read in %llu ms (%u KB/s); %s\n",
                (unsigned long long)(bytes / 1024),
                (unsigned long long)(write_us / 1000), wr_kbps,
                (unsigned long long)(read_us / 1000), rd_kbps,
                verify_ok ? "verify OK" : "VERIFY MISMATCH");

  SD_MMC.remove(path);
  Serial.println("[sd] spike test done, test file removed");
  return verify_ok;
}

} // namespace cardsynth
