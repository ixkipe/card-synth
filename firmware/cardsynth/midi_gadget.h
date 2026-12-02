#pragma once
// CardSynth USB-MIDI device (gadget) role — the Cardputer presents itself
// as a class-compliant USB-MIDI device so a USB-MIDI *master* — the
// RG-808 on the Anbernic, or any DAW — can drive the sequencer over a
// straight USB-C cable. The Anbernic supplies VBUS, so no power
// workaround is needed on this path.
//
// Model matches the other OTG arms (MSC drive mode, MIDI host): the boot
// default is the USB-Serial-JTAG serial port; arming is one-way —
// `midi_gadget_start()` calls USB.begin(), which starts the TinyUSB
// device stack with whatever interfaces were registered by then. The MIDI
// interface is registered by a global USBMIDI instance (the core's own
// pattern): its constructor runs during C++ static init, long before any
// USB.begin(), so the gadget's descriptor is ready whenever the stack
// starts. A hardware reset returns to serial.
//
// Bytes arriving on the OUT endpoint are expanded (4-byte USB-MIDI event
// packets) and fed into the shared MidiClock parser via
// usb_midi_feed_bytes() — the same parser, event queue and sequencer
// slave the USB host (Roland) role uses.
//
// The interface only exists when the core's TinyUSB MIDI device class is
// compiled in (CONFIG_TINYUSB_MIDI_ENABLED — always true for the
// prebuilt esp32s3 libs); otherwise the module is a clean no-op.

#include "usb_midi.h"

namespace cardsynth {

// false when the build cannot host the gadget (no TinyUSB MIDI class)
bool midi_gadget_ready();

// Arm the device stack (MIDI-only gadget). Refuses when the USB-MIDI host
// role or the MSC drive mode already owns the port. One-way: a hardware
// reset returns to serial. true = armed.
bool midi_gadget_start();

// true while the device stack is armed
bool midi_gadget_active();

// Call from the UI loop: tracks whether a host has configured the device.
void midi_gadget_poll();

// diagnostics: MIDI bytes received from the host (post-expansion)
uint32_t midi_gadget_bytes();

} // namespace cardsynth
