// CardSynth USB-MIDI IN (host) — implementation. See usb_midi.h for the
// design notes and the hardware lessons this ports from RG-808.

#include "usb_midi.h"

#include <string.h>

#ifndef CARDSYNTH_HOSTTEST
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include "esp_intr_alloc.h"
#include "usb/usb_host.h"

#include <USBMIDI.h>   // tud_midi_* device API for the master (out) sink

#include <Preferences.h>
#endif

namespace cardsynth {

// ------------------------------------------------------------------
// Pure part 1: MIDI byte parser + clock -> BPM lock
// (semantics ported from RG-808 src/core/midi.c)
// ------------------------------------------------------------------

// Sanity bounds for the gap between two timing clocks: 20..400 BPM
// (microseconds). Outside the range the stream stalled or glitched, so the
// lock is re-seeded instead of trying to smooth across the jump.
static constexpr double kClockGapMinUs = 60000000.0 / (400.0 * 24.0);  // 6250
static constexpr double kClockGapMaxUs = 60000000.0 / (20.0 * 24.0) + 1.0;

static void mc_push(const MidiClock *mc, uint8_t type) {
  if (mc->ev_sink) mc->ev_sink(mc->ev_ctx, type);
}

// Clock -> BPM lock. The smoothing keeps the last tempo dominant while
// tracking the master within a couple of clocks (0.25 per new interval).
static void midi_clock_measure(MidiClock *mc, double now) {
  if (mc->last_valid) {
    const double dt = now - mc->last_at_us;
    if (dt <= 0.0) {
      // duplicate timestamp: ignore, keep the current interval
    } else if (dt < kClockGapMinUs) {
      // impossibly fast burst: ignore, keep the current interval
    } else if (dt > kClockGapMaxUs) {
      // stall or restart: re-seed on the next sane clock
      mc->interval_valid = false;
    } else if (!mc->interval_valid) {
      mc->interval_us = dt;
      mc->interval_valid = true;
    } else {
      mc->interval_us += (dt - mc->interval_us) * 0.25;
    }
  }
  mc->last_at_us = now;
  mc->last_valid = true;
  if (mc->interval_valid) {
    // 24 clocks per quarter; interval in us -> bpm x100
    mc->bpm_x100 = (int)(6000000000.0 / (mc->interval_us * 24.0) + 0.5);
    mc->locked = true;
  }
}

static void midi_byte(MidiClock *mc, uint8_t b, double now) {
  // System real-time bytes (0xF8..0xFF) are valid anywhere and never disturb
  // running status or a sysex dump.
  if (b >= 0xF8) {
    switch (b) {
      case 0xF8:  // timing clock
        mc->clocks++;
        midi_clock_measure(mc, now);
        mc_push(mc, MIDI_EV_CLOCK);
        break;
      case 0xFA:  // start
        mc->running = true;
        mc->starts++;
        mc_push(mc, MIDI_EV_START);
        break;
      case 0xFB:  // continue
        mc->running = true;
        mc->conts++;
        mc_push(mc, MIDI_EV_CONTINUE);
        break;
      case 0xFC:  // stop
        mc->running = false;
        mc->stops++;
        mc_push(mc, MIDI_EV_STOP);
        break;
      default:    // 0xFE sense, 0xFF reset: ignored
        break;
    }
    return;
  }

  if (mc->escape) {  // sysex payload
    if (b == 0xF7) mc->escape = false;
    return;
  }

  if (b & 0x80) {  // status byte
    mc->common_need = 0;
    mc->chan_need = 0;
    mc->d1 = 0;
    if (b == 0xF0) {  // sysex begin
      mc->escape = true;
      mc->status = 0;
      return;
    }
    if (b < 0xF0) {  // channel voice message
      mc->status = b;  // new running status
      mc->chan_need = (b == 0xC0 || b == 0xD0) ? 1 : 2;
    } else {  // system common
      mc->status = 0;  // clears running status
      if (b == 0xF2) mc->common_need = 2;       // song position
      else if (b == 0xF1 || b == 0xF3) mc->common_need = 1;
    }
    return;
  }

  // data byte
  if (mc->common_need > 0) {
    if (mc->common_need == 2) {
      mc->d1 = b;
      mc->common_need = 1;
      return;
    }
    mc->common_need = 0;
    int spp = mc->d1 | ((int)b << 7);  // MIDI beat = one 16th
    if (spp > 16383) spp = 16383;
    mc->spp_pending = spp;
    mc->spps++;
    return;
  }
  if (mc->status) {
    const uint8_t st = (uint8_t)(mc->status & 0xF0);
    const bool two = (st != 0xC0 && st != 0xD0);  // 1- vs 2-data-byte messages
    if (mc->chan_need == 0) {
      // running status: the message restarts with the same status
      mc->chan_need = two ? 2 : 1;
      mc->d1 = 0;
    }
    if (mc->chan_need == 2) {
      mc->d1 = b;
      mc->chan_need = 1;
      return;
    }
    mc->chan_need = 0;
    // channel voice messages are ignored: MIDI IN is clock/transport only
    // per spec (the parser survives them without losing sync)
    return;
  }
  // stray data byte: ignored
}

void MidiClock::init() {
  ev_sink = nullptr;
  ev_ctx = nullptr;
  status = 0;
  chan_need = 0;
  common_need = 0;
  d1 = 0;
  escape = false;
  running = false;
  locked = false;
  bpm_x100 = 0;
  spp_pending = -1;
  interval_us = 0.0;
  interval_valid = false;
  last_at_us = 0.0;
  last_valid = false;
  clocks = 0;
  starts = 0;
  stops = 0;
  conts = 0;
  spps = 0;
  bytes = 0;
}

void MidiClock::feed(const uint8_t *data, int len, double now_us) {
  if (!data) return;
  bytes += (uint32_t)len;
  for (int i = 0; i < len; i++) midi_byte(this, data[i], now_us);
}

// ------------------------------------------------------------------
// Pure part 2: USB-MIDI event packet expander (RG-808 usbmidi.c)
// ------------------------------------------------------------------

// Payload length by code index. Spec (and TinyUSB): CIN C (program change)
// and D (channel pressure) carry 2 MIDI bytes. (RG-808's table had 3 here —
// harmless for sync but wrong per spec; fixed in this port.)
static const uint8_t CIN_LEN[16] = {
  0, 0, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1
};

int usbmidi_expand(const uint8_t *pkt, int len, uint8_t *out, int cap) {
  int n = 0;
  for (int i = 0; i + 4 <= len; i += 4) {
    const int cin = pkt[i] & 0x0F;
    const int k = CIN_LEN[cin];
    if (!k) continue;
    for (int j = 0; j < k && n < cap; j++) out[n++] = pkt[i + 1 + j];
  }
  return n;
}

// ------------------------------------------------------------------
// Pure part 3: endpoint pick policy (RG-808 usbmidi_pick)
// ------------------------------------------------------------------

static bool ep_is_in(const UsbMidiEp *ep) {
  return (ep->addr & 0x80) && ((ep->attr & 3) == 2 || (ep->attr & 3) == 3);
}

int usbmidi_pick(const UsbMidiIface *ifs, int n, int *alt, int *ep, int *maxpkt) {
  int best = -1, best_alt = 0, best_ep = 0, best_mp = 0, best_bulk = 0;
  for (int i = 0; i < n; i++) {
    if (ifs[i].sub != 3) continue;
    for (int k = 0; k < ifs[i].nep && k < kUsbMidiMaxEp; k++) {
      const UsbMidiEp *e = &ifs[i].eps[k];
      if (!e->maxpkt || !ep_is_in(e)) continue;
      const int bulk = ((e->attr & 3) == 2);
      const int pref = (bulk ? 2 : 1) - (ifs[i].alt == 0 ? 0 : 1);
      const int cur = best < 0 ? -99
                               : (best_bulk ? 2 : 1) - (best_alt == 0 ? 0 : 1);
      if (best < 0 || pref > cur) {
        best = i;
        best_alt = ifs[i].alt;
        best_ep = e->addr;
        best_mp = e->maxpkt;
        best_bulk = bulk;
      }
    }
  }
  if (best < 0) return -1;
  *alt = best_alt;
  *ep = best_ep;
  *maxpkt = best_mp;
  return best;
}

// ------------------------------------------------------------------
// ESP32 host reader (skipped in host-test builds)
// ------------------------------------------------------------------
#ifndef CARDSYNTH_HOSTTEST

static MidiClock s_mc;
static QueueHandle_t s_evq = nullptr;
static usb_host_client_handle_t s_client = nullptr;
static usb_device_handle_t s_dev = nullptr;
static usb_transfer_t *s_xfer = nullptr;
static usb_transfer_t *s_out_xfer = nullptr;   // master-mode OUT writes
static uint8_t s_ep_out = 0;                   // slave's OUT endpoint

static volatile bool s_go = false;
static volatile uint8_t s_new_addr = 0;   // address waiting to be attached
static volatile bool s_dev_gone = false;
static std::atomic<bool> s_attached{false};
static std::atomic<bool> s_gadget_mounted{false};
static std::atomic<bool> s_master{false};   // MIDI master (out) mode
static std::atomic<uint16_t> s_vid{0}, s_pid{0};
static std::atomic<uint32_t> s_xfer_errors{0};
static std::atomic<int> s_install_err{0};   // esp_err_t, 0 = none
static std::atomic<uint32_t> s_new_dev{0};  // NEW_DEV events
static std::atomic<uint32_t> s_gone{0};     // DEV_GONE events
static std::atomic<uint32_t> s_claim_fail{0};
static std::atomic<uint8_t> s_scan{0};      // UsbScanStatus
static bool s_started = false;
static uint8_t s_ifnum = 0;
static uint8_t s_alt = 0;
static uint8_t s_ep = 0;
static int s_mp = 0;

static void diag_snapshot();   // defined below; push_ev persists on transport

// ------------------------------------------------------------------
// master (out) sink plumbing. The emitter task (sequencer side) pushes
// 4-byte packets; the host sink drains them in the reader task (the same
// task that owns the client) and submits bulk OUT transfers; the device
// sink writes straight into the gadget's IN endpoint fifo.
// ------------------------------------------------------------------
constexpr int kMasterRing = 16;              // power of two
static uint8_t s_ring[kMasterRing][4];
static std::atomic<uint32_t> s_ring_w{0};    // emitter task
static std::atomic<uint32_t> s_ring_r{0};    // reader task
static std::atomic<bool> s_out_busy{false};  // an OUT transfer is in flight

// packet builder: (cable 0 << 4) | CIN, payload, zero-fill
static void master_pkt(uint8_t cin, uint8_t b1, uint8_t b2, uint8_t b3,
                       uint8_t out[4]) {
  out[0] = (uint8_t)(0x00 << 4 | (cin & 0x0F));
  out[1] = b1;
  out[2] = b2;
  out[3] = b3;
}

void usb_midi_set_master(bool on) {
  s_master.store(on, std::memory_order_relaxed);
}

bool usb_midi_master_on() { return s_master.load(std::memory_order_relaxed); }

// route one packet to the current sink; drops when the sink is full
static void master_send(const uint8_t pkt[4]) {
  if (s_attached.load(std::memory_order_relaxed)) {
    // host sink (Roland-as-slave path): queue for the reader task
    const uint32_t w = s_ring_w.load(std::memory_order_relaxed);
    if (w - s_ring_r.load(std::memory_order_acquire) >= (uint32_t)kMasterRing)
      return;
    memcpy(s_ring[w & (kMasterRing - 1)], pkt, 4);
    s_ring_w.store(w + 1, std::memory_order_release);
    return;
  }
#if CONFIG_TINYUSB_MIDI_ENABLED
  if (s_gadget_mounted.load(std::memory_order_relaxed)) {
    // device sink: straight into the gadget's IN endpoint fifo
    tud_midi_packet_write(pkt);
  }
#endif
}

void usb_midi_master_transport_start() {
  uint8_t p[4];
  master_pkt(0x0F, 0xFA, 0, 0, p);
  master_send(p);
}

void usb_midi_master_transport_stop() {
  uint8_t p[4];
  master_pkt(0x0F, 0xFC, 0, 0, p);
  master_send(p);
}

void usb_midi_master_clock() {
  uint8_t p[4];
  master_pkt(0x0F, 0xF8, 0, 0, p);
  master_send(p);
}


static void push_ev(uint8_t type) {
  if (!s_evq) return;
  // Keep the tail slots free for transport events: a stalled consumer must
  // not bury a START under stale timing clocks.
  if (type == MIDI_EV_CLOCK && uxQueueSpacesAvailable(s_evq) <= 8) return;
  xQueueSend(s_evq, &type, 0);
  if (type != MIDI_EV_CLOCK) diag_snapshot();  // rare event: worth persisting
}

// ------------------------------------------------------------------
// post-mortem: snapshot the session state to NVS on rare events (attach,
// detach, transport) so the next serial-mode boot can report what happened
// ------------------------------------------------------------------
static constexpr uint32_t kSessMagic = 0x43534439;   // "CSD9"

static void diag_snapshot() {
  Preferences p;
  if (!p.begin("usbmidi", false)) return;
  UsbMidiSession s = {};
  s.magic = kSessMagic;
  s.vid = s_vid.load();
  s.pid = s_pid.load();
  s.attached = s_attached.load() ? 1 : 0;
  s.scan = s_scan.load();
  s.iface = s_ifnum;
  s.alt = s_alt;
  s.ep = s_ep;
  s.locked = s_mc.locked.load() ? 1 : 0;
  s.clocks = s_mc.clocks.load();
  s.starts = s_mc.starts.load();
  s.stops = s_mc.stops.load();
  s.conts = s_mc.conts.load();
  s.spps = s_mc.spps.load();
  s.xfer_err = s_xfer_errors.load();
  s.new_dev = s_new_dev.load();
  s.gone = s_gone.load();
  s.claim_fail = s_claim_fail.load();
  s.bpm_x100 = s_mc.bpm_x100.load();
  p.putBytes("diag", &s, sizeof(s));
  p.end();
}

bool usb_midi_last_session(UsbMidiSession *out) {
  if (!out) return false;
  Preferences p;
  if (!p.begin("usbmidi", true)) return false;
  UsbMidiSession s;
  const size_t n = p.getBytes("diag", &s, sizeof(s));
  p.end();
  if (n != sizeof(s) || s.magic != kSessMagic) return false;
  *out = s;
  return true;
}

static void client_event_cb(const usb_host_client_event_msg_t *msg, void *arg) {
  (void)arg;
  switch (msg->event) {
    case USB_HOST_CLIENT_EVENT_NEW_DEV:
      s_new_addr = msg->new_dev.address;
      s_new_dev++;
      break;
    case USB_HOST_CLIENT_EVENT_DEV_GONE:
      // only our device matters; other devices may come and go
      if (s_dev == nullptr || msg->dev_gone.dev_hdl == s_dev) {
        s_dev_gone = true;
        s_gone++;
      }
      break;
  }
}

// master-out transfer completion: nothing to re-arm (each batch is a
// one-shot write); count failures for the diagnostics
static void out_done(usb_transfer_t *xfer) {
  s_out_busy = false;
  if (xfer->status != USB_TRANSFER_STATUS_COMPLETED) s_xfer_errors++;
}

// transfer completion: runs in this task's usb_host_client_handle_events()
static void rx_done(usb_transfer_t *xfer) {
  if (xfer->status == USB_TRANSFER_STATUS_COMPLETED && xfer->actual_num_bytes > 0) {
    const double now = (double)esp_timer_get_time();
    uint8_t bytes[384];
    const int n = usbmidi_expand(xfer->data_buffer,
                                 (int)xfer->actual_num_bytes, bytes,
                                 (int)sizeof(bytes));
    if (n > 0) s_mc.feed(bytes, n, now);
  }
  // re-arm until the device is gone (error counter guards a stuck pipe)
  if (!s_dev_gone && s_attached.load(std::memory_order_relaxed)) {
    if (usb_host_transfer_submit(xfer) != ESP_OK) s_xfer_errors++;
  }
}

// Walk the cached config descriptor and fill portable iface records.
// Returns the picked interface index or -1; ifnum/alt/ep(IN)/maxpkt and
// the interface's OUT endpoint (0 = none) come back.
static int scan_midi_iface(const usb_config_desc_t *cfg, uint8_t *ifnum_out,
                           int *alt, int *ep, int *maxpkt, int *ep_out) {
  UsbMidiIface ifs[16];
  int n = 0;
  UsbMidiIface *cur = nullptr;
  const uint8_t *p = (const uint8_t *)cfg;
  const uint8_t *end = p + cfg->wTotalLength;

  while (p + 2 <= end && n < 16) {
    const int blen = p[0];
    const int btype = p[1];
    if (blen < 2 || p + blen > end) break;
    if (btype == 0x04 && blen >= 9) {          // INTERFACE descriptor
      UsbMidiIface *f = &ifs[n++];
      memset(f, 0, sizeof *f);
      f->num = p[2];
      f->alt = p[3];
      f->nep = p[4] > kUsbMidiMaxEp ? kUsbMidiMaxEp : p[4];
      f->cls = p[5];
      f->sub = p[6];
      cur = f;
    } else if (btype == 0x05 && blen >= 7 && cur) {  // ENDPOINT descriptor
      for (int k = 0; k < cur->nep; k++) {
        if (cur->eps[k].addr == 0) {
          cur->eps[k].addr = p[2];
          cur->eps[k].attr = p[3];
          cur->eps[k].maxpkt = p[4] | (p[5] << 8);
          break;
        }
      }
    }
    p += blen;
  }

  const int pick = usbmidi_pick(ifs, n, alt, ep, maxpkt);
  if (pick >= 0) {
    *ifnum_out = ifs[pick].num;
    *ep_out = 0;
    for (int k = 0; k < ifs[pick].nep && k < kUsbMidiMaxEp; k++) {
      // the same interface's OUT endpoint (host->device writes)
      if (!(ifs[pick].eps[k].addr & 0x80) && ifs[pick].eps[k].maxpkt) {
        *ep_out = ifs[pick].eps[k].addr;
        break;
      }
    }
  }
  return pick;
}

static void detach_cleanup() {
  s_attached = false;
  s_ring_w.store(s_ring_r.load(std::memory_order_relaxed),
                 std::memory_order_relaxed);   // drop stale master packets
  if (s_dev) {
    usb_host_interface_release(s_client, s_dev, s_ifnum);  // best effort
    usb_host_device_close(s_client, s_dev);
    s_dev = nullptr;
    diag_snapshot();
  }
  s_vid = 0;
  s_pid = 0;
}

static void try_attach(uint8_t addr) {
  usb_device_handle_t dev = nullptr;
  if (usb_host_device_open(s_client, addr, &dev) != ESP_OK) return;

  const usb_device_desc_t *dd = nullptr;
  if (usb_host_get_device_descriptor(dev, &dd) == ESP_OK && dd) {
    s_vid = dd->idVendor;
    s_pid = dd->idProduct;
  }

  const usb_config_desc_t *cfg = nullptr;
  if (usb_host_get_active_config_descriptor(dev, &cfg) != ESP_OK || !cfg) {
    usb_host_device_close(s_client, dev);
    return;
  }

  uint8_t ifnum = 0;
  int alt = 0, ep = 0, mp = 0, ep_out = 0;
  if (scan_midi_iface(cfg, &ifnum, &alt, &ep, &mp, &ep_out) < 0) {
    s_scan = 1;   // enumerated, but no MIDI streaming interface
    usb_host_device_close(s_client, dev);
    return;
  }
  s_scan = 2;

  if (usb_host_interface_claim(s_client, dev, ifnum, alt) != ESP_OK) {
    s_claim_fail++;
    usb_host_device_close(s_client, dev);  // someone else owns it: try later
    return;
  }

  if (!s_xfer) {
    if (usb_host_transfer_alloc(512, 0, &s_xfer) != ESP_OK) {
      s_claim_fail++;
      usb_host_interface_release(s_client, dev, ifnum);
      usb_host_device_close(s_client, dev);
      return;
    }
    s_xfer->callback = rx_done;
  }
  if (!s_out_xfer) {
    if (usb_host_transfer_alloc(512, 0, &s_out_xfer) != ESP_OK) {
      s_claim_fail++;
      usb_host_interface_release(s_client, dev, ifnum);
      usb_host_device_close(s_client, dev);
      return;
    }
    s_out_xfer->callback = out_done;
  }
  // receive buffer: multiple of the endpoint's packet size, >= maxpacket
  const int rmax = (mp < 512) ? 512 : mp;
  s_xfer->device_handle = dev;
  s_xfer->bEndpointAddress = ep;
  s_xfer->num_bytes = (rmax / mp) * mp;

  if (usb_host_transfer_submit(s_xfer) != ESP_OK) {
    s_claim_fail++;
    usb_host_interface_release(s_client, dev, ifnum);
    usb_host_device_close(s_client, dev);
    return;
  }

  s_ifnum = ifnum;
  s_alt = (uint8_t)alt;
  s_ep = (uint8_t)ep;
  s_mp = mp;
  s_ep_out = (uint8_t)ep_out;
  s_dev = dev;
  s_dev_gone = false;
  s_attached = true;
  diag_snapshot();
}

static void reader_task(void *) {
  // wait for usb_midi_go() ('q'); until then the port stays in USB-serial
  // mode (boot default) and the USB peripheral is untouched
  while (!s_go) vTaskDelay(pdMS_TO_TICKS(50));

  usb_host_config_t hc = {};
  hc.skip_phy_setup = false;    // IDF configures the internal PHY (host role)
  hc.intr_flags = ESP_INTR_FLAG_LEVEL1;
  const esp_err_t ierr = usb_host_install(&hc);
  if (ierr != ESP_OK) {
    s_install_err = (int)ierr;
    vTaskDelete(nullptr);
    return;
  }

  usb_host_client_config_t cc = {};
  cc.is_synchronous = false;
  cc.max_num_event_msg = 4;
  cc.async.client_event_callback = client_event_cb;
  cc.async.callback_arg = nullptr;
  if (usb_host_client_register(&cc, &s_client) != ESP_OK) {
    s_install_err = -1;
    vTaskDelete(nullptr);
    return;
  }

  for (;;) {
    uint32_t lib_flags = 0;
    usb_host_lib_handle_events(pdMS_TO_TICKS(20), &lib_flags);
    usb_host_client_handle_events(s_client, pdMS_TO_TICKS(20));

    if (s_attached.load(std::memory_order_relaxed)) {
      if (s_dev_gone) {
        detach_cleanup();  // unplug: rescan
      } else if (s_out_xfer && s_ep_out &&
                 !s_out_busy.load(std::memory_order_relaxed)) {
        // master-out: drain the packet ring into one bulk OUT transfer
        uint32_t r = s_ring_r.load(std::memory_order_relaxed);
        const uint32_t w = s_ring_w.load(std::memory_order_acquire);
        if (r != w) {
          int n = 0;
          while (r != w && n < 8) {
            memcpy(s_out_xfer->data_buffer + n * 4,
                   s_ring[r & (kMasterRing - 1)], 4);
            r++;
            n++;
          }
          s_ring_r.store(r, std::memory_order_release);
          s_out_xfer->device_handle = s_dev;
          s_out_xfer->bEndpointAddress = s_ep_out;
          s_out_xfer->num_bytes = n * 4;
          s_out_busy = true;
          if (usb_host_transfer_submit(s_out_xfer) != ESP_OK) s_out_busy = false;
        }
      }
    } else if (s_new_addr) {
      const uint8_t a = s_new_addr;
      s_new_addr = 0;
      try_attach(a);
    } else {
      // fallback probe: also catches devices that were present before boot
      static uint32_t last_probe = 0;
      const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000ULL);
      if (now_ms - last_probe >= 250) {
        last_probe = now_ms;
        uint8_t list[8];
        int n = 0;
        if (usb_host_device_addr_list_fill(8, list, &n) == ESP_OK) {
          for (int i = 0; i < n; i++) {
            if (s_attached.load(std::memory_order_relaxed)) break;
            try_attach(list[i]);
          }
        }
      }
    }
  }
}

// ------------------------------------------------------------------
// public API
// ------------------------------------------------------------------

bool usb_midi_start() {
  if (s_started) return true;
  s_evq = xQueueCreate(64, sizeof(uint8_t));
  if (!s_evq) return false;
  s_mc.init();
  s_mc.ev_sink = [](void *, uint8_t type) { push_ev(type); };
  TaskHandle_t task = nullptr;
  if (xTaskCreatePinnedToCore(reader_task, "usb-midi", 6144, nullptr,
                              /*prio*/ 3, &task, /*core*/ 0) != pdPASS) {
    vQueueDelete(s_evq);
    s_evq = nullptr;
    return false;
  }
  s_started = true;
  return true;
}

void usb_midi_go() { s_go = true; }

bool usb_midi_host_armed() { return s_go; }

void usb_midi_feed_bytes(const uint8_t *data, int len) {
  if (!data || len <= 0) return;
  s_mc.feed(data, len, (double)esp_timer_get_time());
}

void usb_midi_set_gadget_mounted(bool mounted) {
  if (s_gadget_mounted.exchange(mounted, std::memory_order_relaxed) != mounted)
    diag_snapshot();
}

bool usb_midi_gadget_mounted() {
  return s_gadget_mounted.load(std::memory_order_relaxed);
}

bool usb_midi_attached() {
  return s_attached.load(std::memory_order_relaxed) ||
         s_gadget_mounted.load(std::memory_order_relaxed);
}
bool usb_midi_master_running() { return s_mc.running.load(std::memory_order_relaxed); }
bool usb_midi_locked() { return s_mc.locked.load(std::memory_order_relaxed); }
int usb_midi_bpm_x100() { return s_mc.bpm_x100.load(std::memory_order_relaxed); }
uint16_t usb_midi_vid() { return s_vid.load(std::memory_order_relaxed); }
uint16_t usb_midi_pid() { return s_pid.load(std::memory_order_relaxed); }

bool usb_midi_next_event(MidiEvType *type) {
  if (!s_evq) return false;
  uint8_t t = 0;
  if (xQueueReceive(s_evq, &t, 0) != pdTRUE) return false;
  *type = (MidiEvType)t;
  return true;
}

int usb_midi_take_spp() {
  return s_mc.spp_pending.exchange(-1, std::memory_order_relaxed);
}

// extra diagnostics for the serial heartbeat (renderer task + UI read only)
namespace usb_midi_diag {
uint32_t clocks() { return s_mc.clocks.load(std::memory_order_relaxed); }
uint32_t starts() { return s_mc.starts.load(std::memory_order_relaxed); }
uint32_t stops()  { return s_mc.stops.load(std::memory_order_relaxed); }
uint32_t conts()  { return s_mc.conts.load(std::memory_order_relaxed); }
uint32_t spps()   { return s_mc.spps.load(std::memory_order_relaxed); }
uint32_t xfer_errors() { return s_xfer_errors.load(std::memory_order_relaxed); }
int install_err() { return s_install_err.load(std::memory_order_relaxed); }
uint8_t ep_addr() { return s_ep; }
uint8_t iface()   { return s_ifnum; }
uint8_t alt()     { return s_alt; }
uint32_t new_dev() { return s_new_dev.load(std::memory_order_relaxed); }
uint32_t gone()    { return s_gone.load(std::memory_order_relaxed); }
uint32_t attach_fail() { return s_claim_fail.load(std::memory_order_relaxed); }
uint8_t scan_status()  { return s_scan.load(std::memory_order_relaxed); }
int maxpkt()       { return s_mp; }
} // namespace usb_midi_diag

#endif /* !CARDSYNTH_HOSTTEST */

} // namespace cardsynth
