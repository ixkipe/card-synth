// CardSynth USB-MIDI device (gadget) — implementation. See midi_gadget.h.

#include "midi_gadget.h"

#include <atomic>

#include <Arduino.h>
#include <USB.h>
#include <USBMIDI.h>   // brings sdkconfig.h + the tud_midi_* device API

#include "usb_msc.h"

#if CONFIG_TINYUSB_MIDI_ENABLED

#include "esp_timer.h"

namespace cardsynth {

// Global on purpose: the constructor must run during C++ static init,
// before any USB.begin() starts the device stack (the library's own
// examples use exactly this pattern).
static USBMIDI s_gadget("CardSynth");

static std::atomic<bool> s_on{false};
static std::atomic<bool> s_mounted{false};
static std::atomic<uint32_t> s_bytes{0};

// OUT endpoint data arrived (runs in the TinyUSB device task). Drain the
// fifo fully — leaving bytes in it across callbacks can stall subsequent
// transfers from the host.
extern "C" void tud_midi_rx_cb(uint8_t itf) {
  uint8_t pkts[64];
  for (;;) {
    const uint32_t n = tud_midi_packet_read_n(pkts, 16);
    if (n == 0) break;
    uint8_t bytes[64];
    const int len = usbmidi_expand(pkts, (int)(n * 4), bytes,
                                   (int)sizeof(bytes));
    if (len > 0) {
      s_bytes.fetch_add((uint32_t)len, std::memory_order_relaxed);
      usb_midi_feed_bytes(bytes, len);
    }
  }
}

bool midi_gadget_ready() { return true; }

bool midi_gadget_start() {
  if (s_on.load(std::memory_order_relaxed)) return true;
  if (usb_midi_host_armed()) {
    Serial.println("[gadget] refuse: MIDI host armed (reset first)");
    return false;
  }
  if (usb_msc_active()) {
    Serial.println("[gadget] refuse: drive mode owns the port (reset first)");
    return false;
  }
  // the port belongs to the TinyUSB device stack from here on: the
  // USB-Serial-JTAG monitor goes offline (log BEFORE the switch)
  Serial.println("[gadget] arming USB-MIDI device (serial goes offline)");
  USB.begin();
  s_on.store(true, std::memory_order_relaxed);
  return true;
}

bool midi_gadget_active() { return s_on.load(std::memory_order_relaxed); }

void midi_gadget_poll() {
  if (!s_on.load(std::memory_order_relaxed)) return;
  const bool m = tud_midi_mounted();
  if (m != s_mounted.load(std::memory_order_relaxed)) {
    s_mounted.store(m, std::memory_order_relaxed);
    usb_midi_set_gadget_mounted(m);
    Serial.printf("[gadget] %s\n", m ? "host configured us" : "not configured");
  }
}

uint32_t midi_gadget_bytes() {
  return s_bytes.load(std::memory_order_relaxed);
}

} // namespace cardsynth

#else /* no TinyUSB MIDI device class in this build */

namespace cardsynth {
bool midi_gadget_ready() { return false; }
bool midi_gadget_start() { return false; }
bool midi_gadget_active() { return false; }
void midi_gadget_poll() {}
uint32_t midi_gadget_bytes() { return 0; }
} // namespace cardsynth

#endif
