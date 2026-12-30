# CardSynth

**Version 1.3.1**

A monophonic synthesizer with a built-in 16-step sequencer for the
[M5Stack Cardputer ADV](https://shop.m5stack.com/). One key press gives you
a three-oscillator chord; the sequencer walks per-oscillator pitch offsets
on top of the played note; an octaver and a bitcrusher finish the signal.
Patterns save to flash; up to 32 can be chained into a song. USB-MIDI in
both directions: slave to a master (RG-808, DAW), or master the groove
yourself.

> Spec: see `spec.md` · Development status: `PLAN.md` ·
> Library patches: `PATCHES.md`

---

## What's new in 1.3

- **Gate-LFO** — tempo-synced volume modulation, **per pattern**. Rates
  1/2, 1/4, 1/8, 1/16 plus the dotted 1/4D (1.5 beats) and 1/8D
  (0.75 beats); sawtooth (ramps 0→full, hard wrap click is part of the
  sound) or inverted sawtooth (full→0, click-free); depth 0/25/50/75/100 %.
  <kbd>l</kbd>/<kbd>k</kbd>/<kbd>j</kbd> on the FX page, shown as
  `gateLFO 1/8D inv 75%`. Follows the pattern's own tempo (or a MIDI
  master's measured tempo while slaved), restarts on every downbeat,
  affects live playing too, and the WAV export renders it.

## What's new in 1.3.1

- **Save reliability fix** — saving (`w`) could fail (`FAILED` in the
  header) once a pattern carried new settings. The NVS partition also
  holds ~270 entries of other projects' data, and the single 3400-byte
  pattern bank needed 108 of a page's 126 entries per write — during an
  update two such generations coexist and the write ran out of budget.
  The bank is now stored as **two 1650-byte keys** (patterns 1–25 /
  26–50, 53 entries per write) and the gate+LFO settings are packed into
  one byte (66-byte records — the proven 1.2-era size). Existing saves
  load as-is and migrate on the next save; failed writes always leave
  the previous bank intact, and the serial log now prints the exact
  failing key plus NVS stats on any save failure.

## What's new in 1.2

- **Battery indicator** — the pack's percentage sits in the top-right
  corner of every page (green > 30 %, yellow > 15 %, red below)
- **Note gate** — per pattern: notes play 100 % of a step (default) or
  **50 %** (<kbd>f</kbd> on the SEQ page; `g50%` in the header) — half a
  step of sound, half a step of silence. Honored by MIDI-master sync,
  song chains and the WAV export; saved with the pattern (NVS bank,
  pattern JSON and song bundles)

## What's new in 1.1

- **Sine waveform** — the 4th type in the `o` cycle (PLAY/PATCH)
- **OSC fine-tune** — ±50 cents per oscillator (`f` on the PATCH page)
- **Per-pattern sound** — scale, tempo, fine-tune, FX, oscillator types
  and glide all live in each pattern; switching patterns (or crossing a
  song-chain boundary) brings that pattern's whole sound with it
- **SD, re-imagined** — named pattern files (JSON v2, every per-pattern
  setting included) and named **self-contained song bundles** (a song +
  every referenced pattern in one file, shareable as-is). `w` saves the
  current pattern, `s` the song; `fx.json`/`song.json` are gone
- **New project** — `n` on the SONG page erases all patterns + song
  from flash and resets factory settings (big yellow-! confirmation; the
  SD card is untouched)

## Features

- **Monophonic voice** — last-note priority, legato, exponential portamento
  glide, 2 ms attack / 10 ms release de-click ramps
- **3 oscillators per note** — square / sawtooth / pulse (PolyBLEP,
  alias-free) / sine, each pitched −36…+36 semitones against the played
  note, plus ±50-cent fine-tune per oscillator (patch-level, for rich
  unison sounds)
- **16-step sequencer** — per step: the pitch offset of each of the 3
  oscillators (−36…+36) and a rest flag; step scale 1/1 … 1/16 (default 1/16);
  per-pattern **note gate** 100 % / 50 % of a step
- **FX** — octaver (+1 octave, a copy of **each** of the 3 oscillators) and
  bitcrusher (bit depth 2–16 + sample-hold 1–64 samples)
- **Gate-LFO** — tempo-synced volume modulation (trance gate), per
  pattern: 1/2…1/16 + dotted 1/4D / 1/8D, saw or inverted saw,
  0–100 % depth in 25 % steps
- **50 pattern slots** in flash (NVS) — each carries its own root, rests,
  step offsets, **scale, tempo, fine-tune, FX, oscillator types and
  glide**, applied live on every pattern switch; the global config only
  holds the live osc-offset snapshot and the song chain
- **Song mode** — chain up to 32 patterns, optional loop; each pattern
  keeps its own root and rests, and its own scale/tempo/FX at the chain
  boundary
- **USB-MIDI, both directions** — slave mode: a USB-MIDI master (RG-808,
  DAW) drives tempo and transport; master mode (`q`): CardSynth's own
  clock and transport drive a connected slave

---

## Hardware

- M5Stack **Cardputer ADV** (ESP32-S3, ES8311 codec)
- Audio out: built-in speaker and 3.5 mm jack (same codec path — the jack
  mirrors the speaker)
- Sample rate 44.1 kHz, all internal SRAM, ~5 % CPU on the audio core

---

## Quick start

1. Power on — the splash shows for a moment, then the **PLAY** page.
2. Type on the bottom rows like a piano:
   - Whites: <kbd>Z</kbd> <kbd>X</kbd> <kbd>C</kbd> <kbd>V</kbd> <kbd>B</kbd>
     <kbd>N</kbd> <kbd>M</kbd> → C D E F G A B
   - Sharps: <kbd>S</kbd> <kbd>D</kbd> <kbd>G</kbd> <kbd>H</kbd> <kbd>J</kbd>
     <kbd>L</kbd> → C# D# F# G# A# C#
3. <kbd>,</kbd> / <kbd>/</kbd> shift the octave down/up.
4. <kbd>o</kbd> changes the waveform, <kbd>t</kbd> cycles glide time.
5. <kbd>TAB</kbd> opens the other pages (SEQ, PATCH, FX, SONG).
6. <kbd>SPACE</kbd> mutes; <kbd>ESC</kbd> is the panic key (all notes off).

The played note is the **root**: all 3 oscillators sound their programmed
interval above it. You hear one note at a time — releasing the last key
falls back to the previous one still held (classic mono synth behavior).

---

## Pages

<kbd>TAB</kbd> cycles: **PLAY → SEQ → PATCH → FX → SONG → SD → PLAY**.
<kbd>ESC</kbd> on any page stops all sound and returns to PLAY.

### PLAY — live performance

The home screen: big note display, oscillator chips, sequencer strip with
playhead, and a VU meter.

| Key | Action |
|---|---|
| piano keys | play (last-note priority) |
| <kbd>,</kbd> / <kbd>/</kbd> | octave −1 / +1 |
| <kbd>o</kbd> | waveform of the selected oscillator — **per pattern** |
| <kbd>t</kbd> | glide: off / 20 / 50 / 100 / 200 ms — **per pattern** |
| <kbd>SPACE</kbd> | master mute |
| <kbd>1</kbd>–<kbd>5</kbd> | volume presets |
| <kbd>TAB</kbd> | next page |

The D-pad keys (<kbd>;</kbd> up, <kbd>.</kbd> down, <kbd>,</kbd> left,
<kbd>/</kbd> right) work without fn on every page; the fn+arrow combos do
the same. The volume level flashes briefly in the header when changed.
The **battery percentage** sits in the top-right corner of every page
(read from the ADV's battery ADC; red below 15 %).

### SEQ — pattern sequencer

A 2×8 grid shows the pitch offsets of the **selected oscillator** at the
16 steps; the playhead highlights the step currently sounding.

| Key | Action |
|---|---|
| <kbd>SPACE</kbd> / <kbd>ENTER</kbd> | run / stop (starts at step 1) |
| <kbd>,</kbd> / <kbd>/</kbd> | move the step cursor (with shift: root ±1 octave) |
| <kbd>;</kbd> / <kbd>.</kbd> | step offset −1 / +1 semitone |
| <kbd>y</kbd> / <kbd>u</kbd> | step offset −12 / +12 |
| <kbd>a</kbd> | toggle **ALL** edit — the same delta applies to all 3 oscillators at the cursor step |
| <kbd>r</kbd> | toggle **rest** at the cursor step (shown `---`) |
| <kbd>f</kbd> | toggle **note gate** 100 % / 50 % of a step (`g100%`/`g50%` in the header) — **per pattern** |
| <kbd>1</kbd>–<kbd>3</kbd> | select oscillator (whose row is shown/edited) |
| <kbd>o</kbd> | step scale 1/1 … 1/16 (default 1/16) — **per pattern** |
| <kbd>-</kbd> / <kbd>=</kbd> | tempo −/+ 1 BPM (with shift: ±10), 20–300 — **per pattern** |
| <kbd>[</kbd> / <kbd>]</kbd> | select pattern 1–50 |
| <kbd>p</kbd> + two digits | jump straight to a pattern (`p 1 2` → pattern 12; 3 s timeout) |
| <kbd>w</kbd> | save everything to flash (header flashes **SAVED**) |
| piano keys | set the pattern **root** (used when no key is held) |

Playing while stopped: nothing sounds until you run the pattern or hold a
piano key (the held key then becomes the live root). A rest step makes no
sequencer sound; a held key still sounds through it.

### PATCH — voice editing

| Key | Action |
|---|---|
| <kbd>1</kbd>–<kbd>3</kbd> | select oscillator |
| <kbd>;</kbd> / <kbd>.</kbd> | offset −1 / +1 semitone |
| <kbd>,</kbd> / <kbd>/</kbd> | offset −12 / +12 |
| <kbd>f</kbd> | fine mode (`FIN` in the header): <kbd>;</kbd>/<kbd>.</kbd> = ±10 cents, shift = ±1 cent; range ±50 cents per oscillator — **per pattern** (unison-detune thickness) |
| <kbd>o</kbd> | waveform of the selected oscillator — **per pattern** |
| <kbd>t</kbd> | glide time — **per pattern** |

All edits apply to the sounding note immediately.

### FX — effects

| Key | Action |
|---|---|
| <kbd>o</kbd> | octaver: off → +1 (copies each of the 3 oscillators one octave up) |
| <kbd>;</kbd> / <kbd>.</kbd> | bitcrusher depth ±1 bit (shift ±4); 16 = clean |
| <kbd>,</kbd> / <kbd>/</kbd> | sample-hold ±1 (shift ±8); 1 = off |
| <kbd>l</kbd> | **gate-LFO** rate: off → 1/2 → 1/4 → 1/8 → 1/16 → 1/4D → 1/8D — **per pattern** |
| <kbd>k</kbd> | gate-LFO wave: saw (0→full) / inverted (full→0) |
| <kbd>j</kbd> | gate-LFO amount: 0 / 25 / 50 / 75 / 100 % |

Inactive FX show dimmed. The gate-LFO multiplies the voice volume before
the crusher (so the crusher crunches the modulated signal) and composes
with the SEQ page's 100 %/50 % note gate. It runs at the pattern's own
tempo — or a USB-MIDI master's measured tempo while slaved — re-starts
on every downbeat (transport start, pattern switch, song-chain
boundary), keeps playing live keys rhythmic, and the WAV export renders
it identically. FX is **per pattern**: editing writes the current
pattern's settings, and a pattern switch (or a song-chain boundary)
brings that pattern's FX with it.

### SONG — pattern chains

Chain up to 32 patterns in a 2×8 slot grid; they play back-to-back in slot
order, skipping empty slots. Each pattern keeps its own root and rests.

| Key | Action |
|---|---|
| <kbd>SPACE</kbd> / <kbd>ENTER</kbd> | run / stop the song |
| <kbd>1</kbd>–<kbd>8</kbd> or <kbd>,</kbd> / <kbd>/</kbd> | select slot |
| <kbd>;</kbd> / <kbd>.</kbd> | slot's pattern −/+ (`--` = empty) |
| <kbd>o</kbd> | loop on/off (off = stop at the end of the chain) |
| <kbd>w</kbd> | save everything to flash |
| <kbd>e</kbd> | export the song to a WAV file on the card |
| <kbd>n</kbd> | **new project** — yellow-<kbd>!</kbd> warning screen; <kbd>ENTER</kbd> erases all 50 patterns + the song + config **from flash** (factory settings back; the SD card is untouched), <kbd>`</kbd>/<kbd>ESC</kbd> cancels |

While the song runs, the pattern selection on the SEQ page follows
playback — editing edits what you hear.

### Song export to WAV (`e` on the SONG page)

Pressing <kbd>e</kbd> opens a **name entry** screen: type a file name
(alphanumeric only, up to 30 characters — DEL erases), then

- <kbd>ENTER</kbd> saves — with a **blank** input the file is named
  `song_<GUID>.wav` (random GUID, no clock needed on the device)
- the <kbd>`</kbd> key (top-left; plain or fn+ESC) cancels

The song renders offline through the real engine (same voice, step logic
and FX as playback — including the bitcrusher and octaver), and every
chain slot runs with **its own tempo, scale, fine-tune and FX**. It writes
a normalized mono 16-bit 44.1 kHz WAV to `/card-synth/`: the peak of the
whole song lands at full scale (+0 dB). The screen shows progress in two
passes — `pass 1/2: peak scan` (nothing written yet, fast), then
`pass 2/2: writing` (the MB counter moves here). <kbd>`</kbd> aborts (no
partial file is kept). The live output is silent while exporting; one
chain pass is rendered (the loop flag is ignored). Overwrites a file of
the same name.

### SD — files on the card

The SD page in the TAB cycle is a **named file browser**: everything under
`/card-synth/patterns/` (pattern files) and `/card-synth/songs/` (song
bundles), listed with sizes in one scrolling list with section headers.

| Key | Action |
|---|---|
| <kbd>;</kbd> / <kbd>.</kbd> (up/down) | move the cursor (wraps across both sections) |
| <kbd>,</kbd> / <kbd>/</kbd> (left/right) | scroll by 8 files |
| <kbd>ENTER</kbd> | **load** the selected file into the synth |
| <kbd>w</kbd> | **save the current pattern** under a new name (name entry screen) |
| <kbd>s</kbd> | **save the current song chain** as a self-contained bundle under a new name |
| <kbd>u</kbd> | **USB drive mode** — the card mounts on the PC |

**Pattern files** (`patterns/<name>.json`, JSON v2) hold everything one
pattern needs: root, rests, step offsets **plus the per-pattern settings**
(scale, tempo, fine-tune, FX, oscillator types, glide, note gate,
gate-LFO). Loading a pattern fills the **currently selected pattern**
with all of it. Older 1.0-era files (steps/root/rests only) still load —
pattern-only.

**Song bundles** (`songs/<name>.json`) are **self-contained**: the 32-slot
chain + loop flag, and a full copy of every referenced pattern (deduped —
a slot used twice is stored once). A bundle depends on nothing external:
copy it to another card and it plays identically. Loading a bundle
restores the bundled patterns into their recorded slot numbers
(overwriting what is there) and loads the chain.

Saving: <kbd>w</kbd> saves the **current pattern** and <kbd>s</kbd> saves
the **current song chain as a bundle** — both open the name-entry screen
(alphanumeric, up to 30 characters, <kbd>DEL</kbd> erases, <kbd>fn+esc</kbd> / <kbd>\`</kbd>
cancels). A blank name falls back to `pattern_<GUID>.json` (pattern) or
`songproject_<GUID>.json` (song bundle). The header
flashes `SAVED` / `LOADED` / `FAILED`; no card shows `no card`.

**USB drive mode** (`u` on the SD page): the Cardputer presents the whole
card to the PC as a removable drive over the same USB-C cable — no card
pulling, no reader. Copy the `/card-synth/` files, safely eject, then
**reset the device** to return (the port switches to the drive stack,
so the serial monitor is offline in this mode — same one-way rule as
the USB-MIDI host mode).

---

## USB-MIDI (master and slave)

The Cardputer's USB-C port speaks USB-MIDI in both directions. Boot default
is the USB-Serial-JTAG serial port (monitor + reflash); the two MIDI roles
are one-way arms — a hardware reset always returns to serial.

### Slave mode (`i`) — follow a master

`i` turns the Cardputer into a class-compliant **USB-MIDI device** ("CardSynth"
on the host). A USB-MIDI master takes over tempo and transport. Verified on
hardware with the **RG-808** (Anbernic RG35XX SP, which supplies VBUS over
the cable) and testable from any PC/DAW; the Roland T-8/S-1 also works as
master (see the power note below).

| Master sends | CardSynth does |
|---|---|
| MIDI clock (24/quarter) | the sequencer steps on the master's clock; one step = 6 clocks per 16th at scale 1/16 (scaled for other step scales) |
| START | **the song chain plays if it has content** (from its first filled slot), else the currently selected pattern — auto-selected on every START |
| STOP | playback stops; notes are released |
| SPP + CONTINUE | playback resumes at that song position |

- **Tempo display**: while a master is connected, the SEQ header shows its
  measured tempo (the transport chip reads `SYNC`); your own tempo setting
  is untouched underneath and comes back on disconnect.
- **Join**: <kbd>SPACE</kbd> on the SEQ (or SONG) page while the master runs
  joins it on the next step boundary; while the master is stopped it arms —
  playback starts on the master's next START.
- **Fallback**: unplug the master (or it dies) → the internal clock takes
  over automatically.

### Master mode (`q`) — drive a slave

`q` toggles master mode: the sequencer's **internal tempo and transport**
drive the wire (24 clocks/quarter, phase-anchored at transport start;
START + an immediate first clock on play, STOP on stop). If no USB role is
armed, `q` also arms the device role, so one key is the whole flow for the
RG-808: set the RG-808's **MIDI OUT to OFF** (its proven slave mode),
connect USB-C↔USB-C, press `q`, then SPACE — the RG-808 follows CardSynth's
tempo and transport. The SEQ header shows `MST` while master mode is on.

- **Mutual exclusion**: while master mode is on, incoming transport is
  ignored — a master-mode RG-808 on the other end can't fight the
  CardSynth for the transport. Toggling master off returns to slave mode
  (a running groove keeps playing locally).
- Piano keys, octave shifts, edits and pattern switches work as usual;
  the master stream continues undisturbed (the slave follows the clock,
  not the pattern edits).

### Power note (Roland as master)

The ESP32-S3 cannot supply VBUS to the port. The RG-808's OTG port powers
the CardSynth over the cable; a Roland T-8/S-1 as master must run on its
own batteries. (A powered USB hub with a Y-cable, or a VBUS-injection
adapter, also unlocks the Roland path — the reader claims devices the
moment they enumerate.)

Implementation notes: raw IDF `usb_host` client (not TinyUSB's `tuh_midi` —
it only claims class 0x01 interfaces, while Roland devices present MIDI
streaming as vendor class 0xFF/subclass 0x03); bulk IN preferred over
interrupt (T-8 alt 0 vs alt 1); USB-MIDI event packets expanded and fed to
a byte parser (running status/sysex-safe); tempo measured with a smoothed
clock-interval lock; master emission scheduled on the internal transport
with 1 ms granularity. Ported from the proven RG-808 reader; the pure logic
is unit-tested on the PC (`tools\test-usbmidi.ps1`), and `test\midisend.cs`
/ `midirecv.cs` (PC, .NET 4 csc) simulate a master or a slave over winmm
for regression checks without hardware.

---

## Saving

<kbd>w</kbd> (SEQ or SONG page) writes **all 50 patterns** — offsets,
rests, roots, plus each pattern's **scale, tempo, fine-tune, FX,
oscillator types and glide** — plus the song chain to flash — as one
bank blob. The header flashes **SAVED**.
Saving is manual to spare the flash; everything loads automatically at
boot. (Saves from the 10-pattern era load once from their per-pattern
blobs and convert on the next save; 1.0-era banks migrate the same way,
with the per-pattern settings seeded from the user's last global values.)

---

## Building & flashing

Toolchain: `arduino-cli` with **esp32 core 3.3.13** and the
M5Unified / M5GFX / M5Cardputer libraries (M5Cardputer 1.2.0 carries local
patches — see `PATCHES.md`; they are required for the keyboard to survive
fast playing).

```bash
# unit tests (pure MIDI logic, runs on the PC)
powershell tools\test-usbmidi.ps1

# compile
arduino-cli compile --fqbn esp32:esp32:m5stack_cardputer:USBMode=hwcdc firmware/cardsynth

# flash (replace COM5 with the device's port)
arduino-cli upload -p COM5 --fqbn esp32:esp32:m5stack_cardputer:USBMode=hwcdc firmware/cardsynth
```

`USBMode=hwcdc` + CDC disabled keeps the port in USB-Serial-JTAG device
mode at boot (serial monitor + reflash any time); pressing <kbd>q</kbd> on
the device switches it into USB host mode for MIDI sync (reset returns to
serial).

Connect a USB-C cable, run a serial monitor at **115200 baud** for the
heartbeat telemetry (every 5 s: voice state, sequencer state, underruns,
keyboard health, USB-MIDI counters).

---

## Troubleshooting

- **Keyboard died during fast playing** — recovered automatically: the
  firmware detects the TCA8418 controller's stuck-interrupt state
  ("ISR storm") and re-inits it; the on-screen held notes are cleared.
  The `ovf` counter in the heartbeat shows flash-wear-irrelevant FIFO
  overflows; `storm` counts recoveries.
- **Device rebooted by itself** — the software watchdog reset it after a
  UI/audio stall (3 s). The reason is saved to flash before the reboot and
  printed at boot (`[prev WDT]`), both on screen and to serial.
- **`un#` in the header** — audio stream gaps (render task starved).
  Should stay 0; if it climbs, report it.
- **No sound** — check <kbd>SPACE</kbd> mute (header shows MUTE), volume
  presets 1–5, and that the sequencer (if running) isn't all rests.

---

## Status

Phases 0–5 complete (engine, sequencer, FX, persistence, song mode); Phase 7
(USB-MIDI sync) implemented and unit-tested on the PC, pending the on-device
Roland T-8/S-1 link test. Remaining: Phase 6 (gain staging, transition
polish). v1.2 added the battery indicator and the note gate; v1.3 added
the tempo-synced gate-LFO; v1.3.1 fixed the save reliability (split bank
keys + packed gate/LFO flags).
