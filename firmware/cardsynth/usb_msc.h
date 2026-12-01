#pragma once
// CardSynth USB drive mode: presents the SD card to the PC as a USB mass
// storage device over the existing USB-C cable (TinyUSB device stack).
//
// Armed from the SD page ('u'): the port switches from USB-Serial-JTAG to
// the OTG device stack (the runtime direction is one-way, same rule as the
// USB-MIDI host mode — a hardware reset returns to serial mode, and the
// serial monitor is offline while the drive is served).
//
// The card is served RAW (sector callbacks into SD_MMC.readRAW/writeRAW,
// the core's proven SD2USBMSC recipe) while our FATFS view stays mounted
// but untouched: the UI is locked to the drive screen in this mode, so
// the firmware performs no file I/O against the sectors the PC owns.

namespace cardsynth {

bool usb_msc_start();   // false = no card / MIDI host armed / already on
bool usb_msc_active();

} // namespace cardsynth
