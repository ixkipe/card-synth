#pragma once
// CardSynth SD card access (Cardputer ADV microSD slot).
//
// Hardware (from the M5GFX board_spec for m5cardputer_adv, generated from
// the official schematic): the slot is wired as a dedicated 1-bit SDMMC
// bus — CLK=GPIO40, CMD=GPIO14, D0=GPIO39, D3=GPIO12 — and does NOT share
// the display's SPI bus (SCLK=36, MOSI=35). So the driver is SD_MMC in
// 1-bit mode (SD_MMC.setPins + begin("/sdcard", true)), not SPI SD.h.
// Coexistence: the SDMMC host and the DWC2 USB-OTG host (usb_midi) and the
// SPI display are separate peripherals; only CPU cycles are shared.
//
// Mount strategy: lazy — sd_mount() on first access, safe to call again;
// sd_unmount() releases the slot (card hot-swap friendly).

#include <stdint.h>

namespace cardsynth {

// mount (idempotent). false = no card / slot busy; error details on Serial.
bool sd_mount();
bool sd_unmount();
bool sd_mounted();

// diagnostics for the UI / heartbeat
bool sd_present();          // card detectable (mounted or detectable pin)
uint64_t sd_size_mb();      // total card size in MB (0 = unknown)

// bring-up spike: full I/O test — card info, root listing, write/read/
// verify/erase a test file with timings (logged to Serial). Safe to run
// while the audio task renders; watch the heartbeat underrun counter.
bool sd_spi_test();

} // namespace cardsynth
