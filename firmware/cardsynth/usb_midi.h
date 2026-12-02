#pragma once
// CardSynth USB-MIDI IN (host): ported from the proven RG-808 reader.
// The Cardputer acts as USB host on its Type-C port; a USB-MIDI master
// (Roland T-8/S-1) supplies tempo and transport, we slave to it.
//
// Why a raw IDF usb_host client and not TinyUSB's tuh_midi: that driver's
// midih_open() only claims class 0x01 interfaces, while the Roland T-8/S-1
// present their MIDI streaming interface as vendor class 0xFF/subclass 0x03
// (confirmed by RG-808 device probes). We parse the config descriptor
// ourselves, so both personalities work.
//
// The critical hardware lesson from RG-808: a master whose IN pipe nobody
// drains fills its buffer and gives up (confirmed on the T-8), so the reader
// claims the interface and submits the first IN transfer within moments of
// enumeration, and re-submits on every completion. MIDI IN only per spec —
// no OUT, no THRU.
//
// Layering (like RG-808):
//   - pure parts (host-testable, no ESP32 includes): the MIDI byte parser
//     + clock->BPM lock, the 4-byte USB-MIDI event packet expander and the
//     endpoint pick policy.
//   - the ESP32 host reader task: usb_host install/client/claim/transfer,
//     feeding the parser, queueing transport events for the render task.

#include <stdint.h>
#include <stddef.h>
#include <atomic>

namespace cardsynth {

// transport event types (queued usb-midi task -> render task)
enum MidiEvType : uint8_t {
  MIDI_EV_CLOCK = 0,      // 0xF8: one of 24 per quarter note
  MIDI_EV_START,          // 0xFA: play from the top
  MIDI_EV_STOP,           // 0xFC: stop, keep quiet
  MIDI_EV_CONTINUE,       // 0xFB: play from the song position
};

// ------------------------------------------------------------------
// Pure part 1: MIDI byte-stream parser + clock -> BPM lock.
// Single-writer (the reader task's transfer callback); the render task
// and UI read the atomic fields. Transport events go out through ev_sink.
// ------------------------------------------------------------------
struct MidiClock {
  // event sink (set at init; called from the writer context)
  void (*ev_sink)(void *ctx, uint8_t type);
  void *ev_ctx;

  // parser state (writer only)
  uint8_t status;             // running status for channel messages, 0 = none
  uint8_t chan_need;          // data bytes still expected by `status`
  uint8_t common_need;        // data bytes still expected by a system common
  uint8_t d1;                 // first data byte seen so far
  bool escape;                // inside a sysex dump (until 0xF7)

  // transport + tempo (writer writes, render task / UI read)
  std::atomic<bool> running;      // master transport is running
  std::atomic<bool> locked;       // a sane clock interval has been measured
  std::atomic<int>  bpm_x100;     // measured tempo x100
  std::atomic<int>  spp_pending;  // -1 = none, else song position in 16ths

  // clock-interval measurement (writer only), microseconds
  double interval_us;             // smoothed frames between clocks
  bool interval_valid;
  double last_at_us;
  bool last_valid;

  // counters for diagnostics
  std::atomic<uint32_t> clocks, starts, stops, conts, spps, bytes;

  void init();
  // Feed raw MIDI bytes; `now_us` is the arrival time (esp_timer us on the
  // ESP32, any monotonic µs clock in tests).
  void feed(const uint8_t *data, int len, double now_us);
};

// ------------------------------------------------------------------
// Pure part 2: USB-MIDI event packet expander.
// A packet is 4 bytes: byte 0 = (cable << 4) | code index, then up to three
// MIDI bytes. The payload length follows from the code index.
// ------------------------------------------------------------------
int usbmidi_expand(const uint8_t *pkt, int len, uint8_t *out, int cap);

// ------------------------------------------------------------------
// Pure part 3: endpoint pick policy (over a small portable struct the
// ESP32 side fills from the cached config descriptor via IDF helpers).
// Roland T-8 shape: MIDI streaming interface (subclass 0x03), alt 0 =
// bulk IN, alt 1 = interrupt IN. Prefer bulk, then alt 0.
// ------------------------------------------------------------------
constexpr int kUsbMidiMaxEp = 6;

struct UsbMidiEp {
  uint8_t addr;               // endpoint address, direction in bit 7
  uint8_t attr;               // transfer type: 1 iso, 2 bulk, 3 interrupt
  int maxpkt;
};

struct UsbMidiIface {
  uint8_t num, alt;
  uint8_t cls, sub;           // MIDI streaming shows up as sub 0x03
  uint8_t nep;
  UsbMidiEp eps[kUsbMidiMaxEp];
};

// Pick the best MIDI streaming interface: sub 0x03 with an IN endpoint,
// bulk preferred over interrupt, alt 0 preferred over others. Returns the
// interface index into `ifs` (or -1); details come back via out params.
int usbmidi_pick(const UsbMidiIface *ifs, int n, int *alt, int *ep, int *maxpkt);

// ------------------------------------------------------------------
// Host reader (ESP32 side)
// ------------------------------------------------------------------

// Install the host stack and spawn the reader task. The stack stays idle
// until usb_midi_go() is called ('q'), keeping the boot default in USB
// serial mode (USB-Serial-JTAG monitor + reflash available any time).
bool usb_midi_start();

// Arm the host stack now (idempotent). Serial mode is the boot default;
// 'q' enters MIDI host, a hardware reset returns to serial.
void usb_midi_go();

// true once usb_midi_go() was called (the reader task then owns the PHY
// as soon as it installs; the device-side gadget must refuse to start)
bool usb_midi_host_armed();

bool usb_midi_attached();       // MIDI device claimed and being drained
bool usb_midi_master_running(); // master transport running
bool usb_midi_locked();         // tempo measured from the clock stream
int  usb_midi_bpm_x100();       // measured tempo x100, 0 = not locked
uint16_t usb_midi_vid();        // attached device identity (diagnostics)
uint16_t usb_midi_pid();

// Event queue (reader task -> render task). Drops timing clocks when the
// queue nears full, never transport events.
bool usb_midi_next_event(MidiEvType *type);

// Feed raw MIDI bytes from an alternate source (the USB-MIDI device
// gadget's OUT endpoint); timestamps on the esp_timer clock and routes
// into the same parser + event queue as the host reader.
void usb_midi_feed_bytes(const uint8_t *data, int len);

// Device-role (gadget) state: a host has configured our MIDI interface.
// usb_midi_attached() is the OR of host-attached and gadget-mounted, so
// the sequencer's detach fallback works for both roles.
void usb_midi_set_gadget_mounted(bool mounted);
bool usb_midi_gadget_mounted();

// ------------------------------------------------------------------
// MIDI master (out) mode: while on, the sequencer is the tempo/transport
// source and packets go OUT over the armed USB role (host: bulk writes to
// the slave device's OUT endpoint; device: the gadget's IN endpoint).
// Incoming transport is ignored by the sequencer while master mode is on.
// ------------------------------------------------------------------
void usb_midi_set_master(bool on);
bool usb_midi_master_on();

// Transport event senders (master mode). Each builds the 4-byte USB-MIDI
// event packet (cable 0) and routes it to the armed sink: host role ->
// bulk writes to the slave device's OUT endpoint (queued for the reader
// task), device role -> the gadget's IN endpoint. Non-blocking; clocks
// are dropped when the sink is full or absent.
void usb_midi_master_transport_start();   // 0xFA
void usb_midi_master_transport_stop();    // 0xFC
void usb_midi_master_clock();             // 0xF8

// Take the pending song position (MIDI 16ths) and clear it. -1 = none.
int usb_midi_take_spp();

// diagnostics for the serial heartbeat / on-device status line
namespace usb_midi_diag {
uint32_t clocks();       // total 0xF8 seen
uint32_t starts();       // total 0xFA seen
uint32_t stops();        // total 0xFC seen
uint32_t conts();        // total 0xFB seen
uint32_t spps();         // total song-position packets seen
uint32_t xfer_errors();  // transfer submit failures on the live pipe
int install_err();       // esp_err_t from usb_host_install, 0 = none
uint8_t iface();         // claimed interface number
uint8_t alt();           // claimed alternate setting
uint8_t ep_addr();       // drained IN endpoint

// enumeration / attach diagnosis (USB page)
uint32_t new_dev();      // NEW_DEV client events seen
uint32_t gone();         // DEV_GONE client events seen
uint32_t attach_fail();  // open/claim/submit failures
uint8_t scan_status();   // 0 nothing enumerated, 1 no MIDI iface, 2 MIDI found
int maxpkt();            // claimed endpoint's max packet size
} // namespace usb_midi_diag

// Post-mortem of the last armed session (snapshotted to NVS on attach,
// detach and transport events; survives a reset so a serial-mode boot can
// print it). scan_status: 0 nothing enumerated, 1 no MIDI iface, 2 found.
struct UsbMidiSession {
  uint32_t magic;
  uint16_t vid, pid;
  uint8_t attached, scan, iface, alt, ep, locked;
  uint32_t clocks, starts, stops, conts, spps;
  uint32_t xfer_err, new_dev, gone, claim_fail;
  int32_t bpm_x100;
};
bool usb_midi_last_session(UsbMidiSession *out);   // false = none saved

} // namespace cardsynth
