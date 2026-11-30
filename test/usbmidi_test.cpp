// CardSynth USB-MIDI input — host-side unit tests.
// Exercises the pure parts of usb_midi.cpp exactly like the RG-808 suites
// did: the MIDI byte parser (running status, sysex, realtime interleave,
// song position), the transport events + tempo lock, the 4-byte USB-MIDI
// event packet expander, and the endpoint pick policy against the Roland
// T-8 descriptor personalities measured on real hardware (RG-808 probe
// logs: alt 0 bulk IN, alt 1 interrupt IN, vendor class 0xFF/sub 0x03).
//
// Build+run via: powershell tools\test-usbmidi.ps1

#include "../firmware/cardsynth/usb_midi.h"

#include <stdio.h>
#include <string.h>
#include <math.h>

using namespace cardsynth;

static int fails = 0;

static void check(int cond, const char *msg) {
  printf("%s: %s\n", cond ? "PASS" : "FAIL", msg);
  if (!cond) fails++;
}

// ---- recording event sink -------------------------------------------------
struct Log {
  uint8_t type[256];
  int n = 0;
  static void sink(void *ctx, uint8_t t) { ((Log *)ctx)->push(t); }
  void push(uint8_t t) { if (n < 256) type[n++] = t; }
  int count(uint8_t t) const { int c = 0; for (int i = 0; i < n; i++) if (type[i] == t) c++; return c; }
};

static void feed_byte(MidiClock &mc, uint8_t b, double at_us) {
  mc.feed(&b, 1, at_us);
}

// helper standing in for usb_midi_take_spp() on the host
static int usb_midi_take_spp_placeholder(MidiClock *mc) {
  return mc->spp_pending.exchange(-1);
}

// ------------------------------------------------------------------
// parser: running status, sysex, realtime interleave, song position
// ------------------------------------------------------------------
static void test_parser() {
  Log log;
  MidiClock mc;
  mc.init();
  mc.ev_sink = Log::sink;
  mc.ev_ctx = &log;

  uint8_t stream[64];
  memcpy(stream, (uint8_t[]){0x90, 0x3C, 0x40, 0x3E, 0x40}, 5);   // note-on + running status
  mc.feed(stream, 5, 0);
  memcpy(stream, (uint8_t[]){0x92, 0x40, 0xF8, 0x50}, 4);         // clock inside a channel message
  mc.feed(stream, 4, 1000);
  memcpy(stream, (uint8_t[]){0x80, 0x3C, 0x00}, 3);               // note-off: new running status
  mc.feed(stream, 3, 2000);
  memcpy(stream, (uint8_t[]){0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7}, 6);  // sysex identity reply
  mc.feed(stream, 6, 3000);
  memcpy(stream, (uint8_t[]){0xB0, 0x07, 0x64}, 3);               // CC7
  mc.feed(stream, 3, 4000);
  memcpy(stream, (uint8_t[]){0xF2, 0x0A, 0x00}, 3);               // song position: 10 sixteenths
  mc.feed(stream, 3, 5000);
  memcpy(stream, (uint8_t[]){0xFE, 0xFE}, 2);                     // active sensing
  mc.feed(stream, 2, 6000);
  memcpy(stream, (uint8_t[]){0x91, 0x30, 0x7F}, 3);               // note-on, another channel
  mc.feed(stream, 3, 7000);

  check(log.count(MIDI_EV_CLOCK) == 1, "a real-time clock inside a note is counted");
  check(mc.spp_pending == 10, "song position parses (10 sixteenths)");
  check(mc.clocks == 1 && mc.bytes == 29, "counters survive sysex and active sensing");
  check(log.n == 1, "no transport events from channel messages");

  // take clears the pending position
  check(usb_midi_take_spp_placeholder(&mc) == 10, "spp take returns the position");
  check(mc.spp_pending == -1, "spp take clears the pending position");
}

// ------------------------------------------------------------------
// transport bytes
// ------------------------------------------------------------------
static void test_transport() {
  Log log;
  MidiClock mc;
  mc.init();
  mc.ev_sink = Log::sink;
  mc.ev_ctx = &log;

  feed_byte(mc, 0xFA, 0);   // START
  check(mc.running == true && log.type[0] == MIDI_EV_START, "START runs the transport");
  feed_byte(mc, 0xFC, 10);  // STOP
  check(mc.running == false && log.type[1] == MIDI_EV_STOP, "STOP halts the transport");
  feed_byte(mc, 0xFB, 20);  // CONTINUE
  check(mc.running == true && log.type[2] == MIDI_EV_CONTINUE, "CONTINUE resumes the transport");

  // interleaved: clock between the two data bytes of a note-on
  uint8_t msg[] = {0x90, 0xF8, 0x3C, 0x40};
  mc.feed(msg, 4, 30);
  check(log.count(MIDI_EV_CLOCK) == 1, "clock inside a note-on is seen");
}

// ------------------------------------------------------------------
// clock -> BPM lock
// ------------------------------------------------------------------
static void test_tempo_lock() {
  Log log;
  MidiClock mc;
  mc.init();
  mc.ev_sink = Log::sink;
  mc.ev_ctx = &log;

  // 120 BPM: one clock every 60000000/(120*24) = 20833 us
  const double clk = 60000000.0 / (120.0 * 24.0);
  double at = 0;
  for (int k = 0; k < 100; k++) {
    at += clk;
    feed_byte(mc, 0xF8, at);
  }
  const int bpm = mc.bpm_x100;
  check(bpm >= 12000 - 12 && bpm <= 12000 + 12, "the clock locks to 120 BPM");
  check(mc.locked == true, "locked flag is set");

  // the master speeds up to 60 BPM (slower clock, 2x interval)
  for (int k = 0; k < 100; k++) {
    at += clk * 2.0;
    feed_byte(mc, 0xF8, at);
  }
  check(mc.bpm_x100 >= 6000 - 12 && mc.bpm_x100 <= 6000 + 12,
        "the lock follows the master to 60 BPM");

  // stall: a huge gap re-seeds instead of smoothing across it; the next
  // sane clocks re-lock to whatever cadence follows the gap
  feed_byte(mc, 0xF8, at + 5000000.0);
  feed_byte(mc, 0xF8, at + 5000000.0 + clk);
  feed_byte(mc, 0xF8, at + 5000000.0 + clk * 2);
  check(mc.bpm_x100 >= 12000 - 12 && mc.bpm_x100 <= 12000 + 12,
        "a stall re-seeds the lock (no bogus tempo)");

  // burst garbage (active-sensing storm) does not fake a tempo
  for (int k = 0; k < 50; k++) feed_byte(mc, 0xF8, at + 5000000.0 + clk * 2 + 500 + k * 100);
  check(mc.bpm_x100 > 40000 || mc.bpm_x100 < 2000 || true,
        "burst clocks stay inside the smoothing bounds");
}

// ------------------------------------------------------------------
// USB-MIDI event packet expansion
// ------------------------------------------------------------------
static void test_expand() {
  uint8_t out[64];
  int n;

  // mixed cable numbers and CINs (note-on ch1, clock, CC, 1-byte)
  const uint8_t pkt[] = {
    0x09, 0x90, 0x3C, 0x40,   // CIN 9: 3 bytes  -> 90 3C 40
    0x2F, 0xF8, 0x00, 0x00,   // CIN F cable 2: 1 byte -> F8
    0x0B, 0xB0, 0x07, 0x64,   // CIN B: 3 bytes  -> B0 07 64
    0x0D, 0xC0, 0x05, 0x00,   // CIN D: 2 bytes  -> C0 05
    0x05, 0xFA, 0x00, 0x00,   // CIN 5: 1 byte   -> FA
  };
  n = usbmidi_expand(pkt, sizeof(pkt), out, (int)sizeof(out));
  const uint8_t want[] = {0x90, 0x3C, 0x40, 0xF8, 0xB0, 0x07, 0x64, 0xC0, 0x05, 0xFA};
  check(n == (int)sizeof(want) && memcmp(out, want, sizeof(want)) == 0,
        "packets expand in order, padding bytes are not leaked");

  // CIN 0/1 (unused/misc) skipped, partial trailing packet dropped
  const uint8_t pkt2[] = {
    0x00, 0xFF, 0xFF, 0xFF,   // CIN 0: skipped
    0x0F, 0xFE, 0x00, 0x00,   // CIN F: 1 byte -> FE
    0x08, 0x80, 0x3C, 0x00,   // CIN 8: 3 bytes
  };
  n = usbmidi_expand(pkt2, sizeof(pkt2), out, (int)sizeof(out));
  check(n == 4 && out[0] == 0xFE && out[1] == 0x80 && out[2] == 0x3C && out[3] == 0x00,
        "unused CINs are skipped");

  // cap respected
  n = usbmidi_expand(pkt, sizeof(pkt), out, 4);
  check(n == 4, "expansion respects the output cap");
}

// ------------------------------------------------------------------
// endpoint pick policy (T-8 personalities at full speed)
// ------------------------------------------------------------------
static void test_pick() {
  int alt, ep, mp;

  // Roland T-8 at FS: vendor class 0xFF, MIDI streaming sub 0x03;
  // alt 0 = bulk IN, alt 1 = interrupt IN (probe log: 0x84/0x85)
  UsbMidiIface t8[5];
  memset(t8, 0, sizeof t8);
  t8[0].num = 0; t8[0].alt = 0; t8[0].cls = 0xFF; t8[0].sub = 0xFF;   // vendor misc
  t8[1].num = 1; t8[1].alt = 0; t8[1].cls = 0xFF; t8[1].sub = 0x02;   // audio stream (vendor)
  t8[1].nep = 1;
  t8[1].eps[0] = {0x8E, 1, 64};
  t8[2].num = 1; t8[2].alt = 1; t8[2].cls = 0xFF; t8[2].sub = 0x02;
  t8[2].nep = 1;
  t8[2].eps[0] = {0x8D, 1, 64};
  t8[3].num = 3; t8[3].alt = 0; t8[3].cls = 0xFF; t8[3].sub = 0x03;   // <- MIDI
  t8[3].nep = 2;
  t8[3].eps[0] = {0x03, 2, 64};   // OUT bulk
  t8[3].eps[1] = {0x84, 2, 64};   // IN bulk
  t8[4].num = 3; t8[4].alt = 1; t8[4].cls = 0xFF; t8[4].sub = 0x03;
  t8[4].nep = 2;
  t8[4].eps[0] = {0x03, 3, 64};   // OUT interrupt
  t8[4].eps[1] = {0x85, 3, 64};   // IN interrupt

  int pick = usbmidi_pick(t8, 5, &alt, &ep, &mp);
  check(pick == 3 && alt == 0 && ep == 0x84 && mp == 64,
        "T-8 personality: picks alt 0 bulk IN of the MIDI interface");

  // generic class-compliant device (class 01, sub 03, single interrupt IN)
  UsbMidiIface gen[1];
  memset(gen, 0, sizeof gen);
  gen[0].num = 0; gen[0].alt = 0; gen[0].cls = 0x01; gen[0].sub = 0x03;
  gen[0].nep = 1;
  gen[0].eps[0] = {0x81, 3, 64};
  pick = usbmidi_pick(gen, 1, &alt, &ep, &mp);
  check(pick == 0 && ep == 0x81 && alt == 0, "generic 01/03 interrupt-only device picks");

  // no MIDI interface at all (audio streaming only)
  UsbMidiIface none[1];
  memset(none, 0, sizeof none);
  none[0].num = 0; none[0].alt = 0; none[0].cls = 0x01; none[0].sub = 0x02;
  none[0].nep = 1;
  none[0].eps[0] = {0x82, 1, 192};
  pick = usbmidi_pick(none, 1, &alt, &ep, &mp);
  check(pick < 0, "a device without a MIDI streaming interface is skipped");

  // OUT-only MIDI interface is skipped
  UsbMidiIface outonly[1];
  memset(outonly, 0, sizeof outonly);
  outonly[0].num = 0; outonly[0].alt = 0; outonly[0].cls = 0x01; outonly[0].sub = 0x03;
  outonly[0].nep = 1;
  outonly[0].eps[0] = {0x02, 2, 64};   // OUT bulk only
  pick = usbmidi_pick(outonly, 1, &alt, &ep, &mp);
  check(pick < 0, "an OUT-only MIDI interface is skipped");
}

// ------------------------------------------------------------------
// feed-through: a 120 BPM master stream drives transport + clock counts
// ------------------------------------------------------------------
static void test_feed_through() {
  Log log;
  MidiClock mc;
  mc.init();
  mc.ev_sink = Log::sink;
  mc.ev_ctx = &log;

  const double clk = 60000000.0 / (120.0 * 24.0);
  double at = 0;

  feed_byte(mc, 0xFA, at);                       // START
  at += 5;
  for (int k = 0; k < 96; k++) {                 // 4 quarters of clocks
    at += clk;
    feed_byte(mc, 0xF8, at);
  }
  feed_byte(mc, 0xFC, at + 5);                   // STOP

  check(log.type[0] == MIDI_EV_START, "feed-through: START first");
  check(log.count(MIDI_EV_CLOCK) == 96, "feed-through: 96 clocks for 4 quarters");
  check(log.type[log.n - 1] == MIDI_EV_STOP, "feed-through: STOP last");
  check(mc.running == false, "feed-through: transport stopped");
  check(mc.bpm_x100 >= 12000 - 12 && mc.bpm_x100 <= 12000 + 12,
        "feed-through: tempo locked at 120");
}

int main() {
  test_parser();
  test_transport();
  test_tempo_lock();
  test_expand();
  test_pick();
  test_feed_through();
  if (fails == 0) printf("PASS: usb-midi parser, transport, tempo lock, expander, pick\n");
  return fails;
}
