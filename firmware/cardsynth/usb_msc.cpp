#include "usb_msc.h"

#include "sd_card.h"
#include "SD_MMC.h"
#include "USB.h"
#include "USBMSC.h"

#include <Arduino.h>

namespace cardsynth {

static bool s_active = false;

// ------------------------------------------------------------------
// raw sector callbacks (SD2USBMSC recipe): the PC reads/writes whole
// sectors of the card through the SDMMC driver, bypassing our FATFS
static int32_t on_write(uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize) {
  const uint32_t sec = SD_MMC.sectorSize();
  if (!sec) return 0;                       // disk error
  for (uint32_t x = 0; x < bufsize / sec; x++) {
    uint8_t blk[512];                       // sector copy (esp_vfs limits)
    memcpy(blk, buffer + sec * x, sec);
    if (!SD_MMC.writeRAW(blk, lba + x)) return 0;
  }
  return bufsize;
}

static int32_t on_read(uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize) {
  const uint32_t sec = SD_MMC.sectorSize();
  if (!sec) return 0;
  for (uint32_t x = 0; x < bufsize / sec; x++) {
    if (!SD_MMC.readRAW((uint8_t *)buffer + (x * sec), lba + x)) return 0;
  }
  return bufsize;
}

static bool on_start_stop(uint8_t power_condition, bool start, bool load_eject) {
  (void)power_condition; (void)load_eject;
  return start;                             // accept the PC's start/stop
}

// ------------------------------------------------------------------
bool usb_msc_start() {
  if (s_active) return true;
  if (!sd_mount()) { Serial.println("[msc] no card"); return false; }
  const uint32_t sec = SD_MMC.sectorSize();
  if (!sec) { Serial.println("[msc] card not ready"); return false; }

  USBMSC &msc = *(new USBMSC());            // lives for the rest of the session
  msc.vendorID("M5STACK");
  msc.productID("CARDSYNTH");
  msc.productRevision("1.0");
  msc.onRead(on_read);
  msc.onWrite(on_write);
  msc.onStartStop(on_start_stop);
  msc.mediaPresent(true);
  msc.begin(SD_MMC.numSectors(), sec);

  // the port belongs to the OTG device stack from here on: the
  // USB-Serial-JTAG monitor goes offline (log BEFORE the switch)
  Serial.printf("[msc] serving card as USB drive: %u sectors x %u bytes\n",
                (unsigned)SD_MMC.numSectors(), (unsigned)sec);
  USB.begin();
  s_active = true;
  return true;
}

bool usb_msc_active() { return s_active; }

} // namespace cardsynth
